/*
* Copyright (c) 2026, The PurpleI2P Project
*
* This file is part of Purple i2pd project and licensed under BSD3
*
* See full license text in LICENSE file at top of project tree
*/

#ifndef NO_TORRENTS

#ifndef TORRENTS_TUNNEL_H__
#define TORRENTS_TUNNEL_H__

#include <string>
#include <string_view>
#include <memory>
#include <filesystem>
#include <array>
#include <atomic>
#include <vector>
#include <list>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <mutex>
#include <functional>
#include <future>
#include <boost/asio.hpp>
#include <boost/beast.hpp>
#include "HTTP.h"
#include "I2PService.h"
#include "util.h"
#include "BoostStream.h"
#include "Torrents.h"
#include "TorrentsDHT.h"
#include "TorrentsLimits.h"
#include "TorrentsSettings.h"
#include "TorrentsState.h"

namespace i2p
{
namespace torrents
{
	constexpr uint16_t TORRENT_PORT = 6881; //  not used by required by protocol
	constexpr uint16_t DATAGRAM_TRACKER_DEFAULT_PORT = 6969;
	constexpr int TRACKER_RESPONSE_TIMEOUT = 8; // in seconds
	constexpr int DATAGRAM_TRACKER_TRANSACTION_TIMEOUT = 10000; // in milliseconds
	constexpr int DATAGRAM_TRACKER_CONNECTION_EXPIRATION = 60000; // in milliseconds
	constexpr int TRACKER_REQUESTS_CHECK_TIMEOUT = 1900; // in milliseconds
	constexpr int RECONNECT_INTERVAL = 45; // in seconds
	constexpr int RECONNECT_INTERVAL_VARIANCE = 30; // in seconds
	constexpr int RECONNECT_CHECK_INTERVAL = 30; // in seconds
	constexpr int TRACKER_REQUESTS_INTERVAL_VARIANCE = 3000; // in milliseconds
	constexpr int TRACKER_INITIAL_REQUEST_INTERVAL_VARIANCE = 31000; // in milliseconds
	constexpr int TRACKER_INITIAL_REQUEST_BATCH_SIZE = 50;
	constexpr int PEER_KEEP_ALIVE_CHECK_INTERVAL = 15; // in seconds
	constexpr int TORRENTS_STATUS_UPDATE_INTERVAL = 9; // in seconds
	constexpr int TORRENTS_STATUS_UPDATE_INTERVAL_VARIANCE = 7; // in seconds
	constexpr int TORRENTS_STATUS_UPDATE_CHECK_INTERVAL = 8; // in seconds
	constexpr int TRACKER_MAX_NUM_WANT = 25;
	constexpr int MAX_NUM_PEERS_TO_CONNECT = 25;

	enum DatagramTrackerAction
	{
		eDatagramTrackerActionConnect = 0,
		eDatagramTrackerActionAnnounce = 1,
		eDatagramTrackerActionError = 3
	};

	enum TrackerAnnounceEvent
	{
		eTrackerAnnounceEventNone = 0,
		eTrackerAnnounceEventCompleted = 1,
		eTrackerAnnounceEventStarted = 2,
		eTrackerAnnounceEventStopped = 3,
		eTrackerNumAnnounceEvents
	};

	constexpr std::array<std::string_view, eTrackerNumAnnounceEvents> TrackerAnnounceEventStr
	{
		"", "completed", "started", "stopped"
	};

	constexpr int STOP_DHT_TIMEOUT = 5; // in seconds

	class TorrentsTunnel final: public i2p::client::I2PService
	{
		private:

			class DiskIOService: private i2p::util::RunnableServiceWithWork
			{
				public:

					DiskIOService (): RunnableServiceWithWork ("TDiskIO") {}
					auto& GetService () { return GetIOService (); }
					void Start () { StartIOService (); }
					void Stop () { StopWorkAndFinishTasks (); }
			};

