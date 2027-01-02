/*
* Copyright (c) 2026, The PurpleI2P Project
*
* This file is part of Purple i2pd project and licensed under BSD3
*
* See full license text in LICENSE file at top of project tree
*/

#ifndef NO_TORRENTS

#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <iterator>
#include <system_error>
#include <boost/algorithm/hex.hpp>
#include <boost/algorithm/string.hpp>
#include <openssl/sha.h>
#include "Destination.h"
#include "HTTP.h"
#include "Log.h"
#include "TorrentsSettings.h"

namespace i2p
{
namespace torrents
{
	static constexpr std::string_view SETTINGS_DIR = "torrents-settings";
	static constexpr std::string_view KEY_DATA_DIR = "data-directory";
	static constexpr std::string_view KEY_DHT = "dht-enabled";
	static constexpr std::string_view KEY_USE_OPEN_TRACKERS = "use-open-trackers";
	static constexpr std::string_view KEY_TRACKERS = "trackers";
	static constexpr std::string_view KEY_I2CP_OPTIONS = "i2cp-options";
	static constexpr std::string_view KEY_THEME = "theme";
	static constexpr std::string_view KEY_REFRESH = "refresh-seconds";

	struct NumberSetting
	{
		std::string_view key, i2cpName;
		int defaultValue, min, max;
		bool isZeroAllowed = false; // besides min to max
	};
	static constexpr std::array<NumberSetting, 9> NUMBERS
	{{
		{ "inbound-quantity", i2p::client::I2CP_PARAM_INBOUND_TUNNELS_QUANTITY, i2p::client::DEFAULT_INBOUND_TUNNELS_QUANTITY, 1, 10 },
		{ "outbound-quantity", i2p::client::I2CP_PARAM_OUTBOUND_TUNNELS_QUANTITY, i2p::client::DEFAULT_OUTBOUND_TUNNELS_QUANTITY, 1, 10 },
		{ "inbound-length", i2p::client::I2CP_PARAM_INBOUND_TUNNEL_LENGTH, i2p::client::DEFAULT_INBOUND_TUNNEL_LENGTH, 1, 4 }, // without hops others can find our router, tunnels.conf only
		{ "outbound-length", i2p::client::I2CP_PARAM_OUTBOUND_TUNNEL_LENGTH, i2p::client::DEFAULT_OUTBOUND_TUNNEL_LENGTH, 1, 4 },
		{ "page-size", "", 50, 10, 1000 },
		{ KEY_STARTUP_DELAY, "", 0, 0, 60 }, // minutes
		{ KEY_UPLOADER_LIMIT, "", 0, 0, 999 }, // 0 is unlimited, also below
		{ KEY_UP_LIMIT, "", 0, 5, 1000000, true }, // KB/s
		{ KEY_DOWN_LIMIT, "", 0, 10, 1000000, true }
	}};
	static constexpr std::array<std::pair<std::string_view, bool>, 5> FLAGS // key, default
	{{
		{ KEY_AUTO_START, true },
		{ KEY_START_ADDED, true },
		{ KEY_FILES_READABLE, false },
		{ "smart-sorting", false },
		{ "collapsible-panels", true }
	}};
	// options with own settings, keys and access control are missing on purpose
	enum I2CPOptionType { eI2CPOptionNumber, eI2CPOptionBool, eI2CPOptionString };
	struct I2CPOption
	{
		std::string_view name;
		I2CPOptionType type;
		int min, max;
	};
	static constexpr std::array I2CP_OPTIONS
	{
		I2CPOption { i2p::client::I2CP_PARAM_INBOUND_TUNNELS_LENGTH_VARIANCE, eI2CPOptionNumber, -4, 4 },
		I2CPOption { i2p::client::I2CP_PARAM_OUTBOUND_TUNNELS_LENGTH_VARIANCE, eI2CPOptionNumber, -4, 4 },
		I2CPOption { i2p::client::I2CP_PARAM_INBOUND_NICKNAME, eI2CPOptionString, 0, 0 },
		I2CPOption { i2p::client::I2CP_PARAM_OUTBOUND_NICKNAME, eI2CPOptionString, 0, 0 },
		I2CPOption { i2p::client::I2CP_PARAM_EXPLICIT_PEERS, eI2CPOptionString, 0, 0 },
		I2CPOption { i2p::client::I2CP_PARAM_TRUSTED_ROUTERS, eI2CPOptionString, 0, 0 },
		I2CPOption { i2p::client::I2CP_PARAM_TAGS_TO_SEND, eI2CPOptionNumber, 0, 1000 },
		I2CPOption { i2p::client::I2CP_PARAM_RATCHET_INBOUND_TAGS, eI2CPOptionNumber, 0, 5000 },
		I2CPOption { i2p::client::I2CP_PARAM_DONT_PUBLISH_LEASESET, eI2CPOptionBool, 0, 0 },
		I2CPOption { i2p::client::I2CP_PARAM_LEASESET_TYPE, eI2CPOptionNumber, 1, 5 },
		I2CPOption { i2p::client::I2CP_PARAM_LEASESET_ENCRYPTION_TYPE, eI2CPOptionString, 0, 0 },
		I2CPOption { i2p::client::I2CP_PARAM_MIN_TUNNEL_LATENCY, eI2CPOptionNumber, 0, 600000 },
		I2CPOption { i2p::client::I2CP_PARAM_MAX_TUNNEL_LATENCY, eI2CPOptionNumber, 0, 600000 },
		I2CPOption { i2p::client::I2CP_PARAM_STREAMING_INITIAL_ACK_DELAY, eI2CPOptionNumber, 0, 60000 },
		I2CPOption { i2p::client::I2CP_PARAM_STREAMING_MAX_OUTBOUND_SPEED, eI2CPOptionNumber, 1, 2147483647 },
		I2CPOption { i2p::client::I2CP_PARAM_STREAMING_MAX_INBOUND_SPEED, eI2CPOptionNumber, 1, 2147483647 },
		I2CPOption { i2p::client::I2CP_PARAM_STREAMING_ANSWER_PINGS, eI2CPOptionBool, 0, 0 },
		I2CPOption { i2p::client::I2CP_PARAM_STREAMING_PROFILE, eI2CPOptionNumber, 1, 2 },
		I2CPOption { i2p::client::I2CP_PARAM_STREAMING_MAX_CONCURRENT_STREAMS, eI2CPOptionNumber, 1, 65535 },
		I2CPOption { i2p::client::I2CP_PARAM_STREAMING_MAX_CONNS_PER_MINUTE, eI2CPOptionNumber, 1, 65535 },
		I2CPOption { i2p::client::I2CP_PARAM_STREAMING_MAX_WINDOW_SIZE, eI2CPOptionNumber, 1, 1024 },
		I2CPOption { i2p::client::I2CP_PARAM_STREAMING_MAX_RESENDS, eI2CPOptionNumber, 1, 100 },
		I2CPOption { i2p::client::I2CP_PARAM_STREAMING_DONT_SIGN, eI2CPOptionBool, 0, 0 }
	};

