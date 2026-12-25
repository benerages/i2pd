/*
* Copyright (c) 2026, The PurpleI2P Project
*
* This file is part of Purple i2pd project and licensed under BSD3
*
* See full license text in LICENSE file at top of project tree
*/

#ifndef TORRENTS_STATE_H__
#define TORRENTS_STATE_H__

#ifndef NO_TORRENTS

#include <filesystem>
#include <mutex>
#include <set>
#include "Torrents.h"

namespace i2p
{
namespace torrents
{
	// Torrents stopped by hand stay stopped after restart. One info hash per line
	class TorrentsState
	{
		public:

			TorrentsState (const std::filesystem::path& filePath); // empty means not saved

			bool IsStopped (const Torrent::InfoHash& infoHash) const;
			bool SetStopped (const Torrent::InfoHash& infoHash, bool isStopped); // true if changed and must be saved
			void Save () const;

		private:

			const std::filesystem::path m_FilePath;
			std::set<Torrent::InfoHash> m_Stopped;
			mutable std::mutex m_Mutex;
	};
}
}

#endif

#endif