			struct Verification
			{
				std::shared_ptr<Torrent> torrent;
				bool restart; // start torrent after verification
				bool isFinalCheck; // of finished download
				bool cancelled;
				bool filesFailed; // can't be read or renamed
				std::vector<size_t> damagedPieces;
				size_t numTorrents = 1; // stopped and started together with this one
			};

			using TrackerInfo = std::tuple<i2p::http::URL, bool, uint64_t, uint64_t, uint16_t>;
			// (announce url, common, connection_id, connection expiration time in monotonic milliseconds, connection from_port)

		public:

			TorrentsTunnel (std::string_view name, std::shared_ptr<i2p::client::ClientDestination> localDestination,
				std::string_view torrentsDir, std::string_view trackers = "", bool dht = true, std::string_view dhtFileName = "",
				bool web = true, std::shared_ptr<TorrentsSettings> settings = nullptr);

			void Start () override;
			void Stop () override;
			auto& GetDiskIOService () { return m_DiskIOService.GetService (); };

			const std::string& GetPeerID () const { return m_PeerID; }
			const std::filesystem::path& GetTorrentsDir () const { return m_TorrentsDir; }
			bool CanAddTorrents () const { return m_CanAddTorrents; }
			const std::shared_ptr<TorrentsSettings>& GetSettings () const { return m_Settings; }
			void ApplySettings (); // everything that doesn't need restart
			bool AreKeysShared () const; // with another tunnel
			std::string GetTrackerAnnounce (size_t id) const;
			size_t GetNumTrackers () const;
			bool IsTrackerUsed (size_t id, const Torrent& torrent) const; // common or torrent's own
			bool IsPrivate (const Torrent& torrent) const; // because of torrent itself or its tracker
			bool CanConnectToPeer (const Torrent& torrent, PeerConnectionOrigin origin) const;
			int AddTracker (std::string_view announce, bool isCommon); // tarckerID or -1 if not inserted
			std::shared_ptr<Torrent> FindTorrent (const Torrent::InfoHash& infoHash) const;
			std::shared_ptr<Torrent> FindTorrentByID (int id) const;
			std::vector<int> GetTorrentIDs () const;
			std::list<std::shared_ptr<Torrent> > GetTorrents () const;
			struct AddedTorrent
			{
				std::shared_ptr<Torrent> torrent; // nullptr if it's not valid
				int id = 0;
				bool isNew = false; // false if it was there already
			};
			AddedTorrent AddTorrent (std::string_view torrentFileContent, std::optional<bool> paused = {}); // without paused settings decide
			AddedTorrent AddMagnet (std::string_view magnet, std::optional<bool> paused = {});
			AddedTorrent AddInfoHash (const Torrent::InfoHash& infoHash, std::optional<bool> paused = {});
			void UpdateTorrentInfo (std::shared_ptr<Torrent> torrent); // magnet
			bool RemoveTorrent (int id, bool deleteFiles);
			void RemoveTorrents (const std::vector<int>& ids, bool deleteFiles); // all if empty
			bool StopTorrent (int id);
			void StopTorrents (const std::vector<int>& ids); // all if empty
			bool StartTorrent (int id);
			void StartTorrents (const std::vector<int>& ids); // all if empty
			int GetSecondsToStart () const; // of torrents waiting after start of i2pd, 0 if they don't wait
			bool VerifyTorrent (int id, size_t numTorrents = 1);
			void VerifyTorrents (const std::vector<int>& ids); // none if empty
			bool ReannounceTorrent (int id);
			void ReannounceTorrents (const std::vector<int>& ids); // all if empty
			void ConnectToNewPeers (std::shared_ptr<Torrent> torrent, std::unordered_set<i2p::data::IdentHash>& newPeers, PeerConnectionOrigin origin);
			void SendDHTPingQuery (const i2p::data::IdentHash& toIdent, uint16_t toPort);
			std::pair<uint16_t, uint16_t> GetDHTPorts () const { return { m_DHT ? m_DHT->GetPort () : 0, m_DHT ? m_DHT->GetRPort () : 0 }; }
			const std::shared_ptr<TorrentsLimits>& GetLimits () const { return m_Limits; }
			bool SupportsDHT () const { return (bool)m_DHT; }
			const std::shared_ptr<TorrentsDHT>& GetDHT () const { return m_DHT; }
			void StartDHT ();
			void StopDHT ();
			std::atomic<int>& GetLastSpeedLimit (bool isUp) { return m_LastSpeedLimits[isUp ? 0 : 1]; }
			bool SupportsWeb () const { return m_Web; }