	// the same as in I2PSnark
	static constexpr std::array<std::array<std::string_view, 3>, 5> KNOWN_TRACKERS // name, website, announce
	{{
		{ "Postman", "http://tracker2.postman.i2p/", "http://tracker2.postman.i2p/announce.php" },
		{ "DgTrack", "http://opentracker.dg2.i2p/", "http://w7tpbzncbcocrqtwwm3nezhnnsw4ozadvi2hmvzdhrqzfxfum7wa.b32.i2p/a" },
		{ "DgTrack (UDP)", "http://opentracker.dg2.i2p/", "udp://w7tpbzncbcocrqtwwm3nezhnnsw4ozadvi2hmvzdhrqzfxfum7wa.b32.i2p:6969/" },
		{ "InsulaOcculta", "http://tracker.insulaocculta.i2p/", "http://2rv2kch37xsn2fqdz6huyevq76njop4inumscnspklh3ufo7mkwa.b32.i2p/a" },
		{ "InsulaOcculta (UDP)", "http://tracker.insulaocculta.i2p/", "udp://2rv2kch37xsn2fqdz6huyevq76njop4inumscnspklh3ufo7mkwa.b32.i2p:6969/" }
	}};

	static constexpr size_t MAX_NUM_TRACKERS = 200;
	static constexpr size_t MAX_NAME_LENGTH = 100;
	static constexpr size_t MAX_STRING_LENGTH = 2000;

