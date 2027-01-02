/*
* Copyright (c) 2026, The PurpleI2P Project
*
* This file is part of Purple i2pd project and licensed under BSD3
*
* See full license text in LICENSE file at top of project tree
*/

#ifndef NO_TORRENTS

#include <algorithm>
#include <fstream>
#include <regex>
#include <boost/algorithm/string.hpp>
#include <boost/algorithm/hex.hpp>
#include <boost/asio.hpp>
#include <boost/beast.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/ini_parser.hpp>
#include "Log.h"
#include "FS.h"
#include "Timestamp.h"
#include "I2PEndian.h"
#include "Base.h"
#include "AddressBook.h"
#include "ClientContext.h"
#include "TorrentsTunnel.h"

namespace i2p
{
namespace torrents
{
	// a lookup would come from the shared destination, whoever made the torrent could see that it belongs to us
	static std::shared_ptr<const i2p::client::Address> GetKnownAddress (std::string_view host)
	{
		return i2p::client::context.GetAddressBook ().GetAddress (host, false);
	}

	static size_t GetAnnounceVariance (size_t numTorrents) // milliseconds
	{
		return TRACKER_INITIAL_REQUEST_INTERVAL_VARIANCE*(numTorrents/TRACKER_INITIAL_REQUEST_BATCH_SIZE + 1);
	}

	TorrentsTunnel::TorrentsTunnel (std::string_view name, std::shared_ptr<i2p::client::ClientDestination> localDestination,
		std::string_view torrentsDir, std::string_view trackers, bool dht, std::string_view dhtFileName, bool web,
		std::shared_ptr<TorrentsSettings> settings):
		i2p::client::I2PService (localDestination), m_Name (name), m_DHTFileName (dhtFileName), m_PeerID ("-I2PD-"),
		m_TorrentsDir (torrentsDir), m_Settings (settings), m_State (settings ? settings->GetStatePath () : std::filesystem::path ()),
		m_Limits (std::make_shared<TorrentsLimits> (GetService ())), m_TrackerRequestsCheckTimer (GetService ()),
		m_KeepAliveCheckTimer (GetService ()), m_ReconnectCheckTimer (GetService ()),
		m_TorrentsStatusUpdateTimer (GetService ()), m_StartupTimer (GetService ()), m_Web (web)
	{
		if (localDestination)
			m_PeerID += localDestination->GetIdentHash ().ToBase64 ();
		m_PeerID.resize (20, '0');
		if (m_Settings)
		{
			m_TunnelNumbers = GetTunnelNumbers ();
			ApplyLimits ();
			m_AreFilesReadable = m_Settings->GetFlag (KEY_FILES_READABLE);
		}
		if (m_Settings && m_Settings->AreTrackersChanged ())
			ApplyTrackers ();
		else if (!trackers.empty ())
		{
			// parse param
			std::vector<std::string> trackersList;
			boost::split(trackersList, trackers, boost::is_any_of(","), boost::token_compress_on);
			// exclude duplicates
			std::unordered_map<i2p::data::IdentHash, i2p::http::URL> hosts;
			for (const auto& it: trackersList)
			{
				i2p::http::URL url (it);
				if (url.schema == "udp" && !url.port)
					url.port = DATAGRAM_TRACKER_DEFAULT_PORT;
				auto address = GetKnownAddress (url.host);
				if (address && address->IsIdentHash ())
				{
					auto [it1, inserted] = hosts.emplace (address->identHash, url);
					if (!inserted && url.schema == "udp" && it1->second.schema == "http")
						it1->second = url; // replace http address by udp address
				}
				else
					LogPrint (eLogInfo, "TorrentsTunnel: Unexepcted tracker host ", url.host);
			}
			// create common trackers
			for (const auto& it: hosts)
				m_Trackers.emplace_back (TrackerInfo{ it.second, true, 0, 0, 0 });
		}
		if (dht)
			m_DHT = std::make_shared<TorrentsDHT>(*this, TORRENT_PORT + (localDestination ? localDestination->GetRng()() % (65535 - TORRENT_PORT - 1) : 1), m_DHTFileName);
	}

	void TorrentsTunnel::Start ()
	{
		i2p::client::I2PService::Start ();
		m_IsStopped = false;
		{
			std::lock_guard<std::mutex> l(m_VerificationMutex);
			m_IsVerificationStopped = false;
		}
		m_DiskIOService.Start ();
		auto prevNumRatchetInboundTags = GetLocalDestination ()->GetNumRatchetInboundTags ();
		auto dgramDest = GetLocalDestination ()->CreateDatagramDestination (true, i2p::datagram::eDatagramV1); // V1 for DHT
		if (dgramDest)
		{
			GetLocalDestination ()->SetNumRatchetInboundTags (prevNumRatchetInboundTags); // we don't need to overwrite number of tags for DHT/datagram trackers
			dgramDest->SetRawReceiver (std::bind (&TorrentsTunnel::HandleRecvFromI2PRaw,
				std::static_pointer_cast<TorrentsTunnel>(shared_from_this ()),
				std::placeholders::_1, std::placeholders::_2, std::placeholders::_3, std::placeholders::_4));
		}
		if (m_DHT) m_DHT->Start ();

		Accept ();

		std::error_code dirEc;
		std::filesystem::directory_iterator (m_TorrentsDir, dirEc);
		if (dirEc)
		{
			LogPrint (eLogError, "TorrentsTunnel: Can't read torrents dir ", m_TorrentsDir, ": ", dirEc.message ());
			if (m_Settings)
			{
				m_Settings->AddProblem ("The data directory " + m_TorrentsDir.string () + " was not available when i2pd started, "
					"so no torrents are loaded. Make it available and restart i2pd." +
					(dirEc == std::errc::permission_denied ? APPARMOR_HINT : ""));
				// e.g. disk is not mounted. Don't write to the directory below
				if (m_Settings->IsDataDirChanged ()) m_CanAddTorrents = false;
			}
		}
		else
		{
			int delay = m_Settings && m_Settings->GetFlag (KEY_AUTO_START) ? 60*m_Settings->GetNumber (KEY_STARTUP_DELAY) : 0;
			if (delay) m_StartupTime = i2p::util::GetMonotonicSeconds () + delay;
			// .torrent files first
			ReadTorrentFiles ();
			// .magnet files after
			for (const auto& it: std::filesystem::directory_iterator (m_TorrentsDir))
				if (std::filesystem::is_regular_file (it.status()) && it.path ().extension () == ".magnet" && !IsContent (it.path ()))
					ReadMagnetFile (it.path ());
			if (m_WaitingTorrents.empty ())
				m_StartupTime = 0; // nothing to delay
			else
			{
				m_StartupTimer.expires_after (std::chrono::seconds (delay));
				m_StartupTimer.async_wait (GetTimerHandler (&TorrentsTunnel::HandleStartupTimer));
			}
        }

		ScheduleTrackerRequestsCheck ();
		ScheduleReconnectCheck ();
		ScheduleKeepAliveCheck ();
		ScheduleStatusUpdate ();
	}

	void TorrentsTunnel::Stop ()
	{
		m_IsStopped = true;
		auto& service = GetService ();
		if (!service.stopped () && !service.get_executor ().running_in_this_thread ())
		{
			// DHT might be used or switched there right now. See ClientDestination::Stop.
			// Deleted there as well, an expired timer might still wait for the thread when the tunnel is deleted
			auto done = std::make_shared<std::promise<void> >();
			auto future = done->get_future ();
			boost::asio::post (service, [this, tunnel = weak_from_this (), done]()
				{
					auto s = tunnel.lock ();
					if (s) StopInService ();
					done->set_value ();
				});
			if (future.wait_for (std::chrono::seconds (STOP_DHT_TIMEOUT)) != std::future_status::ready)
				LogPrint (eLogError, "TorrentsTunnel: DHT didn't stop in ", STOP_DHT_TIMEOUT, " seconds");
		}
		else
			StopInService ();
		auto localDestination = GetLocalDestination ();
		if (localDestination)
		{
			localDestination->StopAcceptingStreams ();
			auto dgramDest = localDestination->GetDatagramDestination ();
			if (dgramDest)
				dgramDest->ResetRawReceiver ();
		}
		StopVerification ();
		std::map<Torrent::InfoHash, std::shared_ptr<Torrent> > torrents;
		{
			std::lock_guard<std::mutex> l(m_TorrentsMutex);
			torrents.swap (m_Torrents); // info of a magnet might still arrive
			m_TorrentsByID.clear ();
		}
		for (const auto& it: torrents)
			StopTorrent (it.second);
		m_DiskIOService.Stop ();
		i2p::client::I2PService::ClearHandlers (); // close connections
		i2p::client::I2PService::Stop ();
	}

	void TorrentsTunnel::StopInService ()
	{
		m_TrackerRequestsCheckTimer.cancel ();
		m_KeepAliveCheckTimer.cancel ();
		m_ReconnectCheckTimer.cancel ();
		m_TorrentsStatusUpdateTimer.cancel ();
		m_StartupTimer.cancel ();
		if (m_DHT) m_DHT->Stop ();
		m_DHT = nullptr;
		m_Limits->Stop ();
		// paused shortly before, there is no later anymore
		for (const auto& it: m_PendingAnnounces)
			if (it.second.event == eTrackerAnnounceEventStopped)
				RequestTorrentTrackers (it.second.torrent, eTrackerAnnounceEventStopped);
		m_PendingAnnounces.clear ();
	}

	std::function<void (const boost::system::error_code&)> TorrentsTunnel::GetTimerHandler (void (TorrentsTunnel::*handler)(const boost::system::error_code&))
	{
		// an expired timer can't be cancelled, but might wait for the thread until the tunnel is deleted
		return [tunnel = weak_from_this (), handler](const boost::system::error_code& ecode)
			{
				auto s = std::static_pointer_cast<TorrentsTunnel>(tunnel.lock ());
				if (s) (s.get ()->*handler) (ecode);
			};
	}

	// next to the content of torrents. Files with some of these names are also loaded at start
	static constexpr std::array<std::string_view, 4> OWN_FILE_SUFFIXES { ".torrent", ".magnet", ".resume", ".part" };
	static constexpr size_t MAX_UNIQUE_NAME_LENGTH = 240; // together with a suffix below 255

	static bool IsOwnFileName (std::string_view name)
	{
		return std::any_of (OWN_FILE_SUFFIXES.begin (), OWN_FILE_SUFFIXES.end (),
			[name](std::string_view suffix) { return boost::iends_with (name, suffix); });
	}

	// if torrent's own name can't be used in the data directory. The same after each start
	static std::string GetUniqueName (const Torrent& torrent)
	{
		std::string name (torrent.GetName ()), hash = " [" + torrent.GetInfoHash ().ToHexString ().substr (0, 16) + "]";
		auto pos = std::string::npos;
		if (torrent.IsSingleFile () && !IsOwnFileName (name))
		{
			pos = name.rfind ('.'); // keep extension
			if (pos == 0 || name.size () - pos > 8) pos = std::string::npos;
		}
		pos != std::string::npos ? name.insert (pos, hash) : name.append (hash);
		return name.size () <= MAX_UNIQUE_NAME_LENGTH ? name : torrent.GetInfoHash ().ToHexString ();
	}

	// somebody could take the name of another torrent on purpose
	static bool IsUniqueName (const std::string& name)
	{
		static const std::regex hash (" \\[[0-9A-F]{16}\\]|^[0-9A-F]{40}$", std::regex::icase);
		return std::regex_search (name, hash);
	}

	// named by us. Otherwise somebody has put it there
	static bool IsOwnTorrentFile (const std::filesystem::path& torrentFilePath, const Torrent& torrent)
	{
		auto stem = torrentFilePath.stem ();
		return stem == std::filesystem::path (torrent.GetName ()) || stem == std::filesystem::path (GetUniqueName (torrent)) ||
			stem == std::filesystem::path (torrent.GetInfoHash ().ToHexString ());
	}

