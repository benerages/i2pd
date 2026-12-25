/*
* Copyright (c) 2026, The PurpleI2P Project
*
* This file is part of Purple i2pd project and licensed under BSD3
*
* See full license text in LICENSE file at top of project tree
*/

#ifndef TORRENTS_LIMITS_H__
#define TORRENTS_LIMITS_H__

#ifndef NO_TORRENTS

#include <atomic>
#include <cstdint>
#include <list>
#include <memory>
#include <boost/asio.hpp>

namespace i2p
{
namespace torrents
{
	class PeerConnection;

	// Token bucket of one direction. Time is in monotonic milliseconds
	class BandwidthLimiter
	{
		public:

			void SetRate (size_t bytesPerSecond, uint64_t ts); // 0 is unlimited
			bool IsLimited () const { return m_Rate; }
			bool Take (size_t bytes, uint64_t ts); // false means wait. Might take more than there is once
			void GiveBack (size_t bytes); // not transferred
			void Charge (size_t bytes); // transferred without Take
			uint64_t GetWaitTime (uint64_t ts); // milliseconds until Take is successful

		private:

			void Update (uint64_t ts);
			int64_t GetMaxBalance () const { return m_Rate*1000/4; } // saved for later, besides the block Take allows anyway

		private:

			int64_t m_Rate = 0, m_Balance = 0; // bytes per second, 1/1000 of bytes
			uint64_t m_LastUpdateTime = 0;
	};

	// Limits for all torrents of a tunnel together. Everything must be called in the tunnel's thread
	class TorrentsLimits: public std::enable_shared_from_this<TorrentsLimits>
	{
		using Connection = std::shared_ptr<PeerConnection>;

		struct Direction
		{
			BandwidthLimiter limiter;
			std::list<std::weak_ptr<PeerConnection> > waiting;
			Connection next; // its turn
			boost::asio::steady_timer timer;
			void (PeerConnection::*proceed)();
			bool isTimerSet = false;
		};

		public:

			TorrentsLimits (boost::asio::io_context& service);

			void Set (size_t upRate, size_t downRate, size_t numUploaders); // bytes per second, 0 is unlimited
			void Stop ();

			// for one block. If false, connection's ContinueUpload or ContinueDownload is called later
			bool TakeUpload (const Connection& conn, size_t len) { return Take (m_Up, conn, len); }
			bool TakeDownload (const Connection& conn, size_t len) { return Take (m_Down, conn, len); }
			void GiveBackUpload (size_t len) { GiveBack (m_Up, len); }
			void GiveBackDownload (size_t len) { GiveBack (m_Down, len); }
			void ChargeDownload (size_t len) { m_Down.limiter.Charge (len); } // peer sent it anyway

			// peers we upload to. If false, connection's Unchoke is called later
			bool RequestUploadSlot (const Connection& conn);
			bool HasUploadSlot (const Connection& conn) const;
			bool IsUploadSlotNeeded () const { return m_NumUploaders && !m_WaitingForSlot.empty (); }
			void NotInterested (const Connection& conn); // chokes if slot is needed for others
			void MakeRoom (const Connection& conn); // chokes and waits again
			void Remove (const Connection& conn);

		private:

			bool Take (Direction& direction, const Connection& conn, size_t len);
			void GiveBack (Direction& direction, size_t len);
			void Schedule (Direction& direction);
			void HandleTimer (Direction& direction);
			void GiveSlots ();

		private:

			boost::asio::io_context& m_Service;
			std::atomic<bool> m_IsStopped { false };
			Direction m_Up, m_Down;
			size_t m_NumUploaders = 0; // max, 0 is unlimited
			std::list<std::weak_ptr<PeerConnection> > m_Uploaders, m_WaitingForSlot; // oldest first
	};
}
}

#endif

#endif