	bool SaveFile (const std::filesystem::path& filePath, std::string_view content)
	{
		std::error_code ec;
		auto dir = filePath.parent_path ();
		if (std::filesystem::create_directories (dir, ec) && !ec)
			std::filesystem::permissions (dir, std::filesystem::perms::owner_all, ec);
		auto tmpPath = filePath; tmpPath += ".tmp";
		{
			std::ofstream f (tmpPath, std::ofstream::binary | std::ofstream::trunc);
			if (f)
				std::filesystem::permissions (tmpPath, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write, ec);
			f << content;
			f.close ();
			if (!f)
			{
				LogPrint (eLogError, "TorrentsSettings: Can't write ", tmpPath.string ());
				std::filesystem::remove (tmpPath, ec);
				return false;
			}
		}
		std::filesystem::rename (tmpPath, filePath, ec);
		if (ec)
		{
			LogPrint (eLogError, "TorrentsSettings: Can't write ", filePath.string (), ": ", ec.message ());
			std::filesystem::remove (tmpPath, ec);
			return false;
		}
		return true;
	}

	std::filesystem::path NormalizeDir (const std::filesystem::path& dir)
	{
		std::error_code ec;
		auto p = std::filesystem::weakly_canonical (dir, ec);
		if (ec) return {};
		p = p.lexically_normal ();
		if (!p.has_filename ()) p = p.parent_path (); // strip trailing separator
		return p;
	}

	bool IsSameOrSubPath (const std::filesystem::path& p, const std::filesystem::path& base)
	{
		auto [ip, ib] = std::mismatch (p.begin (), p.end (), base.begin (), base.end ());
		return ib == base.end ();
	}

	static bool IsPrintable (std::string_view s, bool allowSpace)
	{
		return std::none_of (s.begin (), s.end (), [allowSpace](unsigned char c) { return c < 0x20 || c == 0x7f || (c == ' ' && !allowSpace); });
	}

	static bool IsTrackerURL (std::string_view s)
	{
		i2p::http::URL url;
		return s.size () <= MAX_STRING_LENGTH && IsPrintable (s, false) && url.parse (s) && (url.schema == "http" || url.schema == "udp") &&
			url.user.empty () && url.pass.empty () && url.host.size () > 4 && url.host.front () != '.' && url.host.ends_with (".i2p");
	}

	static std::string GetHost (std::string_view url)
	{
		return i2p::http::URL (url).host;
	}

	TorrentsSettings::TorrentsSettings (const std::filesystem::path& i2pdDir, std::string_view tunnelName, const TorrentsTunnelConfig& config):
		m_I2PDDir (i2pdDir), m_FilePath (i2pdDir / SETTINGS_DIR / GetFileName (tunnelName)), m_Config (config)
	{
#ifdef TORRENTS_SETTINGS_SUPPORTED
		Load ();
#endif
	}

	std::string TorrentsSettings::GetFileName (std::string_view tunnelName)
	{
		std::string name (tunnelName.substr (0, 64));
		for (auto& c: name)
			if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
				c = '_';
		if (name != tunnelName || name.empty ())
		{
			// another tunnel might have the same name after replacement
			uint8_t digest[SHA256_DIGEST_LENGTH];
			SHA256 (reinterpret_cast<const uint8_t *>(tunnelName.data ()), tunnelName.size (), digest);
			name += '-';
			boost::algorithm::hex_lower (digest, digest + 8, std::back_inserter (name));
		}
		return name + ".json";
	}

	std::vector<TorrentsTracker> TorrentsSettings::GetDefaultTrackers () const
	{
		std::vector<TorrentsTracker> trackers;
		auto contains = [&trackers](std::string_view announce)
			{
				return std::any_of (trackers.begin (), trackers.end (), [announce](const auto& it) { return it.announce == announce; });
			};
		std::vector<std::string> urls;
		boost::split (urls, m_Config.trackers, boost::is_any_of (","), boost::token_compress_on);
		for (auto& it: urls)
		{
			boost::trim (it);
			if (!IsTrackerURL (it) || contains (it)) continue;
			TorrentsTracker tracker { GetHost (it), "", it, true };
			for (const auto& [name, website, announce]: KNOWN_TRACKERS)
				if (announce == it)
				{
					tracker.name = name;
					tracker.website = website;
				}
			trackers.push_back (std::move (tracker));
		}
		for (const auto& [name, website, announce]: KNOWN_TRACKERS)
			if (!contains (announce))
				trackers.push_back ({ std::string (name), std::string (website), std::string (announce), false });
		return trackers;
	}

	std::filesystem::path TorrentsSettings::GetStatePath () const
	{
		auto path = m_FilePath;
		return path.replace_extension (".state");
	}