	void TorrentsTunnel::ReadTorrentFiles ()
	{
		std::set<std::filesystem::path> paths; // same order each time
		for (const auto& it: std::filesystem::directory_iterator (m_TorrentsDir))
			if (std::filesystem::is_regular_file (it.status()) && it.path ().extension () == ".torrent")
				paths.insert (it.path ());
		std::map<std::filesystem::path, std::shared_ptr<Torrent> > torrents;
		for (auto it = paths.rbegin (); it != paths.rend (); it++) // x.torrent.torrent before x.torrent
		{
			// content of another torrent from earlier versions, whoever made it must not add torrents
			auto torrentFilePath = *it; torrentFilePath += ".torrent";
			auto it1 = torrents.find (torrentFilePath);
			if (it1 != torrents.end () && it1->second->IsSingleFile () && it->filename () == std::filesystem::path (it1->second->GetName ()))
			{
				std::error_code ec;
				if (std::filesystem::file_size (*it, ec) == it1->second->GetLength () && !ec)
				{
					LogPrint (eLogInfo, "TorrentsTunnel: ", *it, " is content of another torrent. Skipped");
					continue;
				}
			}
			auto torrent = LoadTorrentFile (*it);
			if (torrent) torrents.emplace (*it, torrent);
		}
		// our own files first, their data is there
		for (bool isOwn: { true, false })
			for (const auto& [path, torrent]: torrents)
				if (IsOwnTorrentFile (path, *torrent) == isOwn)
					AddTorrentFile (path, torrent);
	}

	bool TorrentsTunnel::IsContent (const std::filesystem::path& path) const
	{
		std::lock_guard<std::mutex> l(m_TorrentsMutex);
		return std::any_of (m_Torrents.begin (), m_Torrents.end (), [&path](const auto& it)
			{ return it.second->IsSingleFile () && it.second->GetFullPath () == path; });
	}

	std::shared_ptr<Torrent> TorrentsTunnel::LoadTorrentFile (const std::filesystem::path& torrentFilePath) const
	{
		std::shared_ptr<Torrent> torrent;
 		std::ifstream s(torrentFilePath, std::ifstream::binary);
		if (s)
		{
			s.seekg (0,std::ios::end);
			size_t len = s.tellg ();
			if (len > 0)
			{
				s.seekg(0, std::ios::beg);
				char * buf = new char[len];
				s.read(buf, len);
				torrent = std::make_shared<Torrent>(std::string_view{buf, len});
				delete[] buf;
			}
			else
				LogPrint (eLogError, "TorrentsTunnel: Empty file ", torrentFilePath);
		}
		else
			LogPrint (eLogError, "TorrentsTunnel: Can't open file ", torrentFilePath);

		if (torrent && !torrent->IsValid ())
		{
			LogPrint (eLogError, "TorrentsTunnel: Invalid torrent file ", torrentFilePath, ". Skipped");
			torrent = nullptr;
		}
		return torrent;
	}

	void TorrentsTunnel::AddTorrentFile (const std::filesystem::path& torrentFilePath, std::shared_ptr<Torrent> torrent)
	{
		if (!torrent) return;
		if (IsStoppedAtStart (torrent->GetInfoHash ())) torrent->SetStopped (true);
		if (!InsertTorrent (torrent, torrentFilePath).isNew)
		{
			LogPrint (eLogInfo, "TorrentsTunnel: Torrent of ", torrentFilePath, " is there already. Skipped");
			return;
		}
		auto newPath = torrent->GetFullPath (); newPath += ".torrent";
		if (newPath != torrentFilePath)
		{
			// put there by hand. Named like all others it keeps its path, and is deleted together with the torrent
			std::error_code ec;
			if (!std::filesystem::exists (newPath, ec) && !ec)
				std::filesystem::rename (torrentFilePath, newPath, ec);
			if (ec)
				LogPrint (eLogWarning, "TorrentsTunnel: Can't rename ", torrentFilePath, " : ", ec.message ());
		}
		InitTorrentFiles (torrent);
	}

	void TorrentsTunnel::SaveTorrentFile (std::shared_ptr<Torrent> torrent)
	{
		if (!torrent) return;
		auto torrentFilePath = torrent->GetFullPath (); torrentFilePath += ".torrent";
		std::ofstream f(torrentFilePath, std::ofstream::binary);
		if (f)
		{
			auto content = torrent->CreateTorrentFileContent ();
			f.write (content.data (), content.size ());
		}
		else
			LogPrint (eLogError, "TorrentsTunnel: Can't open ", torrentFilePath);
	}

	void TorrentsTunnel::InitTorrentFiles (std::shared_ptr<Torrent> torrent)
	{
		if (!torrent || torrent->GetError () == eTorrentErrorMalformedMetaInfo) return;

		bool completed = true;
		for (auto it: torrent->GetFiles ())
		{
			if (!it->IsPadding () && it->GetFileLength () && !std::filesystem::exists (it->GetFullFilePath ()))
				completed = false;
		}
		if (completed)
		{
			for (auto it: torrent->GetFiles ())
				it->CreateIfEmpty ();
			torrent->SetComplete ();
		}

		auto resumeFilePath = torrent->GetFullPath (); resumeFilePath += ".resume";
		if (std::filesystem::exists (resumeFilePath))
		{
			if (!torrent->IsComplete ())
			{
				std::ifstream rs(resumeFilePath, std::ifstream::binary);
				if (rs)
				{
					rs.seekg (0,std::ios::end);
					size_t l = rs.tellg ();
					if (l > 0)
					{
						rs.seekg(0, std::ios::beg);
						std::vector<uint8_t> bitfield(l);
						rs.read((char *)bitfield.data (), l);
						if (torrent->ApplyBitfield (bitfield))
							CompleteTorrent (torrent);
					}
				}
			}
			else
				std::filesystem::remove (resumeFilePath);
		}
		if (!torrent->IsComplete () && torrent->HasPaddings ())
			torrent->SetPaddingBlocks ();
		if (m_AreFilesReadable) SetFilesReadable (torrent);
	}

	void TorrentsTunnel::SetFilesReadable (std::shared_ptr<Torrent> torrent)
	{
		for (const auto& it: torrent->GetFiles ())
			it->SetReadable (m_TorrentsDir, m_AreFilesReadable);
	}

	void TorrentsTunnel::SaveMagnetFile (std::shared_ptr<Torrent> torrent)
	{
		if (!torrent) return;
		auto filename = m_TorrentsDir/(torrent->GetInfoHash ().ToHexString () + ".magnet");
		boost::property_tree::ptree pt;
		pt.put ("dn", torrent->GetName ());
		pt.put ("tr", torrent->GetAnnounce ());
		try
		{
			i2p::fs::WriteINI (filename, pt, 0, std::locale::classic());
		}
		catch (std::exception& ex)
		{
			LogPrint (eLogInfo, "TorrentsTunel: Can't save magnet file ", filename.string (), " : ", ex.what ());
		}
	}

	void TorrentsTunnel::ReadMagnetFile (const std::filesystem::path& magnetFilePath)
	{
		if (magnetFilePath.extension () != ".magnet" || !std::filesystem::exists (magnetFilePath)) return;
		auto hexStr = magnetFilePath.stem ().string ();
		Torrent::InfoHash infoHash;
		if (hexStr.size () != infoHash.size ()*2)
		{
			LogPrint (eLogInfo, "TorrentsTunnel: No info hash in filename ", magnetFilePath);
			return;
		}
		try
		{
			boost::algorithm::unhex (hexStr.begin(), hexStr.end(), infoHash.begin());
		}
		catch (std::exception& ex)
		{
			LogPrint (eLogInfo, "TorentsTunnel: Can't unhex magnet hash for filename ", magnetFilePath);
			return;
		}
		if (m_Torrents.contains (infoHash))
		{
			LogPrint (eLogInfo, "TorentsTunnel: Torrent with info hash ", infoHash.ToHexString (), " already exists");
			return;
		}
		std::string name, announce;
		boost::property_tree::ptree pt;
		try
		{
			i2p::fs::ReadINI (magnetFilePath, pt, std::locale::classic());
			name = pt.get ("dn", "");
			announce = pt.get ("tr", "");
		}
		catch (std::exception& ex)
		{
			LogPrint (eLogInfo, "TorrentsTunnel: Can't load magnet file ", magnetFilePath.string (), " : ", ex.what ());
			// continue
		}
		AddMagnet (infoHash, name, announce, IsStoppedAtStart (infoHash));
	}

	void TorrentsTunnel::CompleteTorrent (std::shared_ptr<Torrent> torrent)
	{
		boost::asio::post (GetDiskIOService (), [this, torrent]()
		{
			bool completed = true;
			for (auto it: torrent->GetFiles ())
			{
				if (!it->GetFileLength ())
				{
					it->CreateIfEmpty ();
					it->Complete ();
				}
				else if (!it->IsPadding ())
				{
					auto partFilePath = it->GetFullFilePath (); partFilePath += ".part";
					if (std::filesystem::exists (partFilePath))
					{
						it->Close (); // make sure file is closed before renaming
						std::error_code ec;
						std::filesystem::rename (partFilePath, it->GetFullFilePath (), ec);
						if (!ec)
							it->Complete ();
						else
						{
							completed = false;
							LogPrint (eLogError, "TorrentsTunnel: Can't rename ", partFilePath);
						}
					}
					else
					{
						LogPrint (eLogError, "TorrentsTunnel: ", partFilePath, " doesn't exist");
						it->Complete ();
					}
				}
			}

			if (completed)
			{
				torrent->SetComplete ();
				torrent->SaveTorrentResumeFile ();
				LogPrint (eLogInfo, "TorrentsTunnel: Download complete ", torrent->GetFullPath ());

				PostToService ([this, torrent]()
					{
						// inform trackers that we are done
						if (!torrent->IsStopped ()) Announce (torrent, eTrackerAnnounceEventCompleted);
						// close connections with seeds and reset stats for remaining
						auto conns = torrent->GetConnections ();
						for (auto it: conns)
							it->TorrentComplete ();
					});
			}
		});
	}

	void TorrentsTunnel::VerifyAndCompleteTorrent (std::shared_ptr<Torrent> torrent)
	{
		if (!torrent || torrent->IsComplete ()) return;
		QueueVerification (torrent, false, true);
	}

	std::shared_ptr<Torrent> TorrentsTunnel::FindTorrent (const Torrent::InfoHash& infoHash) const
	{
		std::lock_guard<std::mutex> l(m_TorrentsMutex);
		auto it = m_Torrents.find (infoHash);
		if (it != m_Torrents.end ())
			return it->second;
		return nullptr;
	}

	std::shared_ptr<Torrent> TorrentsTunnel::FindTorrentByID (int id) const
	{
		std::lock_guard<std::mutex> l(m_TorrentsMutex);
		auto it = m_TorrentsByID.find (id);
		if (it != m_TorrentsByID.end ())
			return it->second.lock ();
		return nullptr;
	}

	std::vector<int> TorrentsTunnel::GetTorrentIDs () const
	{
		std::vector<int> ids;
		std::lock_guard<std::mutex> l(m_TorrentsMutex);
		for (const auto& it: m_TorrentsByID)
			if (!it.second.expired ()) ids.push_back (it.first);
		return ids;
	}

	std::list<std::shared_ptr<Torrent> > TorrentsTunnel:: GetTorrents () const
	{
		std::list<std::shared_ptr<Torrent> > torrents;
		std::lock_guard<std::mutex> l(m_TorrentsMutex);
		for (const auto& it: m_Torrents)
			torrents.push_back (it.second);
		return torrents;
	}