			const char* GetName() const override { return m_Name.c_str (); }

		private:


			void Accept ();
			void ReadTorrentFiles ();
			void ReadTorrentFile (const std::filesystem::path& torrentFilePath) { AddTorrentFile (torrentFilePath, LoadTorrentFile (torrentFilePath)); }
			std::shared_ptr<Torrent> LoadTorrentFile (const std::filesystem::path& torrentFilePath) const; // nullptr if it's not valid
			void AddTorrentFile (const std::filesystem::path& torrentFilePath, std::shared_ptr<Torrent> torrent);
			void SaveTorrentFile (std::shared_ptr<Torrent> torrent);
			void InitTorrentFiles (std::shared_ptr<Torrent> torrent);
			void SaveMagnetFile (std::shared_ptr<Torrent> torrent);
			void ReadMagnetFile (const std::filesystem::path& magnetFilePath);
			AddedTorrent AddMagnet (const Torrent::InfoHash& infoHash, std::string_view name, std::string_view announce, bool stopped, bool save = false);
			AddedTorrent InsertTorrent (std::shared_ptr<Torrent> torrent, const std::filesystem::path& torrentFilePath = {},
				std::function<void ()> save = nullptr); // in disk thread if it's new. Returns the one that is there already otherwise
			void SetTorrentPath (std::shared_ptr<Torrent> torrent, const std::filesystem::path& torrentFilePath = {}); // empty for a new one, m_TorrentsMutex must be locked
			bool IsNameUsed (const std::string& name, const Torrent& torrent, bool isNew) const; // by files of another one, m_TorrentsMutex must be locked
			bool IsContent (const std::filesystem::path& path) const; // of a torrent
			void PostToService (std::function<void ()> handler); // does nothing if we are deleted meanwhile
			void PostToDisk (std::function<void ()> handler); // after files of torrents removed so far are deleted
			void RemoveTorrent (std::shared_ptr<Torrent> torrent, bool deleteFiles, size_t numTorrents = 1);
			int FindTorrentID (std::shared_ptr<Torrent> torrent) const; // 0 if not found
			void CompleteTorrent (std::shared_ptr<Torrent> torrent);
			void VerifyAndCompleteTorrent (std::shared_ptr<Torrent> torrent);
			std::list<std::shared_ptr<Torrent> > FindTorrents (const std::vector<int>& ids) const; // all if empty
			std::list<std::shared_ptr<Torrent> > FindTorrentsLocked (const std::vector<int>& ids) const; // m_TorrentsMutex must be locked
			void StopInService (); // in tunnel's thread, or if it's not running anymore
			std::function<void (const boost::system::error_code&)> GetTimerHandler (void (TorrentsTunnel::*handler)(const boost::system::error_code&));
			void StopTorrent (std::shared_ptr<Torrent> torrent, size_t numTorrents = 1); // how many at the same time
			void StartTorrent (std::shared_ptr<Torrent> torrent, size_t numTorrents = 1);
			void Announce (std::shared_ptr<Torrent> torrent, TrackerAnnounceEvent event, size_t numTorrents = 1); // later if more than one
			void SendPendingAnnounces (uint64_t ts); // monotonic milliseconds
			void SetStoppedByHand (const std::list<std::shared_ptr<Torrent> >& torrents, bool isStopped);
			bool IsStoppedAtStart (const Torrent::InfoHash& infoHash);
			bool IsStoppedWhenAdded (std::optional<bool> paused) const;
			void TorrentAdded (std::shared_ptr<Torrent> torrent, bool isPaused); // by somebody, not at start
			bool IsFlagSet (std::string_view key, bool defaultValue) const { return m_Settings ? m_Settings->GetFlag (key) : defaultValue; }
			void HandleStartupTimer (const boost::system::error_code& ecode);
			int FindTracker (const i2p::http::URL& url) const; // -1 if not found, m_TrackersMutex must be locked
			void ApplyTrackers ();
			bool IsOwnTracker (size_t id, const Torrent& torrent) const; // torrent names it
			bool IsOwnTrackerImpl (size_t id, const Torrent& torrent) const; // m_TrackersMutex must be locked
			bool IsPrivateTracker (const Torrent& torrent) const; // m_TrackersMutex must be locked
			void PrivateChanged (std::shared_ptr<Torrent> torrent); // disconnect from peers which are not allowed anymore
			void AnnounceToDHT (std::shared_ptr<Torrent> torrent);
			void SetFilesReadable (std::shared_ptr<Torrent> torrent); // in disk thread, as in m_AreFilesReadable
			void ApplyLimits (); // in the service thread
			std::array<int, 4> GetTunnelNumbers () const; // inbound and outbound length, inbound and outbound quantity
			bool RequestTracker (size_t trackerID, std::shared_ptr<Torrent> torrent, TrackerAnnounceEvent event);
			void RequestTorrentTrackers (std::shared_ptr<Torrent> torrent, TrackerAnnounceEvent event);
			// static because a response might come after the tunnel is deleted
			static void SendTrackerRequest (std::weak_ptr<TorrentsTunnel> tunnel, std::shared_ptr<i2p::stream::Stream> stream, std::shared_ptr<Torrent> torrent,
				std::shared_ptr<boost::beast::http::request<boost::beast::http::string_body> > req, size_t trackerID, TrackerAnnounceEvent event);
			static void ReceiveTrackerResponse (std::weak_ptr<TorrentsTunnel> tunnel, std::shared_ptr<i2p::client::BoostAsyncStream> httpStream,
				std::shared_ptr<Torrent> torrent, size_t trackerID);
			std::weak_ptr<TorrentsTunnel> GetWeakPtr () { return std::static_pointer_cast<TorrentsTunnel>(weak_from_this ().lock ()); }