	void TorrentsSettings::AddProblem (std::string_view problem)
	{
		std::lock_guard<std::recursive_mutex> l(m_Mutex);
		m_Problems.emplace_back (problem);
	}

	static bool GetDefaultFlag (std::string_view key)
	{
		auto it = std::find_if (FLAGS.begin (), FLAGS.end (), [key](const auto& flag) { return flag.first == key; });
		return it != FLAGS.end () && it->second;
	}

	static int GetDefaultNumber (std::string_view key)
	{
		auto it = std::find_if (NUMBERS.begin (), NUMBERS.end (), [key](const auto& number) { return number.key == key; });
		return it != NUMBERS.end () ? it->defaultValue : 0;
	}

#ifdef TORRENTS_SETTINGS_SUPPORTED

	const boost::json::value * TorrentsSettings::Find (std::string_view key) const
	{
		return m_Values.if_contains (key);
	}

	std::string TorrentsSettings::GetDataDir () const
	{
		std::lock_guard<std::recursive_mutex> l(m_Mutex);
		auto value = Find (KEY_DATA_DIR);
		return value ? std::string (value->as_string ()) : m_Config.dataDir;
	}

	bool TorrentsSettings::IsDataDirChanged () const
	{
		std::lock_guard<std::recursive_mutex> l(m_Mutex);
		return Find (KEY_DATA_DIR);
	}

	bool TorrentsSettings::IsDHTEnabled () const
	{
		std::lock_guard<std::recursive_mutex> l(m_Mutex);
		auto value = Find (KEY_DHT);
		return value ? value->as_bool () : m_Config.dht.value_or (true);
	}

	bool TorrentsSettings::UseOpenTrackers () const
	{
		std::lock_guard<std::recursive_mutex> l(m_Mutex);
		auto value = Find (KEY_USE_OPEN_TRACKERS);
		return value ? value->as_bool () : !m_Config.trackers.empty ();
	}

	bool TorrentsSettings::AreTrackersChanged () const
	{
		std::lock_guard<std::recursive_mutex> l(m_Mutex);
		return Find (KEY_TRACKERS) || Find (KEY_USE_OPEN_TRACKERS);
	}

	std::vector<TorrentsTracker> TorrentsSettings::GetTrackers () const
	{
		std::lock_guard<std::recursive_mutex> l(m_Mutex);
		auto value = Find (KEY_TRACKERS);
		if (!value) return GetDefaultTrackers ();
		std::vector<TorrentsTracker> trackers;
		for (const auto& it: value->as_array ())
			trackers.push_back ({ std::string (it.at ("name").as_string ()), std::string (it.at ("website").as_string ()),
				std::string (it.at ("announce").as_string ()), it.at ("type") == "open", it.at ("type") == "private" });
		return trackers;
	}

	int TorrentsSettings::GetTunnelOption (std::string_view name) const
	{
		auto number = std::find_if (NUMBERS.begin (), NUMBERS.end (), [name](const auto& it) { return it.i2cpName == name; });
		if (number == NUMBERS.end ()) return 0;
		std::lock_guard<std::recursive_mutex> l(m_Mutex);
		if (auto value = Find (number->key)) return value->as_int64 ();
		auto it = m_Config.tunnels.find (std::string (name));
		return it != m_Config.tunnels.end () ? it->second : number->defaultValue;
	}

	std::map<std::string, std::string> TorrentsSettings::GetI2CPOptions () const
	{
		std::map<std::string, std::string> options;
		std::lock_guard<std::recursive_mutex> l(m_Mutex);
		if (auto value = Find (KEY_I2CP_OPTIONS))
			for (const auto& it: value->as_object ())
				options.emplace (it.key (), it.value ().as_string ());
		return options;
	}

	bool TorrentsSettings::GetFlag (std::string_view key) const
	{
		std::lock_guard<std::recursive_mutex> l(m_Mutex);
		if (auto value = Find (key)) return value->as_bool ();
		return GetDefaultFlag (key);
	}

	int TorrentsSettings::GetNumber (std::string_view key) const
	{
		std::lock_guard<std::recursive_mutex> l(m_Mutex);
		if (auto value = Find (key)) return value->as_int64 ();
		return GetDefaultNumber (key);
	}

	void TorrentsSettings::SetActive ()
	{
		std::lock_guard<std::recursive_mutex> l(m_Mutex);
		m_ActiveValues = GetValues ();
	}