	TorrentsTunnel::AddedTorrent TorrentsTunnel::AddTorrent (std::string_view torrentFileContent, std::optional<bool> paused)
	{
		auto torrent = std::make_shared<Torrent> (torrentFileContent);
		if (!torrent->IsValid () || torrent->GetError () != eTorrentErrorNoError || torrent->GetName ().empty ())
		{
			LogPrint (eLogError, "TorrentsTunnel: Rejecting invalid torrent ", (int)torrent->GetError ());
			return {};
		}
		bool stopped = IsStoppedWhenAdded (paused);
		if (stopped) torrent->SetStopped (true);
		auto added = InsertTorrent (torrent, {}, [this, torrent]()
			{
				SaveTorrentFile (torrent);
				InitTorrentFiles (torrent);
			});
		if (added.isNew) TorrentAdded (torrent, stopped && paused);
		return added;
	}

	static bool IsI2PAnnounce (std::string_view announce)
	{
		return i2p::http::URL (announce).host.ends_with (".i2p");
	}

	TorrentsTunnel::AddedTorrent TorrentsTunnel::AddMagnet (std::string_view magnet, std::optional<bool> paused)
	{
		// magnet:?xt=urn:btih:<hash>&dn=<name>&tr=<tracker>
		static constexpr std::string_view magnetPrefix { "magnet:?" };
		if (boost::istarts_with (magnet, magnetPrefix))
		{
			Torrent::InfoHash infoHash;
			bool isInfoHashFound = false, isName = false;
			std::string announce, name;
			magnet = magnet.substr (magnetPrefix.size ());
			while (!magnet.empty())
			{
				auto pos = magnet.find ('&');
				std::string_view param;
				if (pos != std::string::npos)
				{
					param = magnet.substr (0, pos);
					magnet = magnet.substr (pos + 1);
				}
				else
				{
					param = magnet;
					magnet = "";
				}
				if (boost::istarts_with (param, "amp;")) param.remove_prefix (4); // &amp; copied from the source of a web page
				if (isName && param.find ('=') == std::string_view::npos)
				{
					(name += '&') += param; // no parameter, "Tom & Jerry" which isn't encoded
					continue;
				}
				isName = false;
				static constexpr std::string_view hashPrefix { "xt=urn:btih:" };
				static constexpr std::string_view trackerPrefix { "tr=" };
				static constexpr std::string_view namePrefix { "dn=" };
				if (boost::istarts_with (param, hashPrefix))
				{
					if (param.size () == hashPrefix.size () + infoHash.size ()*2)
					{
						// hex string
						auto hexStr = param.substr (hashPrefix.size (), infoHash.size ()*2);
						try
						{
							boost::algorithm::unhex (hexStr.begin(), hexStr.end(), infoHash.begin());
							isInfoHashFound = true;
						}
						catch (std::exception& ex)
						{
							LogPrint (eLogInfo, "TorentsTunnel: Can't unhex magnet hash ", hexStr);
						}
					}
					else
					{
						std::string b32 (param.substr (hashPrefix.size ()));
						boost::algorithm::to_lower (b32);
						if (i2p::data::Base32ToByteStream (b32, infoHash.data (), infoHash.size ()) == infoHash.size ())
						{
							// base32 string
							isInfoHashFound = true;
						}
						else
							LogPrint (eLogInfo, "TorentsTunnel: Unexpected magnet param ", param);
					}
				}
				else if (boost::istarts_with (param, trackerPrefix))
				{
					// first one we can use, links often have trackers outside of I2P too
					auto tracker = i2p::http::UrlDecode (param.substr (trackerPrefix.size ()));
					if (Torrent::IsAnnounceSafe (tracker) && (announce.empty () || (!IsI2PAnnounce (announce) && IsI2PAnnounce (tracker))))
						announce = tracker;
				}
				else if (boost::istarts_with (param, namePrefix))
				{
					name = param.substr (namePrefix.size ());
					isName = true;
				}
			}
			std::replace (name.begin (), name.end (), '+', ' '); // before decoding, %2B is a plus
			name = i2p::http::UrlDecode (name);
			boost::trim_if (name, [](char ch) { return ch == ' '; });
			if (isInfoHashFound)
			{
				bool stopped = IsStoppedWhenAdded (paused);
				auto added = AddMagnet (infoHash, name, announce, stopped, true);
				if (added.isNew) TorrentAdded (added.torrent, stopped && paused);
				return added;
			}
		}
		return {};
	}

	TorrentsTunnel::AddedTorrent TorrentsTunnel::AddMagnet (
		const Torrent::InfoHash& infoHash, std::string_view name, std::string_view announce, bool stopped, bool save)
	{
		auto torrent = std::make_shared<Torrent> (infoHash);
		if (!announce.empty ()) torrent->SetAnnounce (announce);
		torrent->SetName (name); // until we get the info
		if (torrent->GetName ().empty ()) torrent->SetName (infoHash.ToHexString ()); // no name or not a usable one
		if (stopped) torrent->SetStopped (true);
		if (!save) return InsertTorrent (torrent);
		return InsertTorrent (torrent, {}, [this, torrent]() { SaveMagnetFile (torrent); });
	}

	void TorrentsTunnel::PostToDisk (std::function<void ()> handler)
	{
		// files of removed torrents are deleted the same way
		PostToService ([this, handler = std::move (handler)]()
			{
				boost::asio::post (GetDiskIOService (), handler);
			});
	}

	void TorrentsTunnel::PostToService (std::function<void ()> handler)
	{
		// the thread belongs to the destination and goes on after we are stopped and deleted
		boost::asio::post (GetService (), [tunnel = weak_from_this (), handler = std::move (handler)]()
			{
				auto s = tunnel.lock ();
				if (s) handler ();
			});
	}

	TorrentsTunnel::AddedTorrent TorrentsTunnel::AddInfoHash (const Torrent::InfoHash& infoHash, std::optional<bool> paused)
	{
		bool stopped = IsStoppedWhenAdded (paused);
		auto added = AddMagnet (infoHash, infoHash.ToHexString (), "", stopped, true);
		if (added.isNew) TorrentAdded (added.torrent, stopped && paused);
		return added;
	}

	TorrentsTunnel::AddedTorrent TorrentsTunnel::InsertTorrent (std::shared_ptr<Torrent> torrent,
		const std::filesystem::path& torrentFilePath, std::function<void ()> save)
	{
		if (!torrent) return {};
		std::lock_guard<std::mutex> l(m_TorrentsMutex);
		auto [it, inserted] = m_Torrents.emplace (torrent->GetInfoHash (), torrent);
		if (!inserted) return { it->second, FindTorrentID (it->second), false };
		int id = 1;
		if (!m_TorrentsByID.empty ())
			id = m_TorrentsByID.rbegin ()->first + 1;
		m_TorrentsByID.emplace (id, torrent);
		if (torrent->IsValid ()) SetTorrentPath (torrent, torrentFilePath); // otherwise a magnet, see UpdateTorrentInfo
		if (!torrent->GetAnnounce ().empty ())
			torrent->SetAnnounceTrackerID (AddTracker (torrent->GetAnnounce (), false)); // add announce to trackers
		if (save) PostToDisk (std::move (save)); // locked, because it might be removed right after that
		return { torrent, id, true };
	}

	void TorrentsTunnel::SetTorrentPath (std::shared_ptr<Torrent> torrent, const std::filesystem::path& torrentFilePath)
	{
		std::string name (torrent->GetName ());
		bool isNew = torrentFilePath.empty () || !IsOwnTorrentFile (torrentFilePath, *torrent);
		if (!isNew) name = torrentFilePath.stem ().string ();
		auto isOnDisk = [&]() // another file, e.g. a damaged one which isn't loaded
			{
				auto path = m_TorrentsDir/std::filesystem::path (name + ".torrent");
				std::error_code ec;
				return isNew && !torrentFilePath.empty () && std::filesystem::exists (path, ec) && !std::filesystem::equivalent (path, torrentFilePath, ec);
			};
		if (isOnDisk () || (isNew && (IsOwnFileName (name) || IsUniqueName (name) || name.size () > MAX_UNIQUE_NAME_LENGTH)) || IsNameUsed (name, *torrent, isNew))
		{
			name = GetUniqueName (*torrent);
			if (IsNameUsed (name, *torrent, isNew)) name = torrent->GetInfoHash ().ToHexString ();
		}
		torrent->SetFullPath (m_TorrentsDir/std::filesystem::path (name));
		for (auto it: torrent->GetFiles ())
		{
			if (torrent->IsSingleFile ())
				it->SetFullPath (torrent->GetFullPath ());
			else
				it->UpdateFullPath (torrent->GetFullPath ());
		}
	}

	bool TorrentsTunnel::IsNameUsed (const std::string& name, const Torrent& torrent, bool isNew) const
	{
		for (const auto& it: m_Torrents)
		{
			if (it.second.get () == &torrent || it.second->GetFullPath ().empty ()) continue;
			auto used = it.second->GetFullPath ().filename ();
			if (used == std::filesystem::path (name)) return true;
			// others which are there already keep their names, because of their data
			if (isNew && boost::istarts_with (used.string (), name))
			{
				auto suffix = used.string ().substr (name.size ()); // e.g. x.torrent from earlier versions, and we are x
				if (suffix.empty () || std::any_of (OWN_FILE_SUFFIXES.begin (), OWN_FILE_SUFFIXES.end (),
					[&suffix](std::string_view it1) { return boost::iequals (suffix, it1); })) return true;
			}
		}
		return false;
	}

	bool TorrentsTunnel::RemoveTorrent (int id, bool deleteFiles)
	{
		std::shared_ptr<Torrent> torrent;
		{
			std::lock_guard<std::mutex> l(m_TorrentsMutex);
			auto it = m_TorrentsByID.find (id);
			if (it == m_TorrentsByID.end ()) return false;
			torrent = it->second.lock ();
			m_TorrentsByID.erase (it);
			if (!torrent) return false;
			m_Torrents.erase (torrent->GetInfoHash ());
			// locked, because its name is free now. See PostToDisk
			PostToService ([this, torrent, deleteFiles]()
				{
					RemoveTorrent (torrent, deleteFiles);
				});
		}
		return true;
	}

	void TorrentsTunnel::RemoveTorrents (const std::vector<int>& ids, bool deleteFiles)
	{
		std::lock_guard<std::mutex> l(m_TorrentsMutex);
		auto torrentsToRemove = FindTorrentsLocked (ids);
		for (const auto& it: torrentsToRemove)
			m_Torrents.erase (it->GetInfoHash ());
		std::erase_if (m_TorrentsByID, [&torrentsToRemove](const auto& it)
			{
				auto torrent = it.second.lock ();
				return !torrent || std::find (torrentsToRemove.begin (), torrentsToRemove.end (), torrent) != torrentsToRemove.end ();
			});
		PostToService ([this, torrentsToRemove = std::move (torrentsToRemove), deleteFiles]()
		{
			for (auto it: torrentsToRemove)
				RemoveTorrent (it, deleteFiles, torrentsToRemove.size ());
		});
	}

	void TorrentsTunnel::RemoveTorrent (std::shared_ptr<Torrent> torrent, bool deleteFiles, size_t numTorrents)
	{
		if (!torrent) return;
		CancelVerification (torrent);
		SetStoppedByHand ({ torrent }, false); // forget it
		StopTorrent (torrent, numTorrents);
		boost::asio::post (GetDiskIOService (), [this, torrent, deleteFiles]()
			{
				// delete magnet file
				auto magnetFile = m_TorrentsDir/(torrent->GetInfoHash ().ToHexString () + ".magnet");
				if (std::filesystem::exists (magnetFile))
					std::filesystem::remove (magnetFile);
				// check path
				auto fullPath = torrent->GetFullPath ();
				if (fullPath.empty ()) return; // magnet without info has no other files
				auto rel = std::filesystem::relative (fullPath, m_TorrentsDir);
				if (rel.empty () || rel == ".")
				{
					LogPrint (eLogError, "TorrentsTunnel: Torrent's path ", fullPath, " is not inside torrents dir ", m_TorrentsDir);
					return;
				}
				// delete torrent file
				auto torrentFilePath = fullPath; torrentFilePath += ".torrent";
				std::error_code ec;
				std::filesystem::remove (torrentFilePath, ec);
				if (ec)
					LogPrint (eLogError, "TorrentsTunnel: Can't delete ", torrentFilePath);
				// delete resume file
				auto resumeFilePath = fullPath; resumeFilePath += ".resume";
				if (std::filesystem::exists (resumeFilePath))
				{
					std::filesystem::remove (resumeFilePath, ec);
					if (ec)
						LogPrint (eLogError, "TorrentsTunnel: Can't delete ", resumeFilePath);
				}
				if (deleteFiles)
				{
					if (!fullPath.empty () && fullPath != m_TorrentsDir && std::filesystem::exists (fullPath))
					{
						std::filesystem::remove_all (fullPath, ec);
						if (ec)
							LogPrint (eLogError, "TorrentsTunnel: Can't delete ", fullPath);
					}
					if (!fullPath.empty () && fullPath != m_TorrentsDir)
					{
						auto partFilePath = fullPath; partFilePath += ".part";
						if (std::filesystem::exists (partFilePath))
						{
							std::filesystem::remove (partFilePath, ec);
							if (ec)
								LogPrint (eLogError, "TorrentsTunnel: Can't delete ", partFilePath);
						}
					}
				}
			});
	}

