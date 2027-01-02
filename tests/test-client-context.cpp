// Destinations and UDP forward tunnels while tunnels are reloaded, and acceptors without file descriptors.
// To be run with -fsanitize=address and -fsanitize=thread. Built with -fno-access-control
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <string>
#include <thread>
#include <vector>
#ifndef _WIN32
#include <sys/resource.h>
#include <unistd.h>
#endif
#include "ClientContext.h"
#include "Config.h"
#include "Crypto.h"
#include "Destination.h"
#include "FS.h"
#include "I2PService.h"
#ifndef NO_TORRENTS
#include "TorrentsRPC.h"
#endif

using namespace i2p::client;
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

template<typename F>
static bool WaitFor (F&& f, std::chrono::milliseconds timeout = 5s)
{
	auto end = std::chrono::steady_clock::now () + timeout;
	while (!f ())
	{
		if (std::chrono::steady_clock::now () > end) return false;
		std::this_thread::sleep_for (10ms);
	}
	return true;
}

static void Lookups ()
{
	boost::asio::io_context service;
	auto keys = i2p::data::PrivateKeys::CreateRandomKeys ();
	auto ident = keys.GetPublic ()->GetIdentHash ();
	std::atomic<bool> isStopped { false };
	std::thread t ([&]
		{
			while (!isStopped) context.FindLocalDestination (ident);
		});
	for (int i = 0; i < 300; i++)
	{
		std::vector<std::shared_ptr<ClientDestination> > dests;
		for (int j = 0; j < 10; j++)
			dests.push_back (std::make_shared<ClientDestination>(service, i2p::data::PrivateKeys::CreateRandomKeys (), false));
		for (auto& it: dests)
		{
			std::lock_guard<std::mutex> l(context.m_DestinationsMutex);
			context.m_Destinations.emplace (it->GetIdentHash (), it);
		}
		std::lock_guard<std::mutex> l(context.m_DestinationsMutex);
		for (auto& it: dests) context.m_Destinations.erase (it->GetIdentHash ());
	}
	isStopped = true; t.join ();
}

// a destination looks for another one while it is stopped by the reload
static void StopDuringReload ()
{
	auto dest = context.CreateNewLocalDestination (i2p::data::PrivateKeys::CreateRandomKeys (), false);
	auto ident = dest->GetIdentHash ();
	std::atomic<bool> isBusy { false }, isDone { false };
	boost::asio::post (dest->GetService (), [&]
		{
			isBusy = true;
			std::this_thread::sleep_for (1s); // reload waits for us meanwhile
			context.FindLocalDestination (ident);
			isDone = true;
		});
	CHECK (WaitFor ([&] { return isBusy.load (); }));
	auto start = std::chrono::steady_clock::now ();
	context.ReloadConfig ();
	CHECK (isDone);
	CHECK (std::chrono::steady_clock::now () - start < 4s);
	CHECK (!context.FindLocalDestination (ident));
}

static void WriteTunnels (std::string_view forward)
{
	std::ofstream f (g_Dir / "tunnels.conf");
	if (!forward.empty ()) f << "[fwd]\ntype = udpforward\nhost = 127.0.0.1\nkeys = fwd.dat\n" << forward << "\n";
}