	static std::string CheckI2CPOption (std::string_view name, const boost::json::value& value) // returns error
	{
		auto option = std::find_if (I2CP_OPTIONS.begin (), I2CP_OPTIONS.end (), [name](const auto& it) { return it.name == name; });
		if (option == I2CP_OPTIONS.end ())
		{
			if (std::any_of (NUMBERS.begin (), NUMBERS.end (), [name](const auto& it) { return !it.i2cpName.empty () && it.i2cpName == name; }))
				return "Use the field above for this option.";
			if (name == i2p::client::I2CP_PARAM_LEASESET_PRIV_KEY || name == i2p::client::I2CP_PARAM_LEASESET_AUTH_TYPE ||
				name.starts_with ("i2cp.leaseSetClient.") || name.ends_with (".randomKey"))
				return "Keys and access options can only be set in tunnels.conf.";
			return "Unknown option.";
		}
		if (!value.is_string ()) return "Must be text.";
		std::string_view s = value.get_string ();
		switch (option->type)
		{
			case eI2CPOptionBool:
				if (s != "true" && s != "false") return "Must be true or false.";
			break;
			case eI2CPOptionNumber:
			{
				int number = 0;
				auto res = std::from_chars (s.data (), s.data () + s.size (), number);
				if (res.ec != std::errc () || res.ptr != s.data () + s.size () || number < option->min || number > option->max)
					return "Must be a number from " + std::to_string (option->min) + " to " + std::to_string (option->max) + ".";
			}
			break;
			default:
				if (s.empty () || s.size () > MAX_STRING_LENGTH || !IsPrintable (s, false)) return "Must be text without spaces.";
		}
		return "";
	}

	static bool IsWebsite (std::string_view s) // to be opened in a browser
	{
		i2p::http::URL url;
		return s.size () <= MAX_STRING_LENGTH && IsPrintable (s, false) && (s.starts_with ("http://") || s.starts_with ("https://")) &&
			url.parse (s) && !url.host.empty ();
	}

	boost::json::value TorrentsSettings::CheckDataDir (std::string_view key, const boost::json::value& value, bool isLoading, Errors& errors) const
	{
		auto fail = [&errors, key](std::string_view message) { errors.emplace (key, message); return nullptr; };
		if (!value.is_string ()) return fail ("Must be a folder.");
		std::string dir (value.get_string ());
		if (dir.size () > MAX_STRING_LENGTH || !IsPrintable (dir, true)) return fail ("Must be a folder.");
		std::filesystem::path path (dir);
		if (!path.is_absolute ()) return fail ("Must be an absolute path.");
		auto normalized = NormalizeDir (path);
		if (normalized.empty ()) return fail ("The folder can't be accessed.");
		if (normalized == NormalizeDir (m_Config.dataDir)) return nullptr;
		// a downloaded torrent must not replace web UI, settings or keys. Some of them might be symlinks to somewhere else
		auto i2pdDir = NormalizeDir (m_I2PDDir);
		auto web = NormalizeDir (m_I2PDDir / "torrents" / "web"), settings = NormalizeDir (m_I2PDDir / SETTINGS_DIR);
		if (IsSameOrSubPath (i2pdDir, normalized) || IsSameOrSubPath (i2pdDir / "torrents" / "web", normalized) ||
			IsSameOrSubPath (normalized, web) || IsSameOrSubPath (web, normalized) ||
			IsSameOrSubPath (normalized, settings) || IsSameOrSubPath (settings, normalized))
			return fail ("This folder contains files of i2pd. Choose another one.");
		if (isLoading) return value; // might be not mounted yet
		std::error_code ec;
		if (!std::filesystem::is_directory (path, ec))
			return fail (ec == std::errc::permission_denied ? std::string ("i2pd can't access this folder.") + APPARMOR_HINT : "The folder doesn't exist.");
		auto probe = path / ".i2pd-write-test";
		bool isWritable = false;
		{
			std::ofstream f (probe, std::ofstream::binary);
			isWritable = f && f.put ('0') && f.flush ();
		}
		std::filesystem::remove (probe, ec);
		if (!isWritable) return fail (std::string ("i2pd can't write to this folder.") + APPARMOR_HINT);
		return value;
	}