	int TorrentsTunnel::FindTorrentID (std::shared_ptr<Torrent> torrent) const
	{
		if (torrent)
		{
			auto it = std::find_if (m_TorrentsByID.begin (), m_TorrentsByID.end (),
				[torrent](const auto& torrentByID)
				{
					return torrentByID.second.lock () == torrent;
				});
			if (it != m_TorrentsByID.end ())
				return it->first;
		}
		return 0;
	}

	std::list<std::shared_ptr<Torrent> > TorrentsTunnel::FindTorrents (const std::vector<int>& ids) const
	{
		std::lock_guard<std::mutex> l(m_TorrentsMutex);
		return FindTorrentsLocked (ids);
	}

	std::list<std::shared_ptr<Torrent> > TorrentsTunnel::FindTorrentsLocked (const std::vector<int>& ids) const
	{
		std::list<std::shared_ptr<Torrent> > torrents;
		if (ids.empty ())
			for (const auto& it: m_Torrents)
				torrents.push_back (it.second);
		else
			for (auto id: std::set<int> (ids.begin (), ids.end ()))
				if (auto it = m_TorrentsByID.find (id); it != m_TorrentsByID.end ())
					if (auto torrent = it->second.lock ()) torrents.push_back (torrent);
		return torrents;
	}

	bool TorrentsTunnel::StopTorrent (int id)
	{
		std::shared_ptr<Torrent> torrent;
		{
			std::lock_guard<std::mutex> l(m_TorrentsMutex);
			auto it = m_TorrentsByID.find (id);
			if (it == m_TorrentsByID.end ()) return false;
			torrent = it->second.lock ();
			if (!torrent) return false;
		}
		PostToService ([this, torrent]()
			{
				CancelVerification (torrent);
				StopTorrent (torrent);
				SetStoppedByHand ({ torrent }, true);
			});
		return true;
	}

	void TorrentsTunnel::StopTorrent (std::shared_ptr<Torrent> torrent, size_t numTorrents)
	{
		if (!torrent) return;
		bool wasStopped = torrent->IsStopped ();
		torrent->SetStopped (true);
		torrent->UpdateStatus (i2p::util::GetMonotonicSeconds ());
		// inform trackers that we stopped
		if (!wasStopped) Announce (torrent, eTrackerAnnounceEventStopped, numTorrents);
		// close connections
		auto connections = torrent->GetConnections ();
		for (auto it: connections)
			it->Close ();
		// save bitfield and close files
		boost::asio::post (GetDiskIOService (), [torrent]()
			{
				for (auto it: torrent->GetFiles ())
					it->Close ();
				torrent->SaveTorrentResumeFile ();
			});
	}

	void TorrentsTunnel::StopTorrents (const std::vector<int>& ids)
	{
		auto torrentsToStop = FindTorrents (ids);
		PostToService ([this, torrentsToStop = std::move (torrentsToStop)]()
		{
			for (auto it: torrentsToStop)
			{
				CancelVerification (it);
				StopTorrent (it, torrentsToStop.size ());
			}
			SetStoppedByHand (torrentsToStop, true);
		});
	}

	bool TorrentsTunnel::StartTorrent (int id)
	{
		std::shared_ptr<Torrent> torrent;
		{
			std::lock_guard<std::mutex> l(m_TorrentsMutex);
			auto it = m_TorrentsByID.find (id);
			if (it == m_TorrentsByID.end ()) return false;
			torrent = it->second.lock ();
			if (!torrent) return false;
		}
		PostToService ([this, torrent]()
			{
				SetStoppedByHand ({ torrent }, false);
				StartTorrent (torrent);
			});
		return true;
	}

	void TorrentsTunnel::SetStoppedByHand (const std::list<std::shared_ptr<Torrent> >& torrents, bool isStopped)
	{
		bool isChanged = false;
		for (const auto& it: torrents)
		{
			m_WaitingTorrents.erase (it->GetInfoHash ());
			if (m_State.SetStopped (it->GetInfoHash (), isStopped)) isChanged = true;
		}
		if (m_WaitingTorrents.empty ()) m_StartupTime = 0;
		if (isChanged)
			boost::asio::post (GetDiskIOService (), [this]() { m_State.Save (); });
	}

	bool TorrentsTunnel::IsStoppedAtStart (const Torrent::InfoHash& infoHash)
	{
		if (!IsFlagSet (KEY_AUTO_START, true) || m_State.IsStopped (infoHash)) return true;
		if (!m_StartupTime) return false;
		m_WaitingTorrents.insert (infoHash);
		return true;
	}

	bool TorrentsTunnel::IsStoppedWhenAdded (std::optional<bool> paused) const
	{
		return paused.value_or (!IsFlagSet (KEY_START_ADDED, true));
	}

	void TorrentsTunnel::TorrentAdded (std::shared_ptr<Torrent> torrent, bool isPaused)
	{
		PostToService ([this, torrent, isPaused]
			{
				// not started because of settings only is the same as at start of i2pd
				SetStoppedByHand ({ torrent }, isPaused || (torrent->IsStopped () && IsFlagSet (KEY_AUTO_START, true)));
				if (torrent->IsStopped ()) return;
				Announce (torrent, eTrackerAnnounceEventNone);
			});
	}

	int TorrentsTunnel::GetSecondsToStart () const
	{
		uint64_t startupTime = m_StartupTime, ts = i2p::util::GetMonotonicSeconds ();
		return startupTime > ts ? startupTime - ts : 0;
	}

	void TorrentsTunnel::HandleStartupTimer (const boost::system::error_code& ecode)
	{
		if (ecode == boost::asio::error::operation_aborted || m_IsStopped) return;
		m_StartupTime = 0;
		auto waiting = std::move (m_WaitingTorrents);
		m_WaitingTorrents.clear ();
		for (const auto& it: waiting)
		{
			auto torrent = FindTorrent (it);
			if (!torrent || !torrent->IsStopped () || torrent->GetError () != eTorrentErrorNoError) continue;
			bool isVerifying;
			{
				std::lock_guard<std::mutex> l(m_VerificationMutex);
				isVerifying = (bool)FindVerification (torrent);
			}
			if (isVerifying)
				StartTorrent (torrent); // after verification
			else
				torrent->SetStopped (false); // announced by the next checks at different times
		}
	}

	void TorrentsTunnel::StartTorrent (std::shared_ptr<Torrent> torrent, size_t numTorrents)
	{
		if (!torrent) return;
		if (torrent->IsStopped ())
		{
			std::lock_guard<std::mutex> l(m_VerificationMutex);
			auto verification = FindVerification (torrent);
			if (verification && !verification->isFinalCheck)
			{
				verification->restart = true; // start after verification
				verification->numTorrents = numTorrents;
				return;
			}
		}
		// a manual start retries after an I/O error; otherwise the status update
		// would stop the torrent again right away. The next failed read or write sets it again.
		if (torrent->GetError () == eTorrentErrorFilesystemError)
			torrent->SetError (eTorrentErrorNoError);
		if (torrent->GetError () != eTorrentErrorNoError) return; // malformed or unsupported metainfo
		torrent->SetStopped (false);
		// inform trackers that we started
		Announce (torrent, eTrackerAnnounceEventStarted, numTorrents);
	}

	void TorrentsTunnel::StartTorrents (const std::vector<int>& ids)
	{
		auto torrentsToStart = FindTorrents (ids);
		PostToService ([this, torrentsToStart = std::move (torrentsToStart)]()
		{
			SetStoppedByHand (torrentsToStart, false);
			for (auto it: torrentsToStart)
				StartTorrent (it, torrentsToStart.size ());
		});
	}

	void TorrentsTunnel::VerifyTorrents (const std::vector<int>& ids)
	{
		std::set<int> unique (ids.begin (), ids.end ());
		for (auto id: unique)
			VerifyTorrent (id, unique.size ());
	}

	bool TorrentsTunnel::VerifyTorrent (int id, size_t numTorrents)
	{
		std::shared_ptr<Torrent> torrent;
		{
			std::lock_guard<std::mutex> l(m_TorrentsMutex);
			auto it = m_TorrentsByID.find (id);
			if (it == m_TorrentsByID.end ()) return false;
			torrent = it->second.lock ();
			if (!torrent) return false;
		}
		PostToService ([this, torrent, numTorrents]()
		{
			{
				std::lock_guard<std::mutex> l(m_VerificationMutex);
				if (m_IsVerificationStopped || FindVerification (torrent)) return; // already requested
			}
			bool restart = !torrent->IsStopped ();
			if (restart) StopTorrent (torrent, numTorrents);
			QueueVerification (torrent, restart, false, numTorrents);
		});
		return true;
	}

	bool TorrentsTunnel::ReannounceTorrent (int id)
	{
		std::shared_ptr<Torrent> torrent;
		{
			std::lock_guard<std::mutex> l(m_TorrentsMutex);
			auto it = m_TorrentsByID.find (id);
			if (it == m_TorrentsByID.end ()) return false;
			torrent = it->second.lock ();
		}
		if (!torrent || torrent->IsStopped ()) return false;
		PostToService ([this, torrent]()
			{
				if (!torrent->IsStopped ()) Announce (torrent, eTrackerAnnounceEventNone);
			});
		return true;
	}

	void TorrentsTunnel::ReannounceTorrents (const std::vector<int>& ids)
	{
		auto torrentsToReannounce = FindTorrents (ids);
		PostToService ([this, torrentsToReannounce = std::move (torrentsToReannounce)]()
		{
			for (auto it: torrentsToReannounce)
				if (!it->IsStopped ()) Announce (it, eTrackerAnnounceEventNone, torrentsToReannounce.size ());
		});
	}

	void TorrentsTunnel::UpdateTorrentInfo (std::shared_ptr<Torrent> torrent)
	{
		if (!torrent || torrent->IsStopped ()) return;
		torrent->ParseInfo ();
		if (torrent->GetError () != eTorrentErrorNoError || torrent->GetName ().empty ())
		{
			LogPrint (eLogError, "TorrentsTunnel: Rejecting invalid torrent metadata");
			return;
		}
		if (torrent->IsPrivate ()) PrivateChanged (torrent); // we didn't know that
		std::lock_guard<std::mutex> l(m_TorrentsMutex);
		auto it = m_Torrents.find (torrent->GetInfoHash ());
		if (it == m_Torrents.end () || it->second != torrent) return; // removed meanwhile
		SetTorrentPath (torrent);
		PostToDisk ([this, torrent]() // locked, because it might be removed right after that
			{
				SaveTorrentFile (torrent);
				InitTorrentFiles (torrent);
				// delete magnet file
				auto filename = m_TorrentsDir/(torrent->GetInfoHash ().ToHexString () + ".magnet");
				if (std::filesystem::exists (filename))
					std::filesystem::remove (filename);
			});
	}

