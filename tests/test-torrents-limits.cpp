// Bandwidth limits and number of peers we upload to, for all torrents of a tunnel together
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include "ClientContext.h"
#include "Destination.h"
#include "I2PEndian.h"
#include "Streaming.h"
#include "TorrentsLimits.h"
#include "TorrentsTunnel.h"

using namespace i2p::torrents;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

static fs::path g_Dir;

#define CHECK(cond) \
	if (!(cond)) \
	{ \
		fprintf (stderr, "line %d: %s\n", __LINE__, #cond); \
		std::error_code ec; fs::remove_all (g_Dir, ec); \
		std::_Exit (1); \
	}

static const size_t BLOCK = REQUEST_BLOCK_SIZE;

static size_t Transferred (BandwidthLimiter& limiter, uint64_t from, uint64_t to)
{
	size_t bytes = 0;
	for (auto ts = from; ts < to; ts += 7)
		while (limiter.Take (BLOCK, ts)) bytes += BLOCK;
	return bytes;
}

static void Limiter ()
{
	BandwidthLimiter limiter;
	CHECK (!limiter.IsLimited () && !limiter.GetWaitTime (0));
	for (int i = 0; i < 1000; i++) CHECK (limiter.Take (BLOCK, 0)); // unlimited
	uint64_t ts = 1000;
	for (size_t rate: { 5000, 10000, 20000, 100000, 5000000 })
	{
		limiter = {};
		limiter.SetRate (rate, ts);
		CHECK (limiter.IsLimited ());
		auto bytes = Transferred (limiter, ts, ts + 60000);
		CHECK (bytes >= 60*rate*9/10 && bytes <= 60*rate*11/10);
		// only a little is saved up, besides the block that is always possible
		ts += 1000000;
		bytes = Transferred (limiter, ts, ts + 30000);
		CHECK (bytes <= 30*rate + rate/4 + BLOCK);
		ts += 30000;
	}
	// wait time is right
	limiter = {};
	limiter.SetRate (5000, ts);
	while (limiter.Take (BLOCK, ts + 1)) {}
	auto wait = limiter.GetWaitTime (ts + 1);
	CHECK (wait > 3000 && wait < 3500);
	CHECK (!limiter.Take (BLOCK, ts + wait - 10) && limiter.Take (BLOCK, ts + 1 + wait));
	// a new rate counts at once
	limiter.SetRate (1000000, ts + wait + 2);
	CHECK (limiter.GetWaitTime (ts + wait + 2) < 40);
	limiter.SetRate (0, ts + wait + 3);
	CHECK (limiter.Take (BLOCK, ts + wait + 3) && !limiter.GetWaitTime (ts + wait + 3));
	// no old debt after a limit was switched off
	limiter = {};
	limiter.SetRate (5000, ts);
	CHECK (limiter.Take (BLOCK, ts + 1));
	limiter.SetRate (0, ts + 2);
	limiter.SetRate (5000, ts + 3600000);
	CHECK (limiter.GetWaitTime (ts + 3600000) <= 1);
	// not transferred
	limiter = {};
	limiter.SetRate (10000, ts);
	CHECK (limiter.Take (BLOCK, ts + 1) && !limiter.Take (BLOCK, ts + 2));
	limiter.GiveBack (BLOCK);
	CHECK (limiter.Take (BLOCK, ts + 2));
}

struct Swarm
{
	boost::asio::io_context service;
	std::shared_ptr<i2p::client::ClientDestination> dest;
	std::shared_ptr<TorrentsTunnel> tunnel;
	struct Peer
	{
		std::shared_ptr<PeerConnection> conn;
		std::shared_ptr<i2p::stream::Stream> stream;
		size_t blocks = 0, requests = 0, rejects = 0;
		bool choked = true;
		std::string extended;
	};
	std::vector<Peer> peers;

	Swarm (): dest (std::make_shared<i2p::client::ClientDestination> (service, i2p::data::PrivateKeys::CreateRandomKeys (), false)),
		tunnel (std::make_shared<TorrentsTunnel> ("limits", dest, g_Dir.string (), "", false))
	{
		dest->CreateStreamingDestination (0);
		tunnel->m_DiskIOService.Start ();
	}
	~Swarm ()
	{
		for (auto& it: peers) it.conn->Terminate ();
		if (!tunnel->m_IsStopped) Run (0ms); // otherwise the disk thread is gone already
		peers.clear ();
		tunnel->m_DiskIOService.Stop ();
		service.stop (); // nobody runs it anymore, dest would wait for it
		dest->Stop ();
	}

	std::shared_ptr<Torrent> Add (const std::string& name, size_t numBlocks, bool complete, const std::string& more = "")
	{
		std::string content (4*BLOCK, name[0]), hash (SHA_DIGEST_LENGTH, 0), hashes;
		SHA1 ((const uint8_t *)content.data (), content.size (), (uint8_t *)hash.data ());
		for (size_t i = 0; i < numBlocks/4; i++) hashes += hash;
		if (complete)
		{
			std::ofstream f (g_Dir / name, std::ios::binary);
			for (size_t i = 0; i < numBlocks/4; i++) f << content;
		}
		auto torrent = tunnel->AddTorrent ("d4:infod6:lengthi" + std::to_string (numBlocks*BLOCK) + "e4:name" + std::to_string (name.size ()) + ":" + name +
			"12:piece lengthi" + std::to_string (4*BLOCK) + "e6:pieces" + std::to_string (hashes.size ()) + ":" + hashes + more + "ee").torrent;
		service.restart ();
		service.poll (); // posts to the disk thread
		Sync ();
		CHECK (torrent && torrent->IsComplete () == complete);
		return torrent;
	}
	void Sync () { boost::asio::post (tunnel->GetDiskIOService (), boost::asio::use_future ([]() {})).get (); }

	size_t Connect (std::shared_ptr<Torrent> torrent)
	{
		Peer peer;
		peer.stream = std::make_shared<i2p::stream::Stream> (service, *dest->GetStreamingDestination ()); // sends nothing, see Run
		peer.stream->m_Status = i2p::stream::eStreamStatusOpen;
		peer.conn = std::make_shared<PeerConnection> (tunnel, peer.stream, torrent);
		tunnel->AddHandler (peer.conn);
		peer.conn->m_IsEstablished = peer.conn->m_IsFast = true;
		peer.conn->m_LastReceiveTime = i2p::util::GetMonotonicSeconds ();
		peers.push_back (peer);
		return peers.size () - 1;
	}

	void Message (size_t peer, uint8_t type, std::vector<uint32_t> values = {})
	{
		auto& conn = *peers[peer].conn;
		conn.m_ReceiveBufferOffset = 5 + 4*values.size ();
		conn.m_NextMsgLength = 0;
		htobe32buf (conn.m_ReceiveBuffer, 1 + 4*values.size ());
		conn.m_ReceiveBuffer[4] = type;
		for (size_t i = 0; i < values.size (); i++) htobe32buf (conn.m_ReceiveBuffer + 5 + 4*i, values[i]);
		conn.HandleReceived ();
	}
	void Request (size_t peer, uint32_t block) { Message (peer, eMessageTypeRequest, { uint32_t (block/4), uint32_t (block%4*BLOCK), uint32_t (BLOCK) }); }

	void Receive (Peer& peer) // everything we have sent to this peer
	{
		std::string data;
		auto buffers = std::move (peer.stream->m_SendBuffer.m_Buffers);
		peer.stream->m_SendBuffer.m_Buffers.clear ();
		peer.stream->m_SendBuffer.m_Size = 0;
		for (const auto& it: buffers) data.append ((const char *)it->buf, it->len);
		buffers.clear (); // confirmed
		for (size_t i = 0; i + 4 <= data.size ();)
		{
			auto msg = (const uint8_t *)data.data () + i;
			size_t len = bufbe32toh (msg);
			i += len + 4;
			if (len) switch (msg[4])
			{
				case eMessageTypeChoke: peer.choked = true; break;
				case eMessageTypeUnchoke: peer.choked = false; break;
				case eMessageTypeRejectRequest: peer.rejects++; break;
				case eMessageTypeExtended: peer.extended.append ((const char *)msg + 5, len - 1).append ("\n"); break;
				case eMessageTypePiece: peer.blocks++; if (onPiece) onPiece (peer); break;
				case eMessageTypeRequest:
					peer.requests++;
					if (onRequest) onRequest (peer, bufbe32toh (msg + 5), bufbe32toh (msg + 9), bufbe32toh (msg + 13));
				break;
			}
		}
	}
	void Run (std::chrono::milliseconds time)
	{
		auto end = std::chrono::steady_clock::now () + time;
		do
		{
			service.restart ();
			service.poll ();
			Sync ();
			service.restart (); // had nothing to do
			service.poll ();
			for (auto& it: peers) Receive (it);
			if (time.count ()) std::this_thread::sleep_for (1ms);
		}
		while (std::chrono::steady_clock::now () < end);
	}
	std::function<void (Peer&)> onPiece;
	std::function<void (Peer&, uint32_t, uint32_t, uint32_t)> onRequest;
};

static void UploadLimit ()
{
	Swarm s;
	auto a = s.Add ("a", 400, true), b = s.Add ("b", 400, true);
	size_t p[] { s.Connect (a), s.Connect (a), s.Connect (b) };
	for (auto it: p) s.Message (it, eMessageTypeInterested);
	s.Run (0ms);
	for (auto it: p) CHECK (!s.peers[it].choked);
	s.tunnel->GetLimits ()->Set (1000000, 0, 0);
	std::map<const void *, uint32_t> next;
	s.onPiece = [&](Swarm::Peer& peer)
		{
			for (auto it: p)
				if (&s.peers[it] == &peer) s.Request (it, next[&peer]++ % 400);
		};
	auto start = std::chrono::steady_clock::now ();
	for (auto it: p)
		for (int i = 0; i < 10; i++) s.Request (it, next[&s.peers[it]]++);
	s.Run (3000ms);
	double seconds = std::chrono::duration<double> (std::chrono::steady_clock::now () - start).count ();
	size_t blocks = 0;
	for (auto it: p) blocks += s.peers[it].blocks;
	auto rate = blocks*BLOCK/seconds;
	fprintf (stderr, "upload %.0f of 1000000 B/s: %zu %zu %zu blocks\n", rate, s.peers[p[0]].blocks, s.peers[p[1]].blocks, s.peers[p[2]].blocks);
	CHECK (rate > 850000 && rate < 1100000);
	for (auto it: p) CHECK (s.peers[it].blocks >= blocks/3 - 2 && s.peers[it].blocks <= blocks/3 + 2 && !s.peers[it].rejects);

	// everything that waits goes on after the limit was switched off
	s.onPiece = nullptr;
	s.tunnel->GetLimits ()->Set (5000, 0, 0);
	s.Run (50ms);
	CHECK (!s.peers[p[0]].conn->m_IncomingRequestsQueue.empty ());
	// a peer leaves while it waits
	s.peers[p[1]].conn->Terminate ();
	// data of waiting blocks might be released meanwhile
	for (size_t i = 0; i < a->GetNumPieces (); i++) a->GetPiece (i).Reset ();
	s.tunnel->GetLimits ()->Set (0, 0, 0);
	s.Run (50ms);
	for (auto it: { p[0], p[2] })
	{
		CHECK (s.peers[it].conn->m_IncomingRequestsQueue.empty () && !s.peers[it].rejects);
		CHECK (s.peers[it].blocks == next[&s.peers[it]]);
	}
}

static void DownloadLimit ()
{
	Swarm s;
	auto torrent = s.Add ("c", 4000, false);
	size_t p[] { s.Connect (torrent), s.Connect (torrent) };
	s.tunnel->GetLimits ()->Set (0, 1000000, 0);
	size_t received = 0;
	std::string content (BLOCK, 'c');
	s.onRequest = [&](Swarm::Peer& peer, uint32_t index, uint32_t offset, uint32_t len)
		{
			std::vector<uint8_t> msg (8 + len, 'c');
			htobe32buf (msg.data (), index); htobe32buf (msg.data () + 4, offset);
			peer.conn->HandlePieceMsg (msg.data (), msg.size ());
			received += len;
		};
	for (auto it: p) s.Message (it, eMessageTypeHaveAll);
	for (auto it: p) s.Message (it, eMessageTypeUnchoke);
	auto start = std::chrono::steady_clock::now ();
	s.Run (3000ms);
	auto rate = received/std::chrono::duration<double> (std::chrono::steady_clock::now () - start).count ();
	fprintf (stderr, "download %.0f of 1000000 B/s: %zu %zu blocks\n", rate, s.peers[p[0]].requests, s.peers[p[1]].requests);
	CHECK (rate > 850000 && rate < 1100000);
	CHECK (s.peers[p[0]].requests > 40 && s.peers[p[1]].requests > 40);

	// rejected blocks don't count
	auto onRequest = s.onRequest;
	s.tunnel->GetLimits ()->Set (0, 10000, 0);
	size_t numRejected = 0;
	s.onRequest = [&](Swarm::Peer& peer, uint32_t index, uint32_t offset, uint32_t len)
		{
			std::vector<uint8_t> msg (12);
			htobe32buf (msg.data (), index); htobe32buf (msg.data () + 4, offset);
			if (++numRejected < 100) peer.conn->HandleRejectRequestMsg (msg.data (), msg.size ());
		};
	s.Run (2000ms);
	CHECK (numRejected >= 100);
	// one leaves while it waits, the other one goes on without a limit
	s.peers[p[0]].conn->Terminate ();
	s.onRequest = onRequest;
	s.Message (p[1], eMessageTypeChoke);
	s.Message (p[1], eMessageTypeUnchoke);
	s.tunnel->GetLimits ()->Set (0, 0, 0);
	s.Run (2000ms);
	s.Sync ();
	for (size_t i = 0; i < torrent->GetNumPieces (); i++) CHECK (torrent->GetPiece (i).IsComplete ());
}

// what we asked for is welcome even if it's late, everything else must not take memory
static void LateBlocks ()
{
	Swarm s;
	auto torrent = s.Add ("l", 400, false);
	auto p = s.Connect (torrent);
	std::vector<std::pair<uint32_t, uint32_t> > requested;
	s.onRequest = [&](Swarm::Peer&, uint32_t index, uint32_t offset, uint32_t) { requested.emplace_back (index, offset); };
	s.Message (p, eMessageTypeHaveAll);
	s.Message (p, eMessageTypeUnchoke);
	s.Run (0ms);
	CHECK (requested.size () > 1);
	auto send = [&](uint32_t index, uint32_t offset)
		{
			std::vector<uint8_t> msg (8 + BLOCK, 'l');
			htobe32buf (msg.data (), index); htobe32buf (msg.data () + 4, offset);
			s.peers[p].conn->HandlePieceMsg (msg.data (), msg.size ());
		};
	for (size_t i = 0; i < torrent->GetNumPieces (); i++) torrent->GetPiece (i).Reset (); // inactive for too long
	auto [index, offset] = requested.front ();
	CHECK (!torrent->GetPiece (index).IsRequested () && !torrent->GetPiece (index).HasData ());
	send (index, offset);
	CHECK (torrent->GetPiece (index).IsAvailable (offset/BLOCK));
	// never asked for
	uint32_t other = 0;
	while (std::any_of (requested.begin (), requested.end (), [&](const auto& it) { return it.first == other; }) || torrent->GetPiece (other).IsRequested ()) other++;
	send (other, 0);
	CHECK (!torrent->GetPiece (other).IsAvailable (0) && !torrent->GetPiece (other).HasData ());
}

// pieces which are started already come first in big torrents too
static void ManyPieces ()
{
	Swarm s;
	auto torrent = s.Add ("p", 4*(MAX_NUM_PIECES_TO_SELECT_FROM + 2000), false);
	auto p = s.Connect (torrent);
	s.peers[p].conn->m_RemoteBitfield.resize (torrent->GetNumPieces (), true);
	std::string block (BLOCK, 'p');
	auto last = torrent->GetNumPieces () - 1;
	CHECK (torrent->GetPiece (last).GetNextBlockToRequest ().second == BLOCK);
	CHECK (torrent->GetPiece (last).BlockReceived ((const uint8_t *)block.data (), BLOCK, 0, true));
	auto [index, offset, len] = torrent->GetNextBlockToRequest (s.peers[p].conn, true);
	CHECK (index == last && offset == BLOCK && len == BLOCK);
}

static void UploadSlots ()
{
	Swarm s;
	auto torrent = s.Add ("d", 40, true), other = s.Add ("e", 40, true);
	s.tunnel->GetLimits ()->Set (0, 0, 2);
	for (int i = 0; i < 4; i++) s.Connect (i & 1 ? torrent : other);
	auto choked = [&s]()
		{
			s.Run (0ms);
			std::string all;
			for (const auto& it: s.peers) all += it.choked ? 'c' : '.';
			return all;
		};
	for (int i = 0; i < 4; i++) s.Message (i, eMessageTypeInterested);
	CHECK (choked () == "..cc");
	s.Request (2, 0); // choked
	s.Request (0, 0);
	s.Run (10ms);
	CHECK (s.peers[2].rejects == 1 && !s.peers[2].blocks && s.peers[0].blocks == 1);
	// next one is unchoked if a peer isn't interested anymore or leaves
	s.Message (0, eMessageTypeNotInterested);
	CHECK (choked () == "c..c");
	s.Message (0, eMessageTypeInterested); // waits again, behind the others
	s.peers[1].conn->Terminate ();
	s.Run (0ms); s.peers[1].choked = true;
	CHECK (choked () == "cc..");
	// more and less peers, waiting requests are rejected
	s.tunnel->GetLimits ()->Set (0, 0, 3);
	CHECK (choked () == ".c..");
	s.tunnel->GetLimits ()->Set (5000, 0, 3);
	for (int i = 0; i < 4; i++) s.Request (0, i);
	s.Run (0ms);
	auto blocks = s.peers[0].blocks;
	s.tunnel->GetLimits ()->Set (5000, 0, 2);
	CHECK (choked () == "cc..");
	CHECK (s.peers[0].rejects + s.peers[0].blocks - blocks >= 3 && s.peers[0].conn->m_IncomingRequestsQueue.empty ());
	s.tunnel->GetLimits ()->Set (0, 0, 2);
	s.Run (20ms);
	CHECK (choked () == "cc.."); // answers of the stream don't unchoke
	// a peer that requests nothing makes room
	auto ts = i2p::util::GetMonotonicSeconds ();
	s.peers[3].conn->m_LastRequestTime = ts;
	s.peers[2].conn->m_LastRequestTime = ts - UPLOAD_SLOT_IDLE_TIMEOUT - 1;
	for (int i: { 2, 3 }) s.peers[i].conn->CheckKeepAlive (ts);
	CHECK (choked () == ".cc.");
	// no limit
	s.tunnel->GetLimits ()->Set (0, 0, 0);
	CHECK (choked () == ".c..");
	s.Message (2, eMessageTypeNotInterested);
	CHECK (choked () == ".c.."); // as always
	// limit is switched on: interested ones first
	s.tunnel->GetLimits ()->Set (0, 0, 2);
	CHECK (choked () == ".cc.");
}

// what is paid but not transferred comes back once, what is transferred is paid
static void Accounting ()
{
	Swarm s;
	auto limits = s.tunnel->GetLimits ();
	auto up = s.Add ("k", 80, true), down = s.Add ("l", 80, false);
	const int64_t block = BLOCK*1000;
	// a peer leaves while its block is loaded from disk
	auto a = s.Connect (up), b = s.Connect (up);
	for (auto it: { a, b }) s.Message (it, eMessageTypeInterested);
	limits->Set (5000, 0, 0);
	s.Run (10ms);
	for (size_t i = 0; i < up->GetNumPieces (); i++) up->GetPiece (i).Reset ();
	s.Request (a, 0);
	CHECK (limits->m_Up.limiter.m_Balance < -block/2);
	s.peers[a].conn->Terminate ();
	s.Run (0ms);
	CHECK (limits->m_Up.limiter.m_Balance > -block/2);
	// time of the last request is not enough to see who is idle
	s.peers[b].conn->m_LastRequestTime = 0;
	s.Request (b, 1);
	s.peers[b].conn->m_LastRequestTime = 0;
	s.Run (20ms);
	CHECK (s.peers[b].blocks == 1 && s.peers[b].conn->m_LastRequestTime > 0);
	// too many requests: choked. All of them are canceled
	uint32_t num = 0;
	while (!s.peers[b].conn->m_IsRemoteChoked && num < 79) s.Request (b, ++num);
	CHECK (s.peers[b].conn->m_IsRemoteChoked);
	s.Run (0ms);
	CHECK (s.peers[b].choked);
	auto rejects = s.peers[b].rejects;
	s.peers[b].conn->m_IsFast = false; // doesn't know reject
	for (uint32_t i = 1; i <= num; i++) s.Message (b, eMessageTypeCancel, { i/4, uint32_t (i%4*BLOCK), uint32_t (BLOCK) });
	s.Run (0ms);
	CHECK (s.peers[b].conn->m_IncomingRequestsQueue.empty ());
	CHECK (!s.peers[b].choked);
	CHECK (s.peers[b].rejects == rejects);
	// download: choke gives everything back, late answers are paid or ignored
	std::vector<std::pair<uint32_t, uint32_t> > requested;
	s.onRequest = [&](Swarm::Peer&, uint32_t index, uint32_t offset, uint32_t) { requested.emplace_back (index, offset); };
	auto c = s.Connect (down);
	auto& conn = *s.peers[c].conn;
	limits->Set (0, 100000, 0);
	s.Message (c, eMessageTypeHaveAll);
	s.Message (c, eMessageTypeUnchoke);
	s.Run (400ms);
	CHECK (requested.size () >= 2);
	auto balance = [&]() { return limits->m_Down.limiter.m_Balance; };
	s.Message (c, eMessageTypeChoke);
	CHECK (!conn.m_NumRequests);
	auto before = balance ();
	std::vector<uint8_t> msg (8 + BLOCK, 'l');
	auto fill = [&](size_t i) { htobe32buf (msg.data (), requested[i].first); htobe32buf (msg.data () + 4, requested[i].second); };
	fill (0);
	conn.HandlePieceMsg (msg.data (), msg.size ());
	CHECK (before - balance () > block/2);
	before = balance ();
	fill (1);
	std::vector<uint8_t> reject (msg.begin (), msg.begin () + 8);
	reject.resize (12);
	conn.m_NumRequests = 3; // new ones
	conn.HandleRejectRequestMsg (reject.data (), reject.size ());
	CHECK (balance () - before < block/2 && conn.m_NumRequests == 3);
	conn.m_NumRequests = 0;
	// we have everything, but still upload to this peer
	auto d = s.Connect (down);
	auto& leecher = *s.peers[d].conn;
	for (uint32_t i = 0; i < 3; i++) s.Message (d, eMessageTypeHave, { i });
	s.Message (d, eMessageTypeUnchoke);
	s.Run (400ms);
	CHECK (leecher.m_Stream && !leecher.m_PaidBlocks.empty ());
	leecher.TorrentComplete ();
	CHECK (leecher.m_Stream && leecher.m_PaidBlocks.empty () && !leecher.m_NumRequests);
	// nothing goes on after stop
	limits->Set (0, 0, 0);
	limits->Stop ();
	CHECK (!limits->TakeUpload (s.peers[b].conn, BLOCK));
}

// DHT and open trackers are still busy when a torrent turns out to be private
static void PrivateLater ()
{
	Swarm s;
	auto torrent = s.Add ("m", 4, false);
	auto dht = std::make_shared<TorrentsDHT> (*s.tunnel, 7000, std::string_view ("\0", 1));
	s.tunnel->m_DHT = dht;
	NodeID id; RAND_bytes (id.data (), id.size ());
	dht->m_RoutingTable = std::make_unique<RoutingTable> (id);
	auto info = std::make_shared<RequestInfo> (torrent, 22);
	i2p::data::IdentHash ident; ident.Randomize ();
	for (int i = 0; i < 4; i++)
	{
		RAND_bytes (id.data (), id.size ());
		CHECK (info->AddNode (std::make_shared<Node> (id, ident, 7000)));
	}
	dht->SendNextGetPeersQuery (info);
	CHECK (dht->m_Queries.size () == 1);
	dht->SendAnnouncePeerQuery (info, 1, ident, 7001);
	CHECK (dht->m_Queries.size () == 2);
	auto local = std::make_shared<DHTTorrent> ();
	local->AddPeer (ident);
	local->AddPeer (s.dest->GetIdentHash ());
	dht->m_Torrents.emplace (torrent->GetInfoHash (), local);
	torrent->SetStopped (true);
	dht->SendNextGetPeersQuery (info);
	CHECK (dht->m_Queries.size () == 2); // paused meanwhile
	torrent->SetStopped (false);

	size_t own = s.Connect (torrent), open = s.Connect (torrent);
	s.peers[open].conn->m_Origin = ePeerConnectionOriginOpenTracker;
	torrent->m_IsPrivate = true;
	s.tunnel->PrivateChanged (torrent);
	s.Run (0ms);
	CHECK (s.peers[own].conn->m_Stream);
	CHECK (!s.peers[open].conn->m_Stream);
	dht->SendNextGetPeersQuery (info);
	CHECK (dht->m_Queries.size () == 2);
	dht->SendAnnouncePeerQuery (info, 1, ident, 7001);
	CHECK (dht->m_Queries.size () == 2);
	CHECK (!local->GetPeers ().contains (s.dest->GetIdentHash ()));
	CHECK (local->GetPeers ().contains (ident)); // others have to know
	dht->m_Torrents.begin ()->second->RemovePeer (ident);
	local->AddPeer (s.dest->GetIdentHash ());
	dht->RemoveTorrent (torrent->GetInfoHash ());
	CHECK (dht->m_Torrents.empty ()); // nobody left
	// open tracker answers late
	int tracker = s.tunnel->AddTracker ("http://" + std::string (52, 'a') + ".b32.i2p/a", true);
	torrent->SetNextTrackerRequestTime (tracker, 1);
	std::get<0>(torrent->m_TrackerStats[tracker]).emplace (ident);
	CHECK (!s.tunnel->ConnectToPeers (torrent, tracker));
	// stream to a tracker is there late
	auto isSent = [&](TrackerAnnounceEvent event)
		{
			auto stream = std::make_shared<i2p::stream::Stream> (s.service, *s.dest->GetStreamingDestination ());
			auto req = std::make_shared<boost::beast::http::request<boost::beast::http::string_body> > (boost::beast::http::verb::get, "/a", 11);
			stream->m_IsSendTime = false; // stays in the buffer
			s.tunnel->SendTrackerRequest (s.tunnel, stream, torrent, req, tracker, event);
			s.Run (0ms);
			bool sent = !stream->m_SendBuffer.IsEmpty ();
			stream->m_SendBuffer.CleanUp ();
			stream->Terminate (false);
			s.Run (0ms);
			return sent;
		};
	CHECK (!isSent (eTrackerAnnounceEventNone)); // private
	torrent->m_IsPrivate = false;
	CHECK (isSent (eTrackerAnnounceEventNone));
	torrent->SetStopped (true);
	CHECK (!isSent (eTrackerAnnounceEventStarted)); // paused
	CHECK (isSent (eTrackerAnnounceEventStopped));
	dht->m_RoutingTable = nullptr;
	s.tunnel->m_DHT = nullptr;
}

// private torrents get peers from their own tracker only
static void PrivateTorrent ()
{
	Swarm s;
	CHECK (!s.Add ("f", 4, false, "7:privatei0e")->IsPrivate ());
	CHECK (!s.Add ("g", 4, false, "7:private1:1")->IsPrivate ());
	auto open = s.Add ("h", 4, false), closed = s.Add ("i", 4, false, "7:privatei1e");
	CHECK (!open->IsPrivate () && closed->IsPrivate ());
	i2p::data::IdentHash peer; peer.Randomize ();
	s.tunnel->m_DHT = std::make_shared<TorrentsDHT> (*s.tunnel, 7000, std::string_view ("\0", 1));
	std::string offer = "d1:md7:i2p_dhti3e7:i2p_pexi2e11:ut_metadatai1eee", pex = "d5:added32:" + std::string ((const char *)peer.data (), 32) + "e";
	for (auto torrent: { open, closed })
	{
		bool isPrivate = torrent == closed;
		size_t a = s.Connect (torrent), b = s.Connect (torrent);
		for (auto it: { a, b })
		{
			s.peers[it].stream->m_RemoteIdentity = i2p::data::PrivateKeys::CreateRandomKeys ().GetPublic ();
			CHECK (torrent->AddConnection (s.peers[it].conn));
		}
		auto& conn = *s.peers[a].conn;
		conn.SendExtendedMsg ();
		s.Run (0ms);
		auto hello = s.peers[a].extended; s.peers[a].extended.clear ();
		CHECK (hello.find ("ut_metadata") != std::string::npos);
		CHECK ((hello.find ("i2p_pex") == std::string::npos) == isPrivate && (hello.find ("i2p_dht") == std::string::npos) == isPrivate);
		// peer supports everything
		conn.HandleExtendedMsg ((const uint8_t *)(std::string (1, 0) + offer).data (), offer.size () + 1);
		s.Run (0ms);
		CHECK ((s.peers[a].extended.find ("rport") == std::string::npos) == isPrivate);
		CHECK ((s.peers[a].extended.find ("5:added") == std::string::npos) == isPrivate);
		auto numQueries = s.tunnel->m_DHT->m_Queries.size ();
		conn.HandleExtendedMsg ((const uint8_t *)"\3d4:porti7000ee", 15);
		s.Run (0ms);
		CHECK ((s.tunnel->m_DHT->m_Queries.size () == numQueries) == isPrivate);
		conn.HandleExtendedMsg ((const uint8_t *)("\2" + pex).data (), pex.size () + 1); // must not connect. Checked below
		CHECK (s.tunnel->CanConnectToPeer (*torrent, ePeerConnectionOriginPEX) != isPrivate);
		CHECK (s.tunnel->CanConnectToPeer (*torrent, ePeerConnectionOriginDHT) != isPrivate);
		CHECK (s.tunnel->CanConnectToPeer (*torrent, ePeerConnectionOriginTracker));
	}
	s.tunnel->m_DHT = nullptr;
	// magnet turns out to be private: peers of other origin have to go
	auto torrent = s.Add ("j", 4, false);
	size_t a = s.Connect (torrent), b = s.Connect (torrent);
	s.peers[a].conn->m_Origin = ePeerConnectionOriginPEX;
	torrent->m_IsPrivate = true;
	s.tunnel->PrivateChanged (torrent);
	s.Run (0ms);
	CHECK (!s.peers[a].conn->m_Stream && s.peers[b].conn->m_Stream);
}

// a name which isn't known is not asked for from another destination, not even for a paused torrent
static void NoLookups ()
{
	Swarm s;
	auto& context = i2p::client::context;
	auto& book = context.GetAddressBook ();
	auto shared = context.m_SharedLocalDestination;
	context.m_SharedLocalDestination = s.dest;
	s.dest->CreateDatagramDestination ();
	book.m_Addresses.emplace ("evil.i2p", std::make_shared<i2p::client::Address> (std::string (52, 'a')));
	CHECK (!book.GetAddress ("token1.evil.i2p") && book.m_Lookups.size () == 1); // this is what must not happen below
	book.m_Lookups.clear ();
	for (std::string schema: { "http", "udp" })
	{
		auto host = schema + ".evil.i2p";
		auto announce = schema + "://" + host + "/a";
		auto torrent = s.tunnel->AddTorrent ("d8:announce" + std::to_string (announce.size ()) + ":" + announce + "4:infod6:lengthi4e4:name4:" + schema.substr (0, 3) + "x" +
			"12:piece lengthi16384e6:pieces20:" + std::string (20, schema[0]) + "ee", true).torrent;
		CHECK (torrent && torrent->IsStopped ());
		s.Sync ();
		s.tunnel->m_PrivateTrackers.assign (1, i2p::http::URL ("http://private." + host + "/a"));
		CHECK (!s.tunnel->IsPrivate (*torrent));
		int id = torrent->GetAnnounceTrackerID ();
		CHECK (id >= 0 && s.tunnel->IsTrackerUsed (id, *torrent));
		torrent->SetStopped (false);
		s.tunnel->RequestTracker (id, torrent, eTrackerAnnounceEventNone);
		s.Run (0ms);
		CHECK (torrent->GetTrackerError (id) == "Address not found");
		s.tunnel->m_PrivateTrackers.clear ();
	}
	TorrentsTunnel other ("other", s.dest, g_Dir.string (), "http://common.evil.i2p/a", false);
	CHECK (book.m_Lookups.empty ());
	book.m_Addresses.erase ("evil.i2p");
	context.m_SharedLocalDestination = shared;
}

// many torrents at the same time would tell trackers that they belong together
static void AnnouncedLater ()
{
	Swarm s;
	std::vector<std::shared_ptr<Torrent> > torrents;
	for (char c = 'A'; c < 'M'; c++) torrents.push_back (s.Add (std::string ("later") + c, 4, false));
	int id = s.tunnel->AddTracker ("http://nobody.i2p/a", true);
	s.Run (0ms);
	auto reset = [&]() { for (const auto& it: torrents) it->SetTrackerError (id, ""); };
	auto numAsked = [&]() { return std::count_if (torrents.begin (), torrents.end (), [id](const auto& it) { return !it->GetTrackerError (id).empty (); }); };
	auto& pending = s.tunnel->m_PendingAnnounces;
	auto check = [&](TrackerAnnounceEvent event)
		{
			auto now = i2p::util::GetMonotonicMilliseconds ();
			s.Run (0ms);
			CHECK (!numAsked () && pending.size () == torrents.size ());
			std::set<uint64_t> times;
			for (const auto& it: pending)
			{
				CHECK (it.second.event == event && it.second.time >= now && it.second.time <= now + TRACKER_INITIAL_REQUEST_INTERVAL_VARIANCE + 1000);
				times.insert (it.second.time);
			}
			CHECK (times.size () > 3);
			for (const auto& it: torrents) it->SetNextTrackerRequestTime (id, 1); // due, but has to wait as well
			s.tunnel->HandleTrackerRequestsCheckTimer ({});
			CHECK (numAsked () < 4); // the first ones might be asked at once
			for (auto& it: pending) it.second.time = 0;
			for (const auto& it: torrents) it->SetNextTrackerRequestTime (id, now + 5000);
			s.tunnel->HandleTrackerRequestsCheckTimer ({});
			CHECK (numAsked () == (int)torrents.size () && pending.empty ());
			if (event != eTrackerAnnounceEventStopped) // the regular one doesn't follow shortly after
				for (const auto& it: torrents) CHECK (it->GetNextTrackerRequestTime (id) > now + 10000);
			reset ();
		};
	reset ();
	s.tunnel->StopTorrents ({});
	check (eTrackerAnnounceEventStopped);
	for (const auto& it: torrents) CHECK (it->IsStopped ()); // at once
	s.tunnel->StartTorrents ({});
	check (eTrackerAnnounceEventStarted);
	s.tunnel->ReannounceTorrents ({});
	check (eTrackerAnnounceEventNone);
	s.tunnel->StartTorrents ({});
	s.Run (0ms);
	s.tunnel->ReannounceTorrents ({});
	check (eTrackerAnnounceEventStarted); // is not lost
	// some of them, and changed meanwhile
	std::vector<int> two { s.tunnel->FindTorrentID (torrents[0]), s.tunnel->FindTorrentID (torrents[1]), 12345 };
	s.tunnel->StopTorrents (two);
	s.Run (0ms);
	CHECK (pending.size () == 2 && torrents[0]->IsStopped () && !torrents[2]->IsStopped ());
	s.tunnel->StartTorrents (two);
	s.Run (0ms);
	CHECK (pending.size () == 2 && pending.begin ()->second.event == eTrackerAnnounceEventStarted);
	torrents[0]->SetStopped (true);
	for (const auto& it: torrents) it->SetNextTrackerRequestTime (id, i2p::util::GetMonotonicMilliseconds () + 1000000);
	for (auto& it: pending) it.second.time = 0;
	s.tunnel->HandleTrackerRequestsCheckTimer ({});
	CHECK (pending.empty () && torrents[0]->GetTrackerError (id).empty () && !torrents[1]->GetTrackerError (id).empty ());
	// a single one doesn't wait
	reset ();
	s.tunnel->StopTorrent (two[1]);
	s.Run (0ms);
	CHECK (pending.empty () && !torrents[1]->GetTrackerError (id).empty ());
	// and nothing is left of the others
	for (auto last: { &TorrentsTunnel::StartTorrents, &TorrentsTunnel::ReannounceTorrents, &TorrentsTunnel::StopTorrents })
	{
		(s.tunnel.get ()->*last)({ two[0], two[1] });
		s.Run (0ms);
		CHECK (pending.size () == 2);
		for (int i: { 0, 1 })
		{
			if (last == &TorrentsTunnel::StopTorrents)
				s.tunnel->StartTorrent (two[i]);
			else
				s.tunnel->ReannounceTorrent (two[i]);
		}
		s.Run (0ms);
		CHECK (pending.empty ());
	}
	// verified and started again
	s.tunnel->VerifyTorrents (two);
	s.service.restart (); s.service.poll ();
	CHECK (pending.size () == 2);
	s.tunnel->VerifyTorrents ({}); // nothing
	for (int i = 0; i < 1000 && (torrents[0]->IsStopped () || torrents[1]->IsStopped ()); i++) s.Run (1ms);
	CHECK (pending.size () == 2);
	for (const auto& it: pending) CHECK (it.second.event == eTrackerAnnounceEventStarted);
	for (int i: { 0, 1 }) s.tunnel->StartTorrent (two[i]);
	s.Run (0ms);
	CHECK (pending.empty ());
	// the same one twice is a single one
	reset ();
	s.tunnel->StopTorrents ({ two[0], two[0] });
	s.Run (0ms);
	CHECK (pending.empty () && !torrents[0]->GetTrackerError (id).empty ());
	s.tunnel->StartTorrent (two[0]);
	// added again before the tracker knows that it was removed
	s.tunnel->RemoveTorrents (two, false);
	s.Run (0ms);
	CHECK (pending.size () == 2);
	torrents[0] = s.Add ("laterA", 4, false);
	torrents[1] = s.Add ("laterB", 4, false);
	s.Run (0ms);
	CHECK (pending.empty () && !torrents[0]->IsStopped ());
	two = { s.tunnel->FindTorrentID (torrents[0]), s.tunnel->FindTorrentID (torrents[1]) };
	// removed
	reset ();
	s.tunnel->StartTorrents ({});
	s.Run (0ms);
	s.tunnel->RemoveTorrents (two, false);
	s.Run (0ms);
	CHECK (s.tunnel->m_Torrents.size () == torrents.size () - 2 && s.tunnel->m_TorrentsByID.size () == torrents.size () - 2);
	s.tunnel->RemoveTorrents ({}, false);
	CHECK (s.tunnel->m_Torrents.empty () && s.tunnel->m_TorrentsByID.empty ());
	check (eTrackerAnnounceEventStopped);
	// at shutdown
	pending[torrents[0]->GetInfoHash ()] = { torrents[0], eTrackerAnnounceEventStopped, UINT64_MAX };
	pending[torrents[1]->GetInfoHash ()] = { torrents[1], eTrackerAnnounceEventStarted, UINT64_MAX };
	s.service.stop ();
	s.tunnel->Stop ();
	CHECK (pending.empty () && numAsked () == 1);
	pending[torrents[2]->GetInfoHash ()] = { torrents[2], eTrackerAnnounceEventStopped, 0 };
	s.tunnel->HandleTrackerRequestsCheckTimer ({}); // expired before and comes too late
	CHECK (pending.size () == 1 && numAsked () == 1);
}

// the tunnel is deleted at shutdown, but the destination works a bit longer
// what waits for the service thread must not use a deleted tunnel
static void DeletedWhileWaiting ()
{
	Swarm s;
	auto tunnel = std::make_shared<TorrentsTunnel> ("deleted", s.dest, g_Dir.string (), "", false);
	auto id = tunnel->AddInfoHash (Torrent::InfoHash {}).id;
	tunnel->AddTorrent ("d4:infod6:lengthi4e4:name7:deleted12:piece lengthi16384e6:pieces20:" + std::string (20, 'd') + "ee");
	tunnel->StopTorrent (id);
	tunnel->StartTorrent (id);
	tunnel->RemoveTorrent (id, false);
	tunnel->RemoveTorrents ({}, false);
	tunnel.reset ();
	s.Run (0ms);
	CHECK (!fs::exists (g_Dir / "deleted.torrent"));
}

static void TrackerAfterStop ()
{
	Swarm s;
	auto torrent = s.Add ("after", 4, false);
	auto tunnel = std::make_shared<TorrentsTunnel> ("after", s.dest, g_Dir.string (), "", false);
	std::weak_ptr<TorrentsTunnel> deleted = tunnel;
	tunnel.reset ();
	CHECK (deleted.expired ());
	auto send = [&](TrackerAnnounceEvent event)
		{
			auto stream = std::make_shared<i2p::stream::Stream> (s.service, *s.dest->GetStreamingDestination ());
			stream->m_Status = i2p::stream::eStreamStatusOpen;
			stream->m_IsSendTime = false; // stays in the buffer
			auto req = std::make_shared<boost::beast::http::request<boost::beast::http::string_body> >(boost::beast::http::verb::get, "/a", 11);
			TorrentsTunnel::SendTrackerRequest (deleted, stream, torrent, req, 0, event);
			s.Run (0ms);
			auto size = stream->m_SendBuffer.GetSize ();
			stream->m_SendBuffer.CleanUp ();
			stream->Terminate (false);
			return size;
		};
	CHECK (send (eTrackerAnnounceEventNone) == 0);
	CHECK (send (eTrackerAnnounceEventStarted) == 0);
	torrent->SetStopped (true);
	CHECK (send (eTrackerAnnounceEventStopped) > 0); // trackers have to know
	s.Run (0ms);
}

int main ()
{
	g_Dir = fs::temp_directory_path () / ("i2pd-test-limits-" + std::to_string (std::random_device ()()));
	fs::create_directories (g_Dir);
	Limiter ();
	UploadLimit ();
	DownloadLimit ();
	LateBlocks ();
	ManyPieces ();
	UploadSlots ();
	Accounting ();
	PrivateTorrent ();
	PrivateLater ();
	NoLookups ();
	AnnouncedLater ();
	DeletedWhileWaiting ();
	TrackerAfterStop ();
	fs::remove_all (g_Dir);
	return 0;
}