	boost::json::value TorrentsSettings::Check (std::string_view key, const boost::json::value& value, bool isLoading, Errors& errors) const
	{
		auto fail = [&errors](std::string_view field, std::string_view message) { errors.emplace (field, message); return nullptr; };
		if (key == KEY_DATA_DIR)
			return CheckDataDir (key, value, isLoading, errors);
		if (key == KEY_DHT || key == KEY_USE_OPEN_TRACKERS ||
			std::any_of (FLAGS.begin (), FLAGS.end (), [key](const auto& it) { return it.first == key; }))
		{
			if (!value.is_bool ()) return fail (key, "Must be on or off.");
			return value;
		}
		auto number = std::find_if (NUMBERS.begin (), NUMBERS.end (), [key](const auto& it) { return it.key == key; });
		if (number != NUMBERS.end ())
		{
			if (value.is_int64 () && !value.get_int64 () && number->isZeroAllowed) return value;
			if (!value.is_int64 () || value.get_int64 () < number->min || value.get_int64 () > number->max)
				return fail (key, std::string (number->isZeroAllowed ? "Must be 0 or a number from " : "Must be a number from ") + std::to_string (number->min) + " to " + std::to_string (number->max) + ".");
			return value;
		}
		if (key == KEY_THEME)
		{
			if (value != "system" && value != "light" && value != "dark") return fail (key, "Must be system, light or dark.");
			return value;
		}
		if (key == KEY_REFRESH)
		{
			static constexpr std::array intervals { 0, 2, 5, 10, 15, 30, 60, 120, 300, 600, 1800 };
			if (!value.is_int64 () || std::find (intervals.begin (), intervals.end (), value.get_int64 ()) == intervals.end ())
				return fail (key, "Choose one of the listed times.");
			return value;
		}
		if (key == KEY_I2CP_OPTIONS)
		{
			if (!value.is_object ()) return fail (key, "Must be a list of options.");
			for (const auto& it: value.get_object ())
			{
				auto error = CheckI2CPOption (it.key (), it.value ());
				if (!error.empty ()) fail (std::string (key) + "." + std::string (it.key ()), error);
			}
			return value;
		}
		if (key == KEY_TRACKERS)
		{
			if (!value.is_array ()) return fail (key, "Must be a list of trackers.");
			const auto& list = value.get_array ();
			if (list.size () > MAX_NUM_TRACKERS) return fail (key, "Too many trackers.");
			boost::json::array trackers;
			for (size_t i = 0; i < list.size (); i++)
			{
				boost::json::object tracker;
				for (std::string_view name: { "name", "website", "announce", "type" })
				{
					auto field = list[i].is_object () ? list[i].get_object ().if_contains (name) : nullptr;
					if (!field || !field->is_string ()) return fail (key, "Must be a list of trackers.");
					tracker[name] = field->get_string ();
				}
				auto prefix = std::string (key) + "." + std::to_string (i) + ".";
				const auto& name = tracker["name"].get_string ();
				if (name.empty () || name.size () > MAX_NAME_LENGTH || !IsPrintable (name, true))
					fail (prefix + "name", "Enter a name with up to 100 characters.");
				const auto& website = tracker["website"].get_string ();
				if (!website.empty () && !IsWebsite (website))
					fail (prefix + "website", "Must start with http:// or https://, or stay empty.");
				const auto& announce = tracker["announce"].get_string ();
				if (!IsTrackerURL (announce))
					fail (prefix + "announce", "Must be an http:// or udp:// address of an .i2p host.");
				else if (std::any_of (trackers.begin (), trackers.end (), [&announce](const auto& it) { return it.at ("announce").as_string () == announce; }))
					fail (prefix + "announce", "This tracker is already in the list.");
				if (tracker["type"] != "standard" && tracker["type"] != "open" && tracker["type"] != "private")
					fail (prefix + "type", "Must be standard, open or private.");
				trackers.push_back (std::move (tracker));
			}
			return trackers;
		}
		return fail (key, "Unknown setting.");
	}