	void TorrentsTunnel::Accept ()
	{
		auto localDestination = GetLocalDestination ();
		if (localDestination)
		{
			if (!localDestination->IsAcceptingStreams ()) // set it as default if not set yet
				localDestination->AcceptStreams ([this](std::shared_ptr<i2p::stream::Stream> stream)
					{
						if (stream)
						{
							auto conn = std::make_shared<PeerConnection> (shared_from_this (), stream);
							AddHandler (conn);
							conn->ReceiveHandshake ();
						}
					});
		}
		else
			LogPrint (eLogError, "TorrentsTunnel: Local destination not set");
	}

	void TorrentsTunnel::Announce (std::shared_ptr<Torrent> torrent, TrackerAnnounceEvent event, size_t numTorrents)
	{
		if (numTorrents > 1)
		{
			// at the same time trackers could see that they belong together. Replaces what is still waiting
			auto delay = GetLocalDestination ()->GetRng()() % GetAnnounceVariance (numTorrents);
			auto& pending = m_PendingAnnounces[torrent->GetInfoHash ()];
			if (event == eTrackerAnnounceEventNone && pending.event == eTrackerAnnounceEventStarted)
				event = eTrackerAnnounceEventStarted; // it's an announce as well
			pending = { torrent, event, i2p::util::GetMonotonicMilliseconds () + delay };
			return;
		}
		if (!m_IsStopped) m_PendingAnnounces.erase (torrent->GetInfoHash ()); // Stop is called from another thread
		RequestTorrentTrackers (torrent, event);
		if (event == eTrackerAnnounceEventNone)
		{
			AnnounceToDHT (torrent);
			torrent->SetNextDHTUpdateTime (std::max<uint64_t> (torrent->GetNextDHTUpdateTime (),
				i2p::util::GetMonotonicSeconds () + DHT_TORRENT_INITIAL_UPDATE_INTERVAL));
		}
	}

	void TorrentsTunnel::SendPendingAnnounces (uint64_t ts)
	{
		for (auto it = m_PendingAnnounces.begin (); it != m_PendingAnnounces.end ();)
		{
			if (ts < it->second.time)
			{
				it++;
				continue;
			}
			auto [torrent, event, time] = it->second;
			it = m_PendingAnnounces.erase (it);
			// might be started or stopped one by one meanwhile
			if (torrent->IsStopped () == (event == eTrackerAnnounceEventStopped)) Announce (torrent, event);
		}
	}

	void TorrentsTunnel::RequestTorrentTrackers (std::shared_ptr<Torrent> torrent, TrackerAnnounceEvent event)
	{
		for (size_t i = 0; i < GetNumTrackers (); i++)
			if (RequestTracker (i, torrent, event) && event != eTrackerAnnounceEventStopped)
				// the regular one might be due as well. Not a full interval, this one might get no response
				torrent->SetNextTrackerRequestTime (i, std::max (torrent->GetNextTrackerRequestTime (i),
					i2p::util::GetMonotonicMilliseconds () + MIN_TRACKER_REQUESTS_INTERVAL + GetLocalDestination ()->GetRng()() % TRACKER_REQUESTS_INTERVAL_VARIANCE));
	}

	bool TorrentsTunnel::RequestTracker (size_t trackerID, std::shared_ptr<Torrent> torrent, TrackerAnnounceEvent event)
	{
		if (!torrent) return false;
		if (!IsTrackerUsed (trackerID, *torrent)) return false;
		i2p::http::URL reqURL;
		{
			std::lock_guard<std::mutex> l(m_TrackersMutex);
			reqURL = std::get<0>(m_Trackers[trackerID]);
		}
		if (!reqURL.host.ends_with (".i2p"))
		{
			LogPrint (eLogWarning, "TorrentsTunnel: Non-I2P address ", reqURL.host, " for torrent ", torrent->GetName ());
			return false;
		}
		auto address = GetKnownAddress (reqURL.host);
		if (!address)
		{
			LogPrint (eLogInfo, "TorrentsTunnel: Address of tracker ", reqURL.host, " not found");
			torrent->SetTrackerError (trackerID, "Address not found");
			return true; // try again later
		}
		if (reqURL.schema == "udp")
		{
			auto ts = i2p::util::GetMonotonicMilliseconds ();
			uint64_t currentConnectionID = 0; uint16_t currentFromPort = 0;
			bool connect = false;
			{
				std::lock_guard<std::mutex> l(m_TrackersMutex);
				auto& [announce, common, connectionID, expiration, fromPort] = m_Trackers[trackerID];
				if (connectionID && ts <= expiration)
				{
					currentConnectionID = connectionID;
					currentFromPort = fromPort;
				}
				else if (!expiration || ts >= expiration) // don't connect if pending connection
				{
					connectionID = 0;
					expiration = ts + DATAGRAM_TRACKER_TRANSACTION_TIMEOUT;
					connect = true;
				}
			}
			if (currentConnectionID)
				SendAnnounceToDatagramTracker (trackerID, currentConnectionID, torrent, reqURL.host, reqURL.port, currentFromPort, event);
			else if (connect)
				ConnectToDatagramTracker (trackerID, reqURL.host, reqURL.port);
			return true;
		}
		std::map<std::string, std::string> params;
		params.emplace ("info_hash", torrent->GetHexStringInfoHash ());
		params.emplace ("peer_id", m_PeerID);
		params.emplace ("ip", GetLocalDestination ()->GetIdentity ()->ToBase64 () + ".i2p");
		params.emplace ("port", std::to_string (TORRENT_PORT)); // 6881
		params.emplace ("compact", "1");
		params.emplace ("uploaded", std::to_string (torrent->GetUploaded ()));
		params.emplace ("downloaded", std::to_string (torrent->GetLength () - torrent->GetLeft ()));
		params.emplace ("left", torrent->GetLength () ? std::to_string (torrent->GetLeft ()): "1"); // phony 1 for magnet
		int numWant = 0;
		if (!torrent->IsComplete () && (event == eTrackerAnnounceEventNone || event == eTrackerAnnounceEventStarted))
			numWant = TRACKER_MAX_NUM_WANT;
		params.emplace ("numwant", std::to_string (numWant));
		if (event != eTrackerAnnounceEventNone)
			params.emplace ("event", TrackerAnnounceEventStr[event]);
		reqURL.create_query (params);

		auto req = std::make_shared<boost::beast::http::request<boost::beast::http::string_body> >(boost::beast::http::verb::get, reqURL.to_string (true), 11); // HTTP 1.1
		req->set (boost::beast::http::field::host, reqURL.host);
		req->set (boost::beast::http::field::user_agent, "I2PSocketEepGet");
		req->keep_alive (false); // Connection: close
		CreateStream ([tunnel = GetWeakPtr (), req, torrent, trackerID, event](std::shared_ptr<i2p::stream::Stream> stream)
			{
				if (stream) SendTrackerRequest (tunnel, stream, torrent, req, trackerID, event);
			}, address, reqURL.port);
		return true;
	}

	void TorrentsTunnel::SendTrackerRequest (std::weak_ptr<TorrentsTunnel> tunnel, std::shared_ptr<i2p::stream::Stream> stream, std::shared_ptr<Torrent> torrent,
		std::shared_ptr<boost::beast::http::request<boost::beast::http::string_body> > req, size_t trackerID, TrackerAnnounceEvent event)
	{
		auto s = tunnel.lock ();
		// might be private or paused since the stream was requested. If the tunnel is deleted trackers have to know that we stopped
		if ((s && !s->IsTrackerUsed (trackerID, *torrent)) || ((!s || torrent->IsStopped ()) && event != eTrackerAnnounceEventStopped))
		{
			stream->AsyncClose ();
			return;
		}
		auto httpStream = std::make_shared<i2p::client::BoostAsyncStream>(stream);
		boost::beast::http::async_write (*httpStream, *req,
			[tunnel, httpStream, torrent, req, trackerID](const boost::beast::error_code& ecode, size_t bytes_transferred)
			{
				if (!ecode) ReceiveTrackerResponse (tunnel, httpStream, torrent, trackerID);
			});
	}

	void TorrentsTunnel::ReceiveTrackerResponse (std::weak_ptr<TorrentsTunnel> tunnel, std::shared_ptr<i2p::client::BoostAsyncStream> httpStream,
		std::shared_ptr<Torrent> torrent, size_t trackerID)
	{
		auto buf = std::make_shared<boost::beast::flat_buffer> ();
		auto res = std::make_shared<boost::beast::http::response<boost::beast::http::string_body> >();
		boost::beast::http::async_read (*httpStream, *buf, *res,
			[tunnel, httpStream, torrent, buf, res, trackerID](const boost::beast::error_code& ecode, size_t bytes_transferred)
			{
				httpStream->GetStream ()->AsyncClose ();
				auto s = tunnel.lock ();
				if (ecode || !s || s->m_IsStopped) return;
				if (res->result () == boost::beast::http::status::ok)
				{
					torrent->ParseTrackerResponse (trackerID, res->body ());
					s->ConnectToPeers (torrent, trackerID);
				}
				else
					LogPrint (eLogWarning, "TorrentsTunnel: Tracker ", trackerID, " response code ", res->result_int());
			});
	}

	void TorrentsTunnel::ConnectToPeer (std::shared_ptr<Torrent> torrent, const i2p::data::IdentHash& peer,
		PeerConnectionOrigin origin)
	{
		if (!torrent || torrent->IsConnectedToPeer (peer)) return;
		LogPrint (eLogDebug, "TorrentsTunnel: Connecting to peer ", peer.ToBase32 () + ".b32.i2p");
		if (peer == GetLocalDestination ()->GetIdentHash ())
		{
			LogPrint (eLogInfo, "TorrentsTunnel: Can't connect to self");
			return;
		}
		CreateStream ([tunnel = GetWeakPtr (), torrent, peer, origin](std::shared_ptr<i2p::stream::Stream> stream)
			{
				auto s = tunnel.lock ();
				if (stream && (!s || s->m_IsStopped))
					stream->AsyncClose ();
				else if (stream)
				{
					LogPrint (eLogDebug, "TorrentsTunnel: Connected to peer ", peer.ToBase32 () + ".b32.i2p");
					auto connection = std::make_shared<PeerConnection>(s, stream, torrent, origin);
					s->AddHandler (connection);
					connection->Connect ();
				}
				else
					LogPrint (eLogInfo, "TorrentsTunnel: Can't connect to peer ", peer.ToBase32 () + ".b32.i2p");
			}, std::make_shared<i2p::client::Address>(peer), TORRENT_PORT);
	}

	size_t TorrentsTunnel::ConnectToPeers (std::shared_ptr<Torrent> torrent)
	{
		if (!torrent || torrent->IsComplete ()) return 0;
		bool isPrivate = IsPrivate (*torrent);
		std::unordered_set<i2p::data::IdentHash> peers;
		for (bool isOwn: { true, false }) // a peer might be known from several trackers
		{
			if (!isOwn && isPrivate) break;
			for (size_t i = 0; i < GetNumTrackers (); i++)
				if (IsOwnTracker (i, *torrent) == isOwn)
					for (const auto& it: torrent->GetNonConnectedPeers (i))
						if (peers.insert (it).second)
							ConnectToPeer (torrent, it, isOwn ? ePeerConnectionOriginTracker : ePeerConnectionOriginOpenTracker);
		}
		return peers.size ();
	}

	size_t TorrentsTunnel::ConnectToPeers (std::shared_ptr<Torrent> torrent, size_t trackerID)
	{
		if (!torrent || torrent->IsComplete ()) return 0;
		auto origin = IsOwnTracker (trackerID, *torrent) ? ePeerConnectionOriginTracker : ePeerConnectionOriginOpenTracker;
		if (!CanConnectToPeer (*torrent, origin)) return 0; // private since the request was sent
		int numPeersToConnect = 0;
		auto peersToConnect = torrent->GetNonConnectedPeers (trackerID);
		if (!peersToConnect.empty ())
		{
			for (const auto& it: peersToConnect)
			{
				ConnectToPeer (torrent, it, origin);
				numPeersToConnect++;
				if (numPeersToConnect >= MAX_NUM_PEERS_TO_CONNECT) break;
			}
		}
		return numPeersToConnect;
	}