			void ScheduleTrackerRequestsCheck ();
			void HandleTrackerRequestsCheckTimer (const boost::system::error_code& ecode);

			void ScheduleKeepAliveCheck ();
			void HandleKeepAliveCheckTimer (const boost::system::error_code& ecode);

			void ScheduleReconnectCheck ();
			void HandleReconnectCheckTimer (const boost::system::error_code& ecode);

			void ScheduleStatusUpdate ();
			void HandleTorrentsStatusUpdateTimer (const boost::system::error_code& ecode);

			void ConnectToPeer (std::shared_ptr<Torrent> torrent, const i2p::data::IdentHash& peer, PeerConnectionOrigin origin);
			size_t ConnectToPeers (std::shared_ptr<Torrent> torrent);
			size_t ConnectToPeers (std::shared_ptr<Torrent> torrent, size_t trackerID);
			void UpdatePeersPerPiece (std::shared_ptr<Torrent> torrent);

			void HandleRecvFromI2PRaw (uint16_t fromPort, uint16_t toPort, const uint8_t * buf, size_t len);
			void ConnectToDatagramTracker (size_t trackerID, std::string_view dest, uint16_t port);
			void HandleConnectResponse (const uint8_t * buf, size_t len);
			void HandleErrorResponse (const uint8_t * buf, size_t len);
			void HandleAnnounceResponse (const uint8_t * buf, size_t len);
			void SendAnnounceToDatagramTracker (size_t trackerID, uint64_t connectionID,
				std::shared_ptr<Torrent> torrent, std::string_view dest, uint16_t port,
				uint16_t fromPort, TrackerAnnounceEvent event);