	boost::json::object TorrentsSettings::GetValues () const
	{
		boost::json::object values;
		values[KEY_DATA_DIR] = GetDataDir ();
		values[KEY_DHT] = IsDHTEnabled ();
		values[KEY_USE_OPEN_TRACKERS] = UseOpenTrackers ();
		boost::json::array trackers;
		for (const auto& it: GetTrackers ())
			trackers.push_back (boost::json::object {{ "name", it.name }, { "website", it.website },
				{ "announce", it.announce }, { "type", it.open ? "open" : it.isPrivate ? "private" : "standard" }});
		values[KEY_TRACKERS] = std::move (trackers);
		for (const auto& it: NUMBERS)
			if (it.i2cpName.empty ())
				values[it.key] = Find (it.key) ? *Find (it.key) : boost::json::value (it.defaultValue);
			else
				values[it.key] = GetTunnelOption (it.i2cpName);
		auto get = [this, &values](std::string_view key, boost::json::value defaultValue)
			{
				auto value = Find (key);
				values[key] = value ? *value : std::move (defaultValue);
			};
		get (KEY_I2CP_OPTIONS, boost::json::object {});
		get (KEY_THEME, "system");
		get (KEY_REFRESH, 5);
		for (const auto& it: FLAGS)
			get (it.first, it.second);
		return values;
	}

	boost::json::object TorrentsSettings::Get () const
	{
		std::lock_guard<std::recursive_mutex> l(m_Mutex);
		auto values = GetValues ();
		boost::json::object origins;
		for (const auto& it: values)
		{
			std::string_view key = it.key ();
			bool isInConfig = key == KEY_DATA_DIR || (key == KEY_DHT && m_Config.dht) ||
				((key == KEY_TRACKERS || key == KEY_USE_OPEN_TRACKERS) && !m_Config.trackers.empty ());
			for (const auto& number: NUMBERS)
				if (number.key == key && m_Config.tunnels.contains (std::string (number.i2cpName)))
					isInConfig = true;
			origins[key] = Find (key) ? "file" : isInConfig ? "tunnels.conf" : "default";
		}
		boost::json::array restartRequired, problems;
		if (!m_ActiveValues.empty ())
			for (auto key: { KEY_DATA_DIR, KEY_I2CP_OPTIONS })
				if (values.at (key) != m_ActiveValues.at (key)) restartRequired.emplace_back (key);
		if (m_IsFileBroken)
			problems.emplace_back ("The settings file " + m_FilePath.string () + " can't be read. The values of tunnels.conf are used.");
		if (GetTunnelOption (i2p::client::I2CP_PARAM_INBOUND_TUNNEL_LENGTH) <= 0 || GetTunnelOption (i2p::client::I2CP_PARAM_OUTBOUND_TUNNEL_LENGTH) <= 0)
			problems.emplace_back ("Torrents are not anonymous: tunnels.conf sets a tunnel length of 0, so others can find your IP address. Use 3 for inbound.length and outbound.length.");
		for (const auto& it: m_Problems)
			problems.emplace_back (it);
		if (GetFlag (KEY_FILES_READABLE))
			for (auto dir = NormalizeDir (GetDataDir ()).parent_path (); dir.has_relative_path (); dir = dir.parent_path ())
			{
				std::error_code ec;
				auto status = std::filesystem::status (dir, ec);
				if (!ec && (status.permissions () & std::filesystem::perms::others_exec) == std::filesystem::perms::none)
				{
					problems.emplace_back ("Others can't read the torrent files because the folder " + dir.string () + " is closed for them.");
					break;
				}
			}
		return {{ "values", std::move (values) }, { "origins", std::move (origins) },
			{ "restart-required", std::move (restartRequired) }, { "problems", std::move (problems) }};
	}

	void TorrentsSettings::Load ()
	{
		std::lock_guard<std::recursive_mutex> l(m_Mutex);
		std::error_code ec;
		auto status = std::filesystem::status (m_FilePath, ec);
		if (status.type () == std::filesystem::file_type::not_found) return;
		try
		{
			std::ifstream f (m_FilePath, std::ifstream::binary);
			if (!f) throw std::runtime_error ("Can't open file");
			std::string content { std::istreambuf_iterator<char>(f), {} };
			auto root = boost::json::parse (content);
			for (const auto& it: root.as_object ().at ("values").as_object ())
			{
				Errors errors;
				auto value = Check (it.key (), it.value (), true, errors);
				if (errors.empty ())
				{
					if (!value.is_null ()) m_Values[it.key ()] = std::move (value);
				}
				else if (errors.contains (std::string (it.key ())) && errors.at (std::string (it.key ())) == "Unknown setting.")
					m_Values[it.key ()] = it.value (); // of a newer version, keep it
				else
					LogPrint (eLogWarning, "TorrentsSettings: Invalid ", std::string (it.key ()), " in ", m_FilePath.string (), " skipped");
			}
		}
		catch (const std::exception& ex)
		{
			LogPrint (eLogError, "TorrentsSettings: Can't read ", m_FilePath.string (), ": ", ex.what (), ". Using tunnels.conf");
			m_Values.clear ();
			m_IsFileBroken = true;
		}
	}