	void TorrentsTunnel::ConnectToNewPeers (std::shared_ptr<Torrent> torrent,
		std::unordered_set<i2p::data::IdentHash>& newPeers, PeerConnectionOrigin origin)
	{
		if (!torrent || torrent->IsComplete () || !CanConnectToPeer (*torrent, origin)) return;
		if (!newPeers.empty ())
		{
			int numPeersToConnect = 0;
			for (const auto& it: newPeers)
				if (!torrent->IsConnectedToPeer (it))
				{
					ConnectToPeer (torrent, it, origin);
					numPeersToConnect++;
					if (numPeersToConnect >= MAX_NUM_PEERS_TO_CONNECT) break;
				}
		}
	}

	void TorrentsTunnel::ScheduleTrackerRequestsCheck ()
	{
		m_TrackerRequestsCheckTimer.expires_after (std::chrono::milliseconds(TRACKER_REQUESTS_CHECK_TIMEOUT));
		m_TrackerRequestsCheckTimer.async_wait (GetTimerHandler (&TorrentsTunnel::HandleTrackerRequestsCheckTimer));
	}

	void TorrentsTunnel::HandleTrackerRequestsCheckTimer (const boost::system::error_code& ecode)
	{
		if (ecode != boost::asio::error::operation_aborted && !m_IsStopped)
		{
			auto ts = i2p::util::GetMonotonicMilliseconds ();
			if (!m_DatragramTrackerTransactions.empty ())
			{
				// cleanup  expired transactions
				auto it = m_DatragramTrackerTransactions.begin ();
				while (it != m_DatragramTrackerTransactions.end ())
				{
					if (ts > std::get<3>(it->second) + DATAGRAM_TRACKER_TRANSACTION_TIMEOUT)
						it = m_DatragramTrackerTransactions.erase (it);
					else
						it++;
				}
			}
			SendPendingAnnounces (ts);
			auto numTrackers = GetNumTrackers ();
			auto torrents = GetTorrents ();
			for (const auto& torrent: torrents)
			{
				if (!torrent->IsStopped () && !m_PendingAnnounces.contains (torrent->GetInfoHash ()))
				{
					for (size_t i = 0; i < numTrackers; i++)
					{
						if (!IsTrackerUsed (i, *torrent)) continue;
						if (!torrent->GetNextTrackerRequestTime (i)) // first time
						{
							auto initialInterval = GetLocalDestination ()->GetRng()() %
								GetAnnounceVariance (torrents.size ());
							if (initialInterval <= TRACKER_REQUESTS_CHECK_TIMEOUT) initialInterval = 0; // request immeditely
							torrent->SetNextTrackerRequestTime (i, ts + initialInterval);
						}
						if (ts >= torrent->GetNextTrackerRequestTime (i))
						{
							if (i2p::util::GetSecondsSinceEpoch () > torrent->GetLastTrackerUpdateTime (i) + 2*torrent->GetInterval (i)/1000 && torrent->GetTrackerError (i).empty ())
							{
								torrent->SetTrackerError (i, "No response");
								torrent->SetInterval (i, MIN_TRACKER_REQUESTS_INTERVAL); // try again shortly
							}
							if (RequestTracker (i, torrent, eTrackerAnnounceEventNone))
							{
								auto nextInterval = torrent->GetInterval (i) + GetLocalDestination ()->GetRng()() % TRACKER_REQUESTS_INTERVAL_VARIANCE;
								torrent->SetNextTrackerRequestTime (i, ts + nextInterval);
							}
						}
					}
					if (SupportsDHT () && !IsPrivate (*torrent))
					{
						uint64_t nextUpdateTime = torrent->GetNextDHTUpdateTime ()*1000;
						if (nextUpdateTime)
						{
							if (ts >= nextUpdateTime)
							{
								AnnounceToDHT (torrent);
								if (torrent->GetLastDHTAnnounceTime ())
									torrent->SetNextDHTUpdateTime (ts/1000 + DHT_TORRENT_UPDATE_INTERVAL +
										GetLocalDestination ()->GetRng()() % DHT_TORRENT_UPDATE_INTERVAL_VARIANCE);
								else
									torrent->SetNextDHTUpdateTime (ts/1000 + DHT_TORRENT_INITIAL_UPDATE_INTERVAL +
										GetLocalDestination ()->GetRng()() % DHT_TORRENT_INITIAL_UPDATE_INTERVAL_VARIANCE);
							}
						}
						else
							torrent->SetNextDHTUpdateTime (ts/1000 + DHT_TORRENT_INITIAL_UPDATE_INTERVAL +
								GetLocalDestination ()->GetRng()() % DHT_TORRENT_INITIAL_UPDATE_INTERVAL_VARIANCE);
					}
				}
			}
			ScheduleTrackerRequestsCheck ();
		}
	}

	void TorrentsTunnel::ScheduleKeepAliveCheck ()
	{
		m_KeepAliveCheckTimer.expires_after (std::chrono::seconds(PEER_KEEP_ALIVE_CHECK_INTERVAL));
		m_KeepAliveCheckTimer.async_wait (GetTimerHandler (&TorrentsTunnel::HandleKeepAliveCheckTimer));
	}

	void TorrentsTunnel::HandleKeepAliveCheckTimer (const boost::system::error_code& ecode)
	{
		if (ecode != boost::asio::error::operation_aborted && !m_IsStopped)
		{
			auto ts = i2p::util::GetMonotonicSeconds ();
			IterateHandlers ([ts](std::shared_ptr<i2p::client::I2PServiceHandler> handler)
				{
					if (handler)
						std::static_pointer_cast<PeerConnection>(handler)->CheckKeepAlive (ts);
				});
			ScheduleKeepAliveCheck ();
		}
	}

	void TorrentsTunnel::ScheduleReconnectCheck ()
	{
		m_ReconnectCheckTimer.cancel ();
		m_ReconnectCheckTimer.expires_after (std::chrono::seconds(RECONNECT_CHECK_INTERVAL));
		m_ReconnectCheckTimer.async_wait (GetTimerHandler (&TorrentsTunnel::HandleReconnectCheckTimer));
	}

	void TorrentsTunnel::HandleReconnectCheckTimer (const boost::system::error_code& ecode)
	{
		if (ecode != boost::asio::error::operation_aborted && !m_IsStopped)
		{
			auto ts = i2p::util::GetMonotonicSeconds ();
			for (const auto& torrent: GetTorrents ())
				if (ts > torrent->GetNextReconnectTime ())
				{
					if (!torrent->IsComplete () && !torrent->IsStopped ())
					{
						auto numPeers = ConnectToPeers (torrent);
						if (numPeers)
							LogPrint (eLogDebug, "TorrentsTunnel: Reconnecting to ", numPeers, " peers");
					}
					torrent->SetNextReconnectTime (ts + RECONNECT_INTERVAL + GetLocalDestination ()->GetRng ()() % RECONNECT_INTERVAL_VARIANCE);
				}

			ScheduleReconnectCheck ();
		}
	}

	void TorrentsTunnel::ScheduleStatusUpdate ()
	{
		m_TorrentsStatusUpdateTimer.cancel ();
		m_TorrentsStatusUpdateTimer.expires_after (std::chrono::seconds(TORRENTS_STATUS_UPDATE_CHECK_INTERVAL));
		m_TorrentsStatusUpdateTimer.async_wait (GetTimerHandler (&TorrentsTunnel::HandleTorrentsStatusUpdateTimer));
	}

	void TorrentsTunnel::HandleTorrentsStatusUpdateTimer (const boost::system::error_code& ecode)
	{
		if (ecode != boost::asio::error::operation_aborted && !m_IsStopped)
		{
			auto ts = i2p::util::GetMonotonicSeconds ();
			for (const auto& torrent: GetTorrents ())
				if (ts > torrent->GetNextUpdateStatusTime ())
				{
					if (!torrent->IsStopped () && torrent->GetError () != eTorrentErrorNoError)
						StopTorrent (torrent); // I/O error, also while seeding
					else if (!torrent->IsStopped () && (torrent->IsActive () || !torrent->IsComplete ()))
					{
						if (torrent->UpdateStatus (ts))
						{
							if (!torrent->IsComplete ())
								VerifyAndCompleteTorrent (torrent);
						}
						else
							UpdatePeersPerPiece (torrent);
					}
					else
						torrent->ReleaseInactivePieces (ts); // stopped or idle complete torrent
					boost::asio::post (GetDiskIOService (), [torrent, ts]()
					{
						for (auto it: torrent->GetFiles ())
							if (ts > it->GetLastAccessTime () + TORRENT_FILE_INACTIVITY_TIMEOUT)
								it->Close ();
					});
					torrent->SetNextUpdateStatusTime (ts + TORRENTS_STATUS_UPDATE_INTERVAL + GetLocalDestination ()->GetRng ()() % TORRENTS_STATUS_UPDATE_INTERVAL_VARIANCE);
				}
			ScheduleStatusUpdate ();
		}
	}

	void TorrentsTunnel::UpdatePeersPerPiece (std::shared_ptr<Torrent> torrent)
	{
		if (!torrent) return;
		torrent->StartCountingPeers ();
		IterateHandlers ([torrent](std::shared_ptr<i2p::client::I2PServiceHandler> handler)
			{
				if (handler)
				{
					auto conn = std::static_pointer_cast<PeerConnection>(handler);
					if (conn->GetTorrent () == torrent)
						torrent->ApplyPeerRemoteBitfield (conn->GetRemoteBitfield ());
				}
			});
	}

	void TorrentsTunnel::HandleRecvFromI2PRaw (uint16_t fromPort, uint16_t toPort, const uint8_t * buf, size_t len)
	{
		if (m_DHT && toPort == m_DHT->GetRPort ())
		{
			m_DHT->HandleRawDatagram (buf, len);
			return;
		}
		// response from tracker
		if (len < 8) return;
		uint32_t action = bufbe32toh (buf);
		switch (action)
		{
			case eDatagramTrackerActionConnect:
				HandleConnectResponse (buf + 4, len - 4);
			break;
			case eDatagramTrackerActionAnnounce:
				HandleAnnounceResponse (buf + 4, len - 4);
			break;
			case eDatagramTrackerActionError:
				HandleErrorResponse (buf + 4, len - 4);
			break;
			default:
				LogPrint (eLogInfo, "TorrentsTunnel: Unexpected action ", action, " from tracker");
		}
	}

	void TorrentsTunnel::HandleErrorResponse (const uint8_t * buf, size_t len)
	{
		uint32_t transactionID = bufbe32toh (buf);
		LogPrint (eLogDebug, "TorrentsTunnel: Datagram tracker action error response ", transactionID);
		auto it = m_DatragramTrackerTransactions.find (transactionID);
		if (it == m_DatragramTrackerTransactions.end ())
		{
			LogPrint (eLogInfo, "TorrentsTunnel: Datagram tracker transaction ", transactionID, " not found");
			return;
		}
		std::string_view error ((const char *)(buf + 4), len - 4);
		LogPrint (eLogInfo, "TorrentsTunnel: Datagram tracker error response: ", error);
		auto [trackerID, fromPort, torrent, ts] = it->second;
		if (!torrent.expired ()) // response to announce
			torrent.lock ()->SetTrackerError (trackerID, error);
		m_DatragramTrackerTransactions.erase (it);
	}