static void UDPForward ()
{
	// still receives after reload
	WriteTunnels ("port = 9");
	context.ReloadConfig ();
	CHECK (context.m_UDPForwardTunnels.size () == 1);
	auto tunnel = context.m_UDPForwardTunnels.begin ()->second;
	auto datagram = tunnel->m_LocalDestination->GetDatagramDestination ();
	CHECK (datagram && datagram->m_DefaultReceiver);
	context.ReloadConfig ();
	CHECK (context.m_UDPForwardTunnels.size () == 1 && context.m_UDPForwardTunnels.begin ()->second == tunnel);
	CHECK (datagram->m_DefaultReceiver);

	// changes are used
	for (std::string_view changed: { "port = 10", "port = 10\nsilent = true" })
	{
		WriteTunnels (changed);
		context.ReloadConfig ();
		CHECK (context.m_UDPForwardTunnels.size () == 1);
		CHECK (context.m_UDPForwardTunnels.begin ()->second != tunnel);
		tunnel = context.m_UDPForwardTunnels.begin ()->second;
		CHECK (tunnel->m_ForwardTo.port () == 10 && tunnel->m_IsSilent == changed.ends_with ("true"));
		CHECK (datagram->m_DefaultReceiver);
	}

	// a server which doesn't answer must not take a socket for good
	boost::asio::io_context service;
	boost::asio::ip::udp::socket server (service, boost::asio::ip::udp::endpoint (boost::asio::ip::address_v4::loopback (), 0));
	tunnel->m_ForwardTo = server.local_endpoint ();
	auto from = i2p::data::PrivateKeys::CreateRandomKeys ();
	const uint8_t data[] = "test";
	auto& tunnelService = tunnel->m_LocalDestination->GetService ();
	auto run = [&](auto f)
	{
		std::promise<void> done;
		boost::asio::post (tunnelService, [&] { f (); done.set_value (); });
		done.get_future ().wait ();
	};
	run ([&] { tunnel->HandleDatagram (*from.GetPublic (), 1, 2, data, 4, nullptr); });
	std::array<uint8_t, 64> buf; boost::asio::ip::udp::endpoint ep;
	CHECK (server.receive_from (boost::asio::buffer (buf), ep) == 4);
	std::shared_ptr<I2PUDPForwardTunnel::Connection> conn;
	CHECK (WaitFor ([&] { run ([&] { if (!tunnel->m_Connections.empty ()) conn = tunnel->m_Connections.front (); }); return (bool)conn; }));
	run ([&]
		{
			CHECK (std::get<0>(*conn).is_open ());
			std::get<4>(*conn) = 0; // a while ago
			tunnel->HandleConnectionsCleanupTimer (boost::system::error_code ());
			CHECK (tunnel->m_Connections.empty ());
			CHECK (!std::get<0>(*conn).is_open ());
		});
	conn = nullptr;

	// removed from the config while it waits for an answer, which arrives afterwards
	run ([&] { tunnel->HandleDatagram (*from.GetPublic (), 1, 2, data, 4, nullptr); });
	CHECK (server.receive_from (boost::asio::buffer (buf), ep) == 4);
	auto dest = tunnel->m_LocalDestination;
	dest->Acquire (); // to keep it running
	WriteTunnels ("");
	tunnel = nullptr;
	context.ReloadConfig ();
	CHECK (context.m_UDPForwardTunnels.empty ());
	boost::system::error_code ec;
	server.send_to (boost::asio::buffer (data), ep, 0, ec);
	std::this_thread::sleep_for (200ms);
	dest->Release ();

	// destination goes with its tunnel, also if a response is missing. Checked for leaks at the end
	WriteTunnels ("port = 9");
	context.ReloadConfig ();
	tunnel = context.m_UDPForwardTunnels.begin ()->second;
	tunnel->m_ForwardTo = server.local_endpoint ();
	auto ident = tunnel->m_LocalDestination->GetIdentHash ();
	std::promise<void> sent;
	boost::asio::post (tunnel->m_LocalDestination->GetService (), [&]
		{
			tunnel->HandleDatagram (*from.GetPublic (), 1, 2, data, 4, nullptr);
			sent.set_value ();
		});
	sent.get_future ().wait ();
	CHECK (server.receive_from (boost::asio::buffer (buf), ep) == 36); // ident and data
	WriteTunnels ("");
	tunnel = nullptr; dest = nullptr; datagram = nullptr;
	context.ReloadConfig ();
	CHECK (!context.FindLocalDestination (ident));
}

// two threads want a destination with the same keys
static void SameKeys ()
{
	for (int i = 0; i < 500; i++)
	{
		boost::asio::io_context service;
		auto keys = i2p::data::PrivateKeys::CreateRandomKeys ();
		std::shared_ptr<ClientDestination> dest[2];
		bool isStarted[2];
		std::atomic<int> numReady { 0 };
		auto create = [&](int n)
		{
			numReady++;
			while (numReady < 2) {}
			dest[n] = context.CreateNewLocalDestination (service, keys, false);
			isStarted[n] = dest[n]->GetStreamingDestination () != nullptr;
		};
		std::thread t (create, 0);
		create (1); t.join ();
		CHECK (dest[0] == dest[1] && isStarted[0] && isStarted[1]);
		service.stop (); // it never ran, nobody is to wait for it
		context.DeleteLocalDestination (dest[0]);
	}
}

#ifndef _WIN32
class TestAcceptor: public TCPIPAcceptor
{
	public:

		TestAcceptor (std::shared_ptr<ClientDestination> dest): TCPIPAcceptor ("127.0.0.1", 0, dest) {}
		~TestAcceptor () { Stop (); }
		std::atomic<int> numAccepted { 0 };

	protected:

		std::shared_ptr<I2PServiceHandler> CreateHandler (std::shared_ptr<boost::asio::ip::tcp::socket> socket) override
		{
			numAccepted++;
			return nullptr;
		}
};

