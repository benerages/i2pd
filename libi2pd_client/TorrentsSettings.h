/*
* Copyright (c) 2026, The PurpleI2P Project
*
* This file is part of Purple i2pd project and licensed under BSD3
*
* See full license text in LICENSE file at top of project tree
*/

#ifndef TORRENTS_SETTINGS_H__
#define TORRENTS_SETTINGS_H__

#ifndef NO_TORRENTS

#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <boost/version.hpp>
#if (BOOST_VERSION >= 108100) // same as for RPC
#include <boost/json.hpp>
#define TORRENTS_SETTINGS_SUPPORTED
#endif

namespace i2p
{
namespace torrents
{
	constexpr std::string_view KEY_AUTO_START = "auto-start"; // torrents when i2pd starts
	constexpr std::string_view KEY_START_ADDED = "start-added"; // new torrents
	constexpr std::string_view KEY_STARTUP_DELAY = "startup-delay";
	constexpr std::string_view KEY_FILES_READABLE = "files-readable";
	constexpr std::string_view KEY_UPLOADER_LIMIT = "uploader-limit";
	constexpr std::string_view KEY_UP_LIMIT = "up-limit";
	constexpr std::string_view KEY_DOWN_LIMIT = "down-limit";

	// for folders which can't be accessed although their permissions are right
#if defined(__linux__)
	constexpr char APPARMOR_HINT[] = " If its permissions are right, AppArmor might block it: allow it in /etc/apparmor.d/local/usr.bin.i2pd.";
#else
	constexpr char APPARMOR_HINT[] = "";
#endif

	struct TorrentsTracker
	{
		std::string name, website, announce;
		bool open; // use for every torrent, not only for the ones with this tracker
		bool isPrivate = false; // no other source of peers for torrents with this tracker
	};

	struct TorrentsTunnelConfig // from tunnels.conf
	{
		std::string dataDir;
		std::optional<bool> dht;
		std::string trackers; // comma separated
		std::map<std::string, int> tunnels; // I2CP name -> value, explicitly set only
	};

	// is p the same as base or inside of it. Both must be normalized
	bool IsSameOrSubPath (const std::filesystem::path& p, const std::filesystem::path& base);
	std::filesystem::path NormalizeDir (const std::filesystem::path& dir);
	// replaces the file at once, only its owner can read it. Creates the directory
	bool SaveFile (const std::filesystem::path& filePath, std::string_view content);

	// Settings changed at runtime. Stored in <i2pd dir>/torrents-settings and go before tunnels.conf,
	// which is never written
	class TorrentsSettings
	{
		public:

			TorrentsSettings (const std::filesystem::path& i2pdDir, std::string_view tunnelName, const TorrentsTunnelConfig& config);

			static std::string GetFileName (std::string_view tunnelName);

			std::string GetDataDir () const;
			bool IsDataDirChanged () const; // not the one from tunnels.conf
			bool IsDHTEnabled () const;
			bool UseOpenTrackers () const;
			bool AreTrackersChanged () const; // the list or use of open trackers
			std::vector<TorrentsTracker> GetTrackers () const;
			int GetTunnelOption (std::string_view name) const; // I2CP name
			std::map<std::string, std::string> GetI2CPOptions () const;
			bool GetFlag (std::string_view key) const;
			int GetNumber (std::string_view key) const;
			std::filesystem::path GetStatePath () const; // for TorrentsState

			void SetActive (); // running tunnel uses current values, later changes might need restart
			void AddProblem (std::string_view problem); // to show in web UI

#ifdef TORRENTS_SETTINGS_SUPPORTED
			using Errors = std::map<std::string, std::string>; // field -> message

			// all or nothing, null resets. False without errors means it can't be saved
			bool Set (const boost::json::object& values, Errors& errors);
			bool AddOpenTracker (std::string_view announce); // false if invalid or can't be saved
			boost::json::object Get () const;
#endif

		private:

			std::vector<TorrentsTracker> GetDefaultTrackers () const;

#ifdef TORRENTS_SETTINGS_SUPPORTED
			void Load ();
			bool Save (const boost::json::object& values);
			const boost::json::value * Find (std::string_view key) const; // nullptr if not changed
			// returns normalized value to store, null if it's the same as reset
			boost::json::value Check (std::string_view key, const boost::json::value& value, bool isLoading, Errors& errors) const;
			boost::json::value CheckDataDir (std::string_view key, const boost::json::value& value, bool isLoading, Errors& errors) const;
			boost::json::object GetValues () const;
#endif

		private:

			const std::filesystem::path m_I2PDDir, m_FilePath;
			const TorrentsTunnelConfig m_Config;
			mutable std::recursive_mutex m_Mutex; // for everything below
			std::vector<std::string> m_Problems;
#ifdef TORRENTS_SETTINGS_SUPPORTED
			boost::json::object m_Values; // changed only
			bool m_IsFileBroken = false;
			boost::json::object m_ActiveValues;
#endif
	};
}
}

#endif

#endif