	void TorrentsTunnel::ConnectToDatagramTracker (size_t trackerID, std::string_view dest, uint16_t port)
	{
		LogPrint (eLogDebug, "TorrentsTunnel: Connecting to datagram tracker ", dest, ":", port);
		auto address = GetKnownAddress (dest);
		if (address && address->IsIdentHash ())
		{
			auto localDestination = GetLocalDestination ();
			auto dgramDest = localDestination->GetDatagramDestination ();
			if (dgramDest)
			{
				uint8_t connectRequest[16];
				htobe64buf (connectRequest, 0x41727101980); // protocol_id
				htobe32buf (connectRequest + 8, eDatagramTrackerActionConnect); // action
				uint32_t transactionID = localDestination->GetRng()();
				htobe32buf (connectRequest + 12, transactionID); // transactionID
				uint16_t fromPort = localDestination->GetRng()() % 1000 + 6000;
				if (m_DHT && fromPort == m_DHT->GetRPort ()) fromPort++;
				auto session = dgramDest->GetSession (address->identHash);
				if (session)
				{
					m_DatragramTrackerTransactions.emplace (transactionID, std::make_tuple (
						trackerID, fromPort, std::shared_ptr<Torrent>(nullptr), i2p::util::GetMonotonicMilliseconds ()));
					session->SetVersion (i2p::datagram::eDatagramV2); // send datagram2
					dgramDest->SendDatagram (session, connectRequest, 16, fromPort, port);
					dgramDest->FlushSendQueue (session);
				}
				else
					LogPrint (eLogInfo, "TorrentsTunnel: Can't obtain datagram session to ", dest);
			}
			else
				LogPrint (eLogError, "TorrentsTunnel: Datagram destination is not avaliable");
		}
		else
			LogPrint (eLogInfo, "TorrentsTunnel: Tracker not found: ", dest);
	}

	void TorrentsTunnel::HandleConnectResponse (const uint8_t * buf, size_t len)
	{
		if (len < 12)
		{
			LogPrint (eLogInfo, "TorrentsTunnel: Unexpected connect response length ", len + 4);
			return;
		}
		uint32_t transactionID = bufbe32toh (buf);
		LogPrint (eLogDebug, "TorrentsTunnel: Datagram tracker action connect response ", transactionID);
		auto it = m_DatragramTrackerTransactions.find (transactionID);
		if (it == m_DatragramTrackerTransactions.end ())
		{
			LogPrint (eLogInfo, "TorrentsTunnel: Datagram tracker transaction ", transactionID, " not found");
			return;
		}
		uint64_t connectionID = bufbe64toh (buf + 4);
		int lifetime = DATAGRAM_TRACKER_CONNECTION_EXPIRATION;
		if (len >= 14)
		{
			lifetime = std::max (bufbe16toh (buf + 12)*1000, DATAGRAM_TRACKER_CONNECTION_EXPIRATION);
			LogPrint (eLogDebug, "TorrentsTunnel: Datagram tracker connection lifetime set to ", lifetime/1000, " seconds");
		}
		auto [trackerID, fromPort, torrent, ts] = it->second;
		std::lock_guard<std::mutex> l(m_TrackersMutex);
		if (trackerID < m_Trackers.size ())
		{
			auto& [announce, common, connID, connExpiration, connFromPort] = m_Trackers[trackerID];
			connID = connectionID;
			connExpiration = i2p::util::GetMonotonicMilliseconds () + lifetime;
			connFromPort = fromPort;
		}
		m_DatragramTrackerTransactions.erase (it);
	}

	void TorrentsTunnel::SendAnnounceToDatagramTracker (size_t trackerID, uint64_t connectionID,
		std::shared_ptr<Torrent> torrent, std::string_view dest, uint16_t port,
		uint16_t fromPort, TrackerAnnounceEvent event)
	{
		LogPrint (eLogDebug, "TorrentsTunnel: Sending announce to datagram tracker ", dest, ":", port);
		auto address = GetKnownAddress (dest);
		if (address && address->IsIdentHash ())
		{
			auto localDestination = GetLocalDestination ();
			auto dgramDest = localDestination->GetDatagramDestination ();
			if (dgramDest)
			{
				uint8_t announce[98];
				htobe64buf (announce, connectionID); // connection_id
				htobe32buf (announce + 8, eDatagramTrackerActionAnnounce); // action
				uint32_t transactionID = localDestination->GetRng()();
				htobe32buf (announce + 12, transactionID); // transaction_id
				memcpy (announce + 16, torrent->GetInfoHash ().data (), 20); // info_hash
				memcpy (announce + 36, m_PeerID.data (), 20); // peer_id
				auto left = torrent->GetLeft ();
				htobe64buf (announce + 56, torrent->GetLength () - left); // downloaded
				htobe64buf (announce + 64, torrent->GetLength () ? left : 1); // left, phony 1 for magnet
				htobe64buf (announce + 72, torrent->GetUploaded ()); // uploaded
				htobe32buf (announce + 80, event); // event
				htobe32buf (announce + 84, 0); // IP address 0:not used
				htobe32buf (announce + 88, 0); // key, ignored
				int numWant = 0;
				if (!torrent->IsComplete () && (event == eTrackerAnnounceEventNone || event == eTrackerAnnounceEventStarted))
					numWant = TRACKER_MAX_NUM_WANT;
				htobe32buf (announce + 92, numWant); // num_want
				htobe16buf (announce + 96, fromPort); // from port
				auto session = dgramDest->GetSession (address->identHash);
				if (session)
				{
					m_DatragramTrackerTransactions.emplace (transactionID, std::make_tuple (
						trackerID, fromPort, torrent, i2p::util::GetMonotonicMilliseconds ()));
					session->SetVersion (i2p::datagram::eDatagramV3); // send datagram3
					dgramDest->SendDatagram (session, announce, 98, fromPort, port);
					dgramDest->FlushSendQueue (session);
				}
				else
					LogPrint (eLogInfo, "TorrentsTunnel: Can't obtain datagram session");
			}
		}
		else
			LogPrint (eLogInfo, "TorrentsTunnel: Tracker not found: ", dest);
	}

	void TorrentsTunnel::HandleAnnounceResponse (const uint8_t * buf, size_t len)
	{
		if (len < 16)
		{
			LogPrint (eLogInfo, "TorrentsTunnel: Unexpected announce response length ", len + 4);
			return;
		}
		uint32_t transactionID = bufbe32toh (buf);
		LogPrint (eLogDebug, "TorrentsTunnel: Datagram tracker action announce response ", transactionID);
		auto it = m_DatragramTrackerTransactions.find (transactionID);
		if (it == m_DatragramTrackerTransactions.end ())
		{
			LogPrint (eLogInfo, "TorrentsTunnel: Datagram tracker transaction ", transactionID, " not found");
			return;
		}
		auto [trackerID, fromPort, torrent, ts] = it->second;
		if (!torrent.expired ())
		{
			uint32_t interval = bufbe32toh (buf + 4);
			uint32_t leechers = bufbe32toh (buf + 8);
			uint32_t seeders = bufbe32toh (buf + 12);
			torrent.lock ()->HandleDatagramTrackerResponse (trackerID, interval, buf + 16, len - 16, seeders, leechers);
		}
		m_DatragramTrackerTransactions.erase (it);
	}

	int TorrentsTunnel::AddTracker (std::string_view announce, bool isCommon)
	{
		if (announce.empty () || !Torrent::IsAnnounceSafe (announce)) return -1;
		i2p::http::URL reqURL (announce);
		if (!reqURL.host.ends_with (".i2p"))
		{
			LogPrint (eLogInfo, "TorrentsTunnel: Non-I2P address ", reqURL.host, " in tracker announce");
			return -1;
		}
		std::lock_guard<std::mutex> l(m_TrackersMutex);
		int id = FindTracker (reqURL);
		if (id >= 0) return id; // existing
		m_Trackers.emplace_back (TrackerInfo{ announce, isCommon, 0, 0, 0 });
		return m_Trackers.size () - 1;
	}

	void TorrentsTunnel::SendDHTPingQuery (const i2p::data::IdentHash& toIdent, uint16_t toPort)
	{
		PostToService ([this, toIdent, toPort]()
			{
				if (m_DHT) m_DHT->SendPingQuery (toIdent, toPort);
			});
	}

	static bool IsSameHost (const std::string& host1, const std::string& host2) // might be another name of the same address
	{
		if (boost::iequals (host1, host2)) return true;
		auto addr1 = GetKnownAddress (host1);
		if (!addr1) return false;
		auto addr2 = GetKnownAddress (host2);
		return addr2 && *addr1 == *addr2;
	}

	bool TorrentsTunnel::IsPrivateTracker (const Torrent& torrent) const
	{
		if (m_PrivateTrackers.empty () || torrent.GetAnnounce ().empty ()) return false;
		auto host = i2p::http::URL (torrent.GetAnnounce ()).host;
		return std::any_of (m_PrivateTrackers.begin (), m_PrivateTrackers.end (), [&host](const auto& it) { return IsSameHost (host, it.host); });
	}

	bool TorrentsTunnel::IsPrivate (const Torrent& torrent) const
	{
		if (torrent.IsPrivate ()) return true;
		std::lock_guard<std::mutex> l(m_TrackersMutex);
		return IsPrivateTracker (torrent);
	}

	bool TorrentsTunnel::CanConnectToPeer (const Torrent& torrent, PeerConnectionOrigin origin) const
	{
		return origin == ePeerConnectionOriginTracker || origin == ePeerConnectionOriginIncoming || !IsPrivate (torrent);
	}

	void TorrentsTunnel::PrivateChanged (std::shared_ptr<Torrent> torrent)
	{
		if (!IsPrivate (*torrent)) return;
		if (m_DHT) m_DHT->RemoveTorrent (torrent->GetInfoHash ());
		IterateHandlers ([this, &torrent](std::shared_ptr<i2p::client::I2PServiceHandler> handler)
			{
				auto conn = std::static_pointer_cast<PeerConnection>(handler);
				if (conn && conn->GetTorrent () == torrent && !CanConnectToPeer (*torrent, conn->GetOrigin ()))
					conn->Close ();
			});
	}

	void TorrentsTunnel::AnnounceToDHT (std::shared_ptr<Torrent> torrent)
	{
		if (m_DHT && !IsPrivate (*torrent)) m_DHT->GetPeersAndAnnounce (torrent);
	}

	int TorrentsTunnel::FindTracker (const i2p::http::URL& url) const
	{
		auto it = std::find_if (m_Trackers.begin (), m_Trackers.end (),
			[&url](const TrackerInfo& tracker) { return IsSameHost (url.host, std::get<0>(tracker).host); });
		return it != m_Trackers.end () ? it - m_Trackers.begin () : -1;
	}

	std::string TorrentsTunnel::GetTrackerAnnounce (size_t id) const
	{
		std::lock_guard<std::mutex> l(m_TrackersMutex);
		return (id < m_Trackers.size ()) ? std::get<0>(m_Trackers[id]).to_string () : "";
	}

	size_t TorrentsTunnel::GetNumTrackers () const
	{
		std::lock_guard<std::mutex> l(m_TrackersMutex);
		return m_Trackers.size ();
	}

	bool TorrentsTunnel::IsTrackerUsed (size_t id, const Torrent& torrent) const
	{
		std::lock_guard<std::mutex> l(m_TrackersMutex);
		if (id >= m_Trackers.size ()) return false;
		return (std::get<1>(m_Trackers[id]) && !torrent.IsPrivate () && !IsPrivateTracker (torrent)) ||
			IsOwnTrackerImpl (id, torrent);
	}

	bool TorrentsTunnel::IsOwnTracker (size_t id, const Torrent& torrent) const
	{
		std::lock_guard<std::mutex> l(m_TrackersMutex);
		return id < m_Trackers.size () && IsOwnTrackerImpl (id, torrent);
	}

	bool TorrentsTunnel::IsOwnTrackerImpl (size_t id, const Torrent& torrent) const
	{
		return torrent.GetAnnounceTrackerID () == (int)id ||
			boost::iequals (std::get<0>(m_Trackers[id]).host, i2p::http::URL (torrent.GetAnnounce ()).host);
	}

