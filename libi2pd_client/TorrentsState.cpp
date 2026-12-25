/*
* Copyright (c) 2026, The PurpleI2P Project
*
* This file is part of Purple i2pd project and licensed under BSD3
*
* See full license text in LICENSE file at top of project tree
*/

#ifndef NO_TORRENTS

#include <fstream>
#include <sstream>
#include <string>
#include <boost/algorithm/hex.hpp>
#include "Log.h"
#include "TorrentsSettings.h"
#include "TorrentsState.h"

namespace i2p
{
namespace torrents
{
	TorrentsState::TorrentsState (const std::filesystem::path& filePath): m_FilePath (filePath)
	{
		if (m_FilePath.empty ()) return;
		std::ifstream f (m_FilePath);
		for (std::string line; std::getline (f, line);)
		{
			Torrent::InfoHash infoHash;
			if (line.size () != 2*infoHash.size ()) continue;
			try
			{
				boost::algorithm::unhex (line.begin (), line.end (), infoHash.begin ());
				m_Stopped.insert (infoHash);
			}
			catch (const std::exception& ex)
			{
				LogPrint (eLogWarning, "TorrentsState: Invalid line in ", m_FilePath.string (), " skipped");
			}
		}
	}

	bool TorrentsState::IsStopped (const Torrent::InfoHash& infoHash) const
	{
		std::lock_guard<std::mutex> l(m_Mutex);
		return m_Stopped.contains (infoHash);
	}

	bool TorrentsState::SetStopped (const Torrent::InfoHash& infoHash, bool isStopped)
	{
		std::lock_guard<std::mutex> l(m_Mutex);
		return isStopped ? m_Stopped.insert (infoHash).second : m_Stopped.erase (infoHash) > 0;
	}

	void TorrentsState::Save () const
	{
		if (m_FilePath.empty ()) return;
		std::ostringstream content;
		{
			std::lock_guard<std::mutex> l(m_Mutex);
			for (const auto& it: m_Stopped)
				content << it.ToHexString () << "\n";
		}
		SaveFile (m_FilePath, content.str ());
	}
}
}

#endif