	bool TorrentsSettings::Save (const boost::json::object& values)
	{
		if (m_IsFileBroken)
		{
			std::error_code ec;
			auto badPath = m_FilePath; badPath += ".bad";
			std::filesystem::copy_file (m_FilePath, badPath, std::filesystem::copy_options::overwrite_existing, ec);
			if (ec) LogPrint (eLogWarning, "TorrentsSettings: Can't keep broken ", m_FilePath.string (), ": ", ec.message ());
		}
		if (!SaveFile (m_FilePath, boost::json::serialize (boost::json::object {{ "version", 1 }, { "values", values }}) + "\n"))
			return false;
		m_IsFileBroken = false;
		return true;
	}

	bool TorrentsSettings::Set (const boost::json::object& values, Errors& errors)
	{
		std::lock_guard<std::recursive_mutex> l(m_Mutex);
		auto newValues = m_Values;
		auto known = GetValues ();
		for (const auto& it: values)
		{
			if (!known.contains (it.key ()))
				errors.emplace (it.key (), "Unknown setting.");
			else
			{
				auto value = it.value ().is_null () ? boost::json::value () : Check (it.key (), it.value (), false, errors);
				if (value.is_null ())
					newValues.erase (it.key ());
				else
					newValues[it.key ()] = std::move (value);
			}
		}
		if (!errors.empty () || !Save (newValues)) return false;
		m_Values = std::move (newValues);
		return true;
	}

	bool TorrentsSettings::AddOpenTracker (std::string_view announce)
	{
		if (!IsTrackerURL (announce)) return false;
		std::lock_guard<std::recursive_mutex> l(m_Mutex);
		auto trackers = GetValues ().at (KEY_TRACKERS).as_array ();
		auto it = std::find_if (trackers.begin (), trackers.end (), [announce](const auto& tracker) { return std::string_view (tracker.at ("announce").as_string ()) == announce; });
		if (std::any_of (trackers.begin (), trackers.end (), [host = GetHost (announce)](const auto& tracker)
			{
				return tracker.at ("type") == "private" && boost::iequals (GetHost (tracker.at ("announce").as_string ()), host);
			}))
			return false; // other torrents must not be announced there
		if (it != trackers.end ())
			it->as_object ()["type"] = "open";
		else
			trackers.push_back (boost::json::object {{ "name", GetHost (announce).substr (0, MAX_NAME_LENGTH) }, { "website", "" },
				{ "announce", announce }, { "type", "open" }});
		boost::json::object values {{ KEY_TRACKERS, std::move (trackers) }};
		if (!Find (KEY_USE_OPEN_TRACKERS)) values[KEY_USE_OPEN_TRACKERS] = true; // takes effect at once, unless switched off on purpose
		Errors errors;
		return Set (values, errors);
	}

#else // values of tunnels.conf only

	std::string TorrentsSettings::GetDataDir () const { return m_Config.dataDir; }
	bool TorrentsSettings::IsDataDirChanged () const { return false; }
	bool TorrentsSettings::IsDHTEnabled () const { return m_Config.dht.value_or (true); }
	bool TorrentsSettings::UseOpenTrackers () const { return !m_Config.trackers.empty (); }
	bool TorrentsSettings::AreTrackersChanged () const { return false; }
	std::vector<TorrentsTracker> TorrentsSettings::GetTrackers () const { return GetDefaultTrackers (); }
	std::map<std::string, std::string> TorrentsSettings::GetI2CPOptions () const { return {}; }
	void TorrentsSettings::SetActive () {}
	bool TorrentsSettings::GetFlag (std::string_view key) const { return GetDefaultFlag (key); }
	int TorrentsSettings::GetNumber (std::string_view key) const { return GetDefaultNumber (key); }

	int TorrentsSettings::GetTunnelOption (std::string_view name) const
	{
		auto it = m_Config.tunnels.find (std::string (name));
		if (it != m_Config.tunnels.end ()) return it->second;
		for (const auto& number: NUMBERS)
			if (number.i2cpName == name) return number.defaultValue;
		return 0;
	}

#endif
}
}

#endif