			// torrents are verified one by one
			void QueueVerification (std::shared_ptr<Torrent> torrent, bool restart, bool isFinalCheck, size_t numTorrents = 1);
			std::shared_ptr<Verification> FindVerification (std::shared_ptr<Torrent> torrent) const; // m_VerificationMutex must be locked
			void StartNextVerification (); // m_VerificationMutex must be locked
			void RunVerification (std::shared_ptr<Verification> verification); // in disk I/O thread
			void PostVerificationComplete (std::shared_ptr<Verification> verification, bool success);
			void VerificationComplete (std::shared_ptr<Verification> verification, bool success);
			void ResetCompleteTorrent (std::shared_ptr<Verification> verification); // in disk I/O thread
			void CancelVerification (std::shared_ptr<Torrent> torrent);
			void StopVerification ();

		private:

			std::string m_Name, m_DHTFileName, m_PeerID; // 20 characters
			std::filesystem::path m_TorrentsDir;
			std::shared_ptr<TorrentsSettings> m_Settings;
			TorrentsState m_State;
			struct PendingAnnounce
			{
				std::shared_ptr<Torrent> torrent;
				TrackerAnnounceEvent event = eTrackerAnnounceEventNone;
				uint64_t time = 0; // monotonic milliseconds
			};
			std::map<Torrent::InfoHash, PendingAnnounce> m_PendingAnnounces; // of several torrents, in tunnel's thread
			std::set<Torrent::InfoHash> m_WaitingTorrents; // for the startup timer
			std::atomic<uint64_t> m_StartupTime { 0 }; // when they start, monotonic seconds
			const std::shared_ptr<TorrentsLimits> m_Limits;
			bool m_CanAddTorrents = true;
			std::vector<TrackerInfo> m_Trackers; // index is tracker ID, never remove
			std::vector<i2p::http::URL> m_PrivateTrackers;
			std::atomic<bool> m_AreFilesReadable = false; // by others
			mutable std::mutex m_TrackersMutex; // for both
			bool m_AreTrackersFromSettings = false;
			std::array<int, 4> m_TunnelNumbers {}; // of settings, used by the tunnel pool
			std::map<Torrent::InfoHash, std::shared_ptr<Torrent> > m_Torrents;
			std::map<int, std::weak_ptr<Torrent> > m_TorrentsByID;
			mutable std::mutex m_TorrentsMutex;
			boost::asio::steady_timer m_TrackerRequestsCheckTimer, m_KeepAliveCheckTimer,
				m_ReconnectCheckTimer, m_TorrentsStatusUpdateTimer, m_StartupTimer;
			DiskIOService m_DiskIOService;
			std::unordered_map<uint32_t, std::tuple<size_t, uint16_t, std::weak_ptr<Torrent>, uint64_t > > m_DatragramTrackerTransactions;
			// transactionID->(trackerID, from_port, torrent, timestamp monotonic milliseconds)
			std::shared_ptr<TorrentsDHT> m_DHT; // switched in the service thread
			std::array<std::atomic<int>, 2> m_LastSpeedLimits { 100, 100 }; // up, down in KB/s, for RPC while they are off
			std::atomic<bool> m_IsStopped { false }; // DHT must not be started and timers must do nothing anymore
			bool m_Web;
			// verifying
			mutable std::mutex m_VerificationMutex; // for everything below
			std::list<std::shared_ptr<Verification> > m_VerificationQueue;
			std::shared_ptr<Verification> m_CurrentVerification;
			bool m_IsVerificationStopped = false;
			std::future<void> m_VerifyingTorrent; // last member, because destructor waits for it
	};

}
}

#endif

#endif // NO_TORRENTS
