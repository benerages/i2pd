/*
* Copyright (c) 2026, The PurpleI2P Project
*
* This file is part of Purple i2pd project and licensed under BSD3
*
* See full license text in LICENSE file at top of project tree
*/

#ifndef NO_TORRENTS

#include <algorithm>
#include "util.h"
#include "Torrents.h"
#include "TorrentsLimits.h"

namespace i2p
{
namespace torrents
{
	constexpr size_t MAX_DEBT = 32*REQUEST_BLOCK_SIZE; // more isn't sent after choke usually

	void BandwidthLimiter::SetRate (size_t bytesPerSecond, uint64_t ts)
	{
		if ((int64_t)bytesPerSecond == m_Rate) return;
		Update (ts);
		m_Rate = bytesPerSecond;
		m_Balance = m_Rate ? std::min<int64_t> (m_Balance, 0) : 0;
		m_Balance = std::max<int64_t> (m_Balance, -(int64_t)REQUEST_BLOCK_SIZE*1000); // no old debt after a change
		m_LastUpdateTime = ts;
	}

	void BandwidthLimiter::Update (uint64_t ts)
	{
		if (ts <= m_LastUpdateTime) return;
		auto elapsed = std::min<uint64_t> (ts - m_LastUpdateTime, 3600*1000);
		m_Balance = std::min<int64_t> (m_Balance + (int64_t)elapsed*m_Rate, GetMaxBalance ());
		m_LastUpdateTime = ts;
	}

	bool BandwidthLimiter::Take (size_t bytes, uint64_t ts)
	{
		if (!m_Rate) return true;
		Update (ts);
		if (m_Balance <= 0) return false;
		m_Balance -= (int64_t)bytes*1000;
		return true;
	}

	void BandwidthLimiter::GiveBack (size_t bytes)
	{
		if (m_Rate)
			m_Balance = std::min<int64_t> (m_Balance + (int64_t)bytes*1000, GetMaxBalance ());
	}

	void BandwidthLimiter::Charge (size_t bytes)
	{
		if (m_Rate) // a peer must not stop the others by sending a lot
			m_Balance = std::max<int64_t> (m_Balance - (int64_t)bytes*1000, -(int64_t)MAX_DEBT*1000);
	}

	uint64_t BandwidthLimiter::GetWaitTime (uint64_t ts)
	{
		if (!m_Rate) return 0;
		Update (ts);
		return m_Balance > 0 ? 0 : -m_Balance/m_Rate + 1;
	}

	static bool IsIn (const std::list<std::weak_ptr<PeerConnection> >& list, const std::shared_ptr<PeerConnection>& conn)
	{
		return std::any_of (list.begin (), list.end (), [&conn](const auto& it) { return it.lock () == conn; });
	}

	static bool RemoveFrom (std::list<std::weak_ptr<PeerConnection> >& list, const std::shared_ptr<PeerConnection>& conn)
	{
		return list.remove_if ([&conn](const auto& it) { auto s = it.lock (); return !s || s == conn; });
	}

	TorrentsLimits::TorrentsLimits (boost::asio::io_context& service):
		m_Service (service),
		m_Up { {}, {}, nullptr, boost::asio::steady_timer (service), &PeerConnection::ContinueUpload },
		m_Down { {}, {}, nullptr, boost::asio::steady_timer (service), &PeerConnection::ContinueDownload }
	{
	}

	void TorrentsLimits::Set (size_t upRate, size_t downRate, size_t numUploaders)
	{
		if (m_IsStopped) return;
		auto ts = i2p::util::GetMonotonicMilliseconds ();
		for (auto [direction, rate]: { std::pair { &m_Up, upRate }, { &m_Down, downRate } })
		{
			direction->limiter.SetRate (rate, ts);
			direction->timer.cancel ();
			direction->isTimerSet = false;
			Schedule (*direction); // don't wait for the old rate
		}
		if (numUploaders == m_NumUploaders) return;
		m_NumUploaders = numUploaders;
		if (m_NumUploaders)
		{
			auto uploaders = m_Uploaders;
			for (const auto& it: uploaders)
				if (auto conn = it.lock (); conn && !conn->IsRemoteInterested ())
				{
					RemoveFrom (m_Uploaders, conn);
					conn->ChokeForOthers ();
				}
			while (m_Uploaders.size () > m_NumUploaders)
			{
				auto conn = m_Uploaders.back ().lock ();
				m_Uploaders.pop_back ();
				if (!conn) continue;
				m_WaitingForSlot.push_front (conn);
				conn->ChokeForOthers ();
			}
		}
		GiveSlots ();
	}

