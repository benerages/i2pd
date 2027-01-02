// A packet with invalid options terminates its stream. If nobody else keeps the stream,
// it must not be deleted before the packet is handled. To be run with -fsanitize=address
// Built with -fno-access-control to put a stream into the established state without a peer.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <thread>
#include "Crypto.h"
#include "Destination.h"
#include "I2PEndian.h"
#include "Streaming.h"

using namespace i2p::stream;

#define CHECK(cond) do { if (!(cond)) { \
	fprintf (stderr, "%s:%d: failed: %s\n", __FILE__, __LINE__, #cond); return 1; } } while (0)

static Packet * InvalidPacket (StreamingDestination& dest, uint32_t sendStreamID, uint32_t receiveStreamID)
{
	auto packet = dest.NewPacket ();
	memset (packet->buf, 0, 22);
	htobe32buf (packet->buf, sendStreamID);
	htobe32buf (packet->buf + 4, receiveStreamID);
	htobe32buf (packet->buf + 8, 1); // seqn
	htobe16buf (packet->buf + 18, PACKET_FLAG_NO_ACK);
	htobe16buf (packet->buf + 20, 1000); // options are longer than the packet
	packet->offset = 0; packet->len = 22;
	return packet;
}

static Packet * FollowOnPacket (StreamingDestination& dest, uint32_t receiveStreamID, uint32_t seqn)
{
	auto packet = dest.NewPacket ();
	memset (packet->buf, 0, 22);
	htobe32buf (packet->buf + 4, receiveStreamID);
	htobe32buf (packet->buf + 8, seqn);
	packet->offset = 0; packet->len = 22;
	return packet;
}

static size_t NumSavedPackets (const StreamingDestination& dest)
{
	size_t num = 0;
	for (const auto& it: dest.m_SavedPackets) num += it.second.size ();
	return num;
}

// packets of streams without SYN are limited, for all streams together too
static int SavedPackets (std::shared_ptr<StreamingDestination> dest)
{
	for (uint32_t i = 1; i <= 100; i++) dest->HandleNextPacket (FollowOnPacket (*dest, 1, i));
	CHECK (NumSavedPackets (*dest) >= 10 && NumSavedPackets (*dest) <= 20);
	for (uint32_t id = 2; id < 3000; id++)
		for (uint32_t i = 1; i <= 5; i++) dest->HandleNextPacket (FollowOnPacket (*dest, id, i));
	CHECK (NumSavedPackets (*dest) == 1024);
	dest->Stop (); // nothing is kept afterwards, timers still hold the destination
	CHECK (!NumSavedPackets (*dest));
	// and there is room again
	dest->HandleNextPacket (FollowOnPacket (*dest, 1, 1));
	CHECK (NumSavedPackets (*dest) == 1);
	dest->Stop ();
	return 0;
}

// the acceptor is set and reset by other threads while streams come in. To be run with -fsanitize=thread
static int Acceptors (boost::asio::io_context& service, std::shared_ptr<StreamingDestination> dest)
{
	std::atomic<bool> isStopped { false };
	std::atomic<int> numCalls { 0 };
	std::thread t ([&]
		{
			while (!isStopped)
			{
				dest->AcceptOnce ([&numCalls](std::shared_ptr<Stream>) { numCalls++; });
				service.restart (); service.run_for (std::chrono::milliseconds (1)); // timers would keep it
				dest->IsAcceptorSet ();
			}
		});
	for (int i = 0; i < 2000; i++)
	{
		dest->SetAcceptor ([&numCalls](std::shared_ptr<Stream>) { numCalls++; });
		dest->ResetAcceptor ();
	}
	isStopped = true; t.join ();
	CHECK (numCalls > 0);
	service.restart (); service.run_for (std::chrono::milliseconds (10)); // the last AcceptOnce
	dest->ResetAcceptor ();
	// reset before the queued streams are handed over
	dest->m_PendingIncomingStreams.push_back (dest->CreateNewIncomingStream (77));
	dest->m_PendingIncomingStreams.back ()->m_Status = eStreamStatusOpen;
	dest->SetAcceptor ([](std::shared_ptr<Stream>) {});
	dest->ResetAcceptor ();
	service.restart (); service.run_for (std::chrono::milliseconds (10)); // threw bad_function_call
	CHECK (dest->m_PendingIncomingStreams.size () == 1);
	// the next acceptor might be set while the old one is told about the end
	dest->SetAcceptor ([&](std::shared_ptr<Stream> s) { if (!s) dest->SetAcceptor ([](std::shared_ptr<Stream>) {}); });
	dest->ResetAcceptor ();
	CHECK (dest->IsAcceptorSet ());
	// but the one before AcceptOnce doesn't come back
	dest->AcceptOnce ([](std::shared_ptr<Stream>) {});
	dest->m_PendingIncomingStreams.clear ();
	service.restart (); service.run_for (std::chrono::milliseconds (10));
	dest->ResetAcceptor ();
	CHECK (!dest->IsAcceptorSet ());
	dest->Stop ();
	return 0;
}

int main ()
{
	i2p::crypto::InitCrypto (false);
	boost::asio::io_context service;
	auto owner = std::make_shared<i2p::client::ClientDestination> (service, i2p::data::PrivateKeys::CreateRandomKeys (), false);
	auto dest = owner->CreateStreamingDestination (0);
	const uint32_t remoteID = 12345;
	for (bool isKnown: { true, false }) // by our stream ID, or only by the one of the peer
	{
		auto stream = dest->CreateNewIncomingStream (remoteID);
		stream->m_SendStreamID = remoteID;
		stream->m_Status = eStreamStatusOpen;
		stream->m_LastReceivedSequenceNumber = 0;
		auto id = stream->GetRecvStreamID ();
		stream = nullptr; // no weak_ptr either, the memory would stay
		CHECK (dest->GetNumStreams () == 1);
		dest->HandleNextPacket (InvalidPacket (*dest, isKnown ? id : 0, remoteID));
		CHECK (!dest->GetNumStreams ());
	}
	if (SavedPackets (dest) || Acceptors (service, dest)) return 1;
	service.stop ();
	owner->Stop ();
	return 0;
}