// takes all file descriptors which are left
class NoDescriptors
{
	public:

		NoDescriptors ()
		{
			getrlimit (RLIMIT_NOFILE, &m_Limit);
			auto limit = m_Limit; limit.rlim_cur = 256;
			setrlimit (RLIMIT_NOFILE, &limit);
			for (int fd; (fd = dup (0)) >= 0;) m_FDs.push_back (fd);
		}
		~NoDescriptors ()
		{
			for (auto fd: m_FDs) close (fd);
			setrlimit (RLIMIT_NOFILE, &m_Limit);
		}

	private:

		rlimit m_Limit;
		std::vector<int> m_FDs;
};

static void Acceptors ()
{
	boost::asio::io_context service;
	boost::asio::ip::tcp::socket client (service, boost::asio::ip::tcp::v4 ());
	auto dest = context.CreateNewLocalDestination (i2p::data::PrivateKeys::CreateRandomKeys (), false);
	dest->Acquire ();
	auto acceptor = std::make_shared<TestAcceptor>(dest);
	acceptor->Start ();
	{
		NoDescriptors none;
		client.connect (acceptor->GetLocalEndpoint ());
		std::this_thread::sleep_for (300ms);
		CHECK (!acceptor->numAccepted);
	}
	CHECK (WaitFor ([&] { return acceptor->numAccepted == 1; }));
	// stopped while it waits for the next try
	{
		NoDescriptors none;
		client.close (); // this one is used by the next
		client.open (boost::asio::ip::tcp::v4 ());
		client.connect (acceptor->GetLocalEndpoint ());
		std::this_thread::sleep_for (300ms);
		acceptor->Stop ();
	}
	acceptor = nullptr;
	std::this_thread::sleep_for (1500ms);
	// stopped and deleted while the service thread accepts
	for (int i = 0; i < 200; i++)
	{
		acceptor = std::make_shared<TestAcceptor>(dest);
		acceptor->Start ();
		client.close ();
		client.open (boost::asio::ip::tcp::v4 ());
		client.connect (acceptor->GetLocalEndpoint ());
		std::this_thread::sleep_for (std::chrono::microseconds (i));
		acceptor->Stop ();
		acceptor = nullptr;
	}
	dest->Release ();

#ifndef NO_TORRENTS
	boost::asio::ip::tcp::socket client1 (service, boost::asio::ip::tcp::v4 ());
	auto server = std::make_shared<i2p::torrents::TorrentsRPCServer>("127.0.0.1", 0);
	server->Start ();
	{
		NoDescriptors none;
		client1.connect (server->m_Acceptor.local_endpoint ());
		std::this_thread::sleep_for (300ms);
	}
	boost::asio::write (client1, boost::asio::buffer (std::string ("GET /x HTTP/1.1\r\nHost: localhost\r\n\r\n")));
	client1.non_blocking (true);
	std::array<char, 16> buf;
	CHECK (WaitFor ([&]
		{
			boost::system::error_code ec;
			return client1.read_some (boost::asio::buffer (buf), ec) > 0;
		}));
	server->Stop ();
#endif
}
#endif

int main (int argc, char * argv[])
{
	g_Dir = fs::temp_directory_path () / ("i2pd-test-context-" + std::to_string (std::chrono::steady_clock::now ().time_since_epoch ().count ()));
	fs::create_directories (g_Dir);
	auto dir = "--datadir=" + g_Dir.string ();
	std::vector<const char *> args { argv[0], dir.c_str (), "--httpproxy.enabled=0", "--socksproxy.enabled=0" };
	i2p::config::Init ();
	i2p::config::ParseCmdline (args.size (), (char **)args.data ());
	i2p::config::Finalize ();
	i2p::fs::DetectDataDir (g_Dir.string (), false);
	i2p::fs::Init ();
	i2p::crypto::InitCrypto (false);
	context.CreateNewSharedLocalDestination ();

	std::string only = argc > 1 ? argv[1] : ""; // name of a single test
	auto run = [&only](const char * name, void (*f)()) { if (only.empty () || only == name) f (); };
	run ("lookups", Lookups);
	run ("stop", StopDuringReload);
	run ("udp", UDPForward);
	run ("keys", SameKeys);
#ifndef _WIN32
	run ("acceptors", Acceptors);
#endif

	context.m_SharedLocalDestination->Release ();
	context.m_SharedLocalDestination = nullptr;
	for (auto& it: context.GetDestinationsList ()) it.second->Stop ();
	context.m_Destinations.clear ();
	std::error_code ec; fs::remove_all (g_Dir, ec);
	return 0;
}