	void TorrentsLimits::Stop ()
	{
		m_IsStopped = true;
		for (auto direction: { &m_Up, &m_Down })
		{
			direction->timer.cancel ();
			direction->waiting.clear ();
		}
		m_Uploaders.clear ();
		m_WaitingForSlot.clear ();
	}

	bool TorrentsLimits::Take (Direction& direction, const Connection& conn, size_t len)
	{
		if (m_IsStopped) return false;
		if (!direction.limiter.IsLimited ()) return true;
		if (direction.next == conn || direction.waiting.empty ())
		{
			direction.next = nullptr; // others are next
			if (direction.limiter.Take (len, i2p::util::GetMonotonicMilliseconds ())) return true;
		}
		if (!IsIn (direction.waiting, conn)) direction.waiting.push_back (conn);
		Schedule (direction);
		return false;
	}

	void TorrentsLimits::GiveBack (Direction& direction, size_t len)
	{
		if (!len || m_IsStopped) return;
		direction.limiter.GiveBack (len);
		direction.isTimerSet = false;
		Schedule (direction); // others might not have to wait that long anymore
	}

	void TorrentsLimits::Schedule (Direction& direction)
	{
		if (direction.isTimerSet || direction.waiting.empty ()) return;
		direction.isTimerSet = true;
		direction.timer.expires_after (std::chrono::milliseconds (direction.limiter.GetWaitTime (i2p::util::GetMonotonicMilliseconds ())));
		direction.timer.async_wait ([limits = weak_from_this (), &direction](const boost::system::error_code& ecode)
			{
				auto s = limits.lock ();
				if (s && ecode != boost::asio::error::operation_aborted) s->HandleTimer (direction);
			});
	}

	void TorrentsLimits::HandleTimer (Direction& direction)
	{
		if (m_IsStopped) return;
		direction.isTimerSet = true; // connections must not schedule meanwhile
		for (size_t num = direction.waiting.size (); num > 0 && !direction.waiting.empty (); num--) // everybody once
		{
			if (direction.limiter.GetWaitTime (i2p::util::GetMonotonicMilliseconds ())) break;
			auto conn = direction.waiting.front ().lock ();
			direction.waiting.pop_front ();
			if (!conn) continue;
			direction.next = conn;
			(conn.get ()->*direction.proceed) ();
			direction.next = nullptr;
		}
		direction.isTimerSet = false;
		Schedule (direction);
	}

	bool TorrentsLimits::HasUploadSlot (const Connection& conn) const
	{
		return IsIn (m_Uploaders, conn);
	}

	bool TorrentsLimits::RequestUploadSlot (const Connection& conn)
	{
		if (m_IsStopped) return false;
		if (HasUploadSlot (conn)) return true;
		if (m_NumUploaders)
		{
			m_Uploaders.remove_if ([](const auto& it) { return it.expired (); });
			if (m_Uploaders.size () >= m_NumUploaders)
			{
				if (!IsIn (m_WaitingForSlot, conn)) m_WaitingForSlot.push_back (conn);
				return false;
			}
		}
		m_Uploaders.push_back (conn);
		return true;
	}

	void TorrentsLimits::GiveSlots ()
	{
		while (!m_WaitingForSlot.empty () && (!m_NumUploaders || m_Uploaders.size () < m_NumUploaders))
		{
			auto conn = m_WaitingForSlot.front ().lock ();
			m_WaitingForSlot.pop_front ();
			if (conn && RequestUploadSlot (conn)) conn->Unchoke ();
		}
	}

	void TorrentsLimits::NotInterested (const Connection& conn)
	{
		if (m_IsStopped || !m_NumUploaders) return;
		RemoveFrom (m_WaitingForSlot, conn);
		if (!HasUploadSlot (conn)) return;
		RemoveFrom (m_Uploaders, conn);
		conn->ChokeForOthers ();
		GiveSlots ();
	}

	void TorrentsLimits::MakeRoom (const Connection& conn)
	{
		if (m_IsStopped || !HasUploadSlot (conn)) return;
		RemoveFrom (m_Uploaders, conn);
		conn->ChokeForOthers ();
		m_WaitingForSlot.push_back (conn);
		GiveSlots ();
	}

	void TorrentsLimits::Remove (const Connection& conn)
	{
		if (m_IsStopped) return;
		RemoveFrom (m_Up.waiting, conn);
		RemoveFrom (m_Down.waiting, conn);
		RemoveFrom (m_WaitingForSlot, conn);
		RemoveFrom (m_Uploaders, conn);
		GiveSlots ();
	}
}
}

#endif