	void TorrentsTunnel::ApplyTrackers ()
	{
		std::vector<i2p::http::URL> urls;
		if (m_Settings->UseOpenTrackers ())
			for (const auto& it: m_Settings->GetTrackers ())
				if (it.open)
				{
					i2p::http::URL url (it.announce);
					if (url.schema == "udp" && !url.port)
						url.port = DATAGRAM_TRACKER_DEFAULT_PORT;
					urls.push_back (std::move (url));
				}
		// udp goes last and replaces http of the same host
		std::stable_partition (urls.begin (), urls.end (), [](const auto& it) { return it.schema != "udp"; });
		std::vector<i2p::http::URL> privateTrackers;
		for (const auto& it: m_Settings->GetTrackers ())
			if (it.isPrivate) privateTrackers.emplace_back (it.announce);
		std::lock_guard<std::mutex> l(m_TrackersMutex);
		m_PrivateTrackers = std::move (privateTrackers);
		for (auto& it: m_Trackers)
			std::get<1>(it) = false; // torrents with this tracker still use it
		for (auto& it: urls)
		{
			int id = FindTracker (it);
			if (id < 0)
				m_Trackers.emplace_back (TrackerInfo{ std::move (it), true, 0, 0, 0 });
			else if (std::get<0>(m_Trackers[id]).to_string () != it.to_string ())
				m_Trackers[id] = TrackerInfo{ std::move (it), true, 0, 0, 0 };
			else
				std::get<1>(m_Trackers[id]) = true;
		}
		m_AreTrackersFromSettings = true;
	}

	void TorrentsTunnel::ApplyLimits ()
	{
		m_Limits->Set (m_Settings->GetNumber (KEY_UP_LIMIT)*1000, m_Settings->GetNumber (KEY_DOWN_LIMIT)*1000,
			m_Settings->GetNumber (KEY_UPLOADER_LIMIT));
	}

	bool TorrentsTunnel::AreKeysShared () const
	{
		auto localDestination = GetLocalDestination ();
		return localDestination && localDestination->GetRefCounter () > 1;
	}

	void TorrentsTunnel::ApplySettings ()
	{
		if (!m_Settings) return;
		if (m_Settings->IsDHTEnabled ())
			StartDHT ();
		else
			StopDHT ();
		if (m_Settings->AreTrackersChanged () || m_AreTrackersFromSettings)
			ApplyTrackers ();
		PostToService ([this, tunnel = weak_from_this ()]()
			{
				auto s = tunnel.lock ();
				if (!s) return;
				ApplyLimits ();
				for (const auto& it: GetTorrents ()) PrivateChanged (it); // type of tracker
			});
		bool areFilesReadable = m_Settings->GetFlag (KEY_FILES_READABLE);
		if (m_AreFilesReadable.exchange (areFilesReadable) != areFilesReadable) // otherwise permissions are not our business
			PostToService ([this, tunnel = weak_from_this ()]() // files of a magnet are set there
				{
					auto s = tunnel.lock ();
					if (!s) return;
					for (const auto& it: GetTorrents ())
						if (!it->GetFiles ().empty ()) // known already, otherwise see InitTorrentFiles
							boost::asio::post (GetDiskIOService (), [this, it]() { SetFilesReadable (it); });
				});
		auto localDestination = GetLocalDestination ();
		auto numbers = GetTunnelNumbers ();
		// only if they were changed, the pool might use others because of explicit peers
		if (numbers != m_TunnelNumbers && localDestination && !AreKeysShared ()) // don't change numbers of another tunnel
		{
			localDestination->GetTunnelPool ()->Reconfigure (numbers[0], numbers[1], numbers[2], numbers[3]);
			m_TunnelNumbers = numbers;
		}
	}

	std::array<int, 4> TorrentsTunnel::GetTunnelNumbers () const
	{
		return
		{
			m_Settings->GetTunnelOption (i2p::client::I2CP_PARAM_INBOUND_TUNNEL_LENGTH),
			m_Settings->GetTunnelOption (i2p::client::I2CP_PARAM_OUTBOUND_TUNNEL_LENGTH),
			m_Settings->GetTunnelOption (i2p::client::I2CP_PARAM_INBOUND_TUNNELS_QUANTITY),
			m_Settings->GetTunnelOption (i2p::client::I2CP_PARAM_OUTBOUND_TUNNELS_QUANTITY)
		};
	}

	void TorrentsTunnel::StartDHT ()
	{
		PostToService ([this, tunnel = weak_from_this ()]()
		{
			auto s = tunnel.lock ();
			if (s && !m_DHT && !m_IsStopped)
			{
				m_DHT = std::make_shared<TorrentsDHT>(*this, TORRENT_PORT + (GetLocalDestination () ?
					GetLocalDestination ()->GetRng()() % (65535 - TORRENT_PORT - 1) : 1), m_DHTFileName);
				m_DHT->Start ();
			}
		});
	}

	void TorrentsTunnel::StopDHT ()
	{
		PostToService ([this, tunnel = weak_from_this ()]()
		{
			auto s = tunnel.lock ();
			if (s && m_DHT)
			{
				m_DHT->Stop ();
				m_DHT = nullptr;
			}
		});
	}

	void TorrentsTunnel::QueueVerification (std::shared_ptr<Torrent> torrent, bool restart, bool isFinalCheck, size_t numTorrents)
	{
		if (!torrent) return;
		std::lock_guard<std::mutex> l(m_VerificationMutex);
		if (m_IsVerificationStopped || FindVerification (torrent)) return;
		torrent->SetQueuedToVerify (true);
		m_VerificationQueue.push_back (std::make_shared<Verification>(Verification{ torrent, restart, isFinalCheck, false, false, {}, numTorrents }));
		if (!m_CurrentVerification)
			StartNextVerification ();
	}

	std::shared_ptr<TorrentsTunnel::Verification> TorrentsTunnel::FindVerification (std::shared_ptr<Torrent> torrent) const
	{
		if (m_CurrentVerification && m_CurrentVerification->torrent == torrent && !m_CurrentVerification->cancelled)
			return m_CurrentVerification;
		for (const auto& it: m_VerificationQueue)
			if (it->torrent == torrent) return it;
		return nullptr;
	}

	void TorrentsTunnel::StartNextVerification ()
	{
		m_CurrentVerification = nullptr;
		if (m_VerificationQueue.empty ()) return;
		m_CurrentVerification = m_VerificationQueue.front ();
		m_VerificationQueue.pop_front ();
		m_CurrentVerification->torrent->SetVerifying (true);
		m_CurrentVerification->torrent->SetQueuedToVerify (false);
		// we start verification from disk I/O thread to make sure all pending pieces get written
		boost::asio::post (GetDiskIOService (), [this, verification = m_CurrentVerification]()
			{
				RunVerification (verification);
			});
	}

	void TorrentsTunnel::RunVerification (std::shared_ptr<Verification> verification)
	{
		{
			std::lock_guard<std::mutex> l(m_VerificationMutex);
			if (m_IsVerificationStopped || verification != m_CurrentVerification) return;
			if (verification->isFinalCheck && verification->torrent->IsComplete ())
				verification->cancelled = true; // was completed in the meantime
			if (!verification->cancelled)
			{
				try
				{
					m_VerifyingTorrent = std::async (std::launch::async, [this, verification]()
						{
							bool success = false;
							try
							{
								success = verification->torrent->Verify (verification->damagedPieces);
								if (!success && !verification->torrent->HasReadableFiles ())
									verification->filesFailed = true;
							}
							catch (const std::exception& ex)
							{
								LogPrint (eLogError, "TorrentsTunnel: Verification exception: ", ex.what ());
							}
							PostVerificationComplete (verification, success);
						});
					return;
				}
				catch (const std::system_error& ex)
				{
					LogPrint (eLogError, "TorrentsTunnel: Can't start verification: ", ex.what ());
				}
			}
		}
		PostVerificationComplete (verification, false);
	}

	void TorrentsTunnel::PostVerificationComplete (std::shared_ptr<Verification> verification, bool success)
	{
		std::lock_guard<std::mutex> l(m_VerificationMutex);
		if (m_IsVerificationStopped) return;
		boost::asio::post (GetService (), [tunnel = weak_from_this (), verification, success]()
			{
				auto s = std::static_pointer_cast<TorrentsTunnel>(tunnel.lock ());
				if (s) s->VerificationComplete (verification, success);
			});
	}

	void TorrentsTunnel::VerificationComplete (std::shared_ptr<Verification> verification, bool success)
	{
		auto torrent = verification->torrent;
		{
			std::lock_guard<std::mutex> l(m_VerificationMutex);
			if (m_IsVerificationStopped || verification != m_CurrentVerification) return;
			if (m_VerifyingTorrent.valid ())
				m_VerifyingTorrent.get (); // about to return
			if (!verification->cancelled && !verification->filesFailed && !verification->damagedPieces.empty ())
			{
				LogPrint (eLogWarning, "TorrentsTunnel: ", verification->damagedPieces.size (), " damaged pieces found in ", torrent->GetName ());
				for (auto it: verification->damagedPieces)
					torrent->GetPiece (it).InvalidateAllBlocks ();
				verification->damagedPieces.clear ();
				if (torrent->IsComplete ())
				{
					if (torrent->HasPaddings ()) torrent->SetPaddingBlocks ();
					// not complete anymore, we get back here after that
					boost::asio::post (GetDiskIOService (), [this, verification]()
						{
							ResetCompleteTorrent (verification);
						});
					return;
				}
			}
			torrent->SetVerifying (false);
			StartNextVerification ();
			if (verification->cancelled) return;
		}
		if (verification->filesFailed)
		{
			// e.g. disk is not mounted. Don't download everything again
			LogPrint (eLogError, "TorrentsTunnel: Can't access files of ", torrent->GetName ());
			torrent->SetError (eTorrentErrorFilesystemError);
			return;
		}
		LogPrint (success ? eLogInfo : eLogWarning, "TorrentsTunnel: Torrent verification ",
			success ? "succeeded " : "failed ", torrent->GetName ());
		if (verification->isFinalCheck)
		{
			if (success)
				CompleteTorrent (torrent);
			else
			{
				// we must close connections to send new bitfield
				auto connections = torrent->GetConnections ();
				for (auto it: connections)
					it->Close ();
			}
		}
		else if (verification->restart)
			StartTorrent (torrent, verification->numTorrents);
	}

	void TorrentsTunnel::ResetCompleteTorrent (std::shared_ptr<Verification> verification)
	{
		auto torrent = verification->torrent;
		bool removed;
		{
			std::lock_guard<std::mutex> l(m_VerificationMutex);
			if (m_IsVerificationStopped) return;
			removed = FindTorrent (torrent->GetInfoHash ()) != torrent;
		}
		if (!removed && !torrent->SetIncomplete ())
			verification->filesFailed = true;
		PostVerificationComplete (verification, false);
	}

	void TorrentsTunnel::CancelVerification (std::shared_ptr<Torrent> torrent)
	{
		std::lock_guard<std::mutex> l(m_VerificationMutex);
		auto verification = FindVerification (torrent);
		if (!verification) return;
		verification->cancelled = true;
		if (verification == m_CurrentVerification)
		{
			// the next one starts when Verify returns
			torrent->CancelVerification ();
			torrent->SetVerifying (false);
		}
		else
		{
			m_VerificationQueue.remove (verification);
			torrent->SetQueuedToVerify (false);
		}
	}

	void TorrentsTunnel::StopVerification ()
	{
		std::future<void> verifyingTorrent;
		{
			std::lock_guard<std::mutex> l(m_VerificationMutex);
			m_IsVerificationStopped = true;
			for (const auto& it: m_VerificationQueue)
				it->torrent->SetQueuedToVerify (false);
			m_VerificationQueue.clear ();
			if (m_CurrentVerification)
			{
				m_CurrentVerification->torrent->CancelVerification ();
				m_CurrentVerification->torrent->SetVerifying (false);
				m_CurrentVerification = nullptr;
			}
			verifyingTorrent = std::move (m_VerifyingTorrent);
		}
		if (verifyingTorrent.valid ())
			verifyingTorrent.wait ();
	}
}
}

#endif // NO_TORRENTS
