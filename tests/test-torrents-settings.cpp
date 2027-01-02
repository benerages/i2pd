// Settings of a torrents tunnel: what is changed in the browser goes before tunnels.conf
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>
#ifndef _WIN32
#include <sys/stat.h>
#endif
#include "Destination.h"
#include "RouterContext.h"
#include "TorrentsSettings.h"
#include "TorrentsRPC.h"
#include "TorrentsTunnel.h"

using namespace i2p::torrents;
namespace fs = std::filesystem;
namespace json = boost::json;

static fs::path g_Dir;

#define CHECK(cond) \
	if (!(cond)) \
	{ \
		fprintf (stderr, "line %d: %s\n", __LINE__, #cond); \
		std::error_code ec; fs::remove_all (g_Dir, ec); \
		std::_Exit (1); \
	}

using Errors = TorrentsSettings::Errors;

static json::object Obj (std::string_view s) { return json::parse (s).as_object (); }

static fs::path NewDir ()
{
	static int n = 0;
	auto dir = g_Dir / ("i2pd" + std::to_string (++n));
	fs::create_directories (dir / "downloads");
	return dir;
}

static TorrentsSettings Make (const fs::path& dir, TorrentsTunnelConfig config = {})
{
	if (config.dataDir.empty ()) config.dataDir = (dir / "downloads").string ();
	return TorrentsSettings (dir, "torrents", config);
}

static fs::path File (const fs::path& dir) { return dir / "torrents-settings" / "torrents.json"; }

static void Write (const fs::path& dir, std::string_view content)
{
	fs::create_directories (File (dir).parent_path ());
	std::ofstream (File (dir), std::ios::binary) << content;
}

static std::string Read (const fs::path& path)
{
	std::ifstream f (path, std::ios::binary);
	return { std::istreambuf_iterator<char> (f), {} };
}

// the only field in error, or empty if there is none or several
static std::string SetError (TorrentsSettings& s, std::string_view values)
{
	Errors errors;
	if (s.Set (Obj (values), errors)) return "";
	return errors.size () == 1 ? errors.begin ()->first : "several";
}
static bool Set (TorrentsSettings& s, std::string_view values)
{
	Errors errors;
	bool ok = s.Set (Obj (values), errors);
	for (const auto& it: errors) fprintf (stderr, "%s: %s\n", it.first.c_str (), it.second.c_str ());
	return ok && errors.empty ();
}

static void Defaults ()
{
	auto dir = NewDir ();
	auto s = Make (dir);
	CHECK (s.IsDHTEnabled ());
	CHECK (!s.UseOpenTrackers ());
	CHECK (!s.AreTrackersChanged ());
	CHECK (!s.IsDataDirChanged ());
	CHECK (s.GetDataDir () == (dir / "downloads").string ());
	CHECK (s.GetTunnelOption ("inbound.quantity") == 5 && s.GetTunnelOption ("outbound.length") == 3);
	auto trackers = s.GetTrackers ();
	CHECK (trackers.size () == 5);
	for (const auto& it: trackers) CHECK (!it.open);
	CHECK (trackers[0].announce == "http://tracker2.postman.i2p/announce.php");
	auto values = s.Get ().at ("values").as_object ();
	CHECK (values.at ("theme") == "system" && values.at ("refresh-seconds") == 5 && values.at ("page-size") == 50);
	CHECK (values.at ("smart-sorting") == false && values.at ("collapsible-panels") == true);
	CHECK (values.at ("i2cp-options").as_object ().empty ());
	CHECK (s.Get ().at ("origins").at ("dht-enabled") == "default");
	CHECK (!fs::exists (File (dir))); // nothing is written until somebody changes something
}

static void ValuesOfTunnelsConf ()
{
	auto dir = NewDir ();
	TorrentsTunnelConfig config;
	config.dht = false;
	config.trackers = "http://a.i2p/announce,udp://tracker2.postman.i2p/announce.php";
	config.tunnels = { { "inbound.quantity", 8 } };
	auto s = Make (dir, config);
	CHECK (!s.IsDHTEnabled () && s.UseOpenTrackers () && !s.AreTrackersChanged ());
	CHECK (s.GetTunnelOption ("inbound.quantity") == 8);
	auto trackers = s.GetTrackers ();
	CHECK (trackers.size () == 7);
	CHECK (trackers[0].open && trackers[0].announce == "http://a.i2p/announce");
	CHECK (trackers[1].open && !trackers[2].open);
	auto origins = s.Get ().at ("origins").as_object ();
	CHECK (origins.at ("dht-enabled") == "tunnels.conf" && origins.at ("inbound-quantity") == "tunnels.conf");
	CHECK (origins.at ("outbound-quantity") == "default" && origins.at ("trackers") == "tunnels.conf");
	CHECK (origins.at ("data-directory") == "tunnels.conf");
	// the file goes first, null goes back
	CHECK (Set (s, R"({"dht-enabled":true,"inbound-quantity":2})"));
	CHECK (s.IsDHTEnabled () && s.GetTunnelOption ("inbound.quantity") == 2);
	CHECK (s.Get ().at ("origins").at ("dht-enabled") == "file");
	CHECK (Set (s, R"({"dht-enabled":null,"inbound-quantity":null})"));
	CHECK (!s.IsDHTEnabled () && s.GetTunnelOption ("inbound.quantity") == 8);
}

static void SaveAndLoad ()
{
	auto dir = NewDir ();
	auto s = Make (dir);
	CHECK (Set (s, R"({"dht-enabled":false,"use-open-trackers":true,"inbound-length":1,"theme":"dark","page-size":10,
		"refresh-seconds":0,"smart-sorting":true,"collapsible-panels":false,"i2cp-options":{"i2p.streaming.profile":"2"},
		"trackers":[{"name":"A","website":"http://a.i2p/","announce":"udp://a.i2p:6969/","type":"open"}]})"));
#ifndef _WIN32
	CHECK (fs::status (File (dir)).permissions () == (fs::perms::owner_read | fs::perms::owner_write));
#endif
	size_t files = 0;
	for ([[maybe_unused]] const auto& it: fs::directory_iterator (File (dir).parent_path ())) files++;
	CHECK (files == 1); // no temporary file left
	auto s2 = Make (dir);
	CHECK (s2.Get ().at ("values") == s.Get ().at ("values"));
	CHECK (!s2.IsDHTEnabled () && s2.UseOpenTrackers () && s2.AreTrackersChanged ());
	CHECK (s2.GetTunnelOption ("inbound.length") == 1);
	CHECK (s2.GetI2CPOptions ().at ("i2p.streaming.profile") == "2");
	auto trackers = s2.GetTrackers ();
	CHECK (trackers.size () == 1 && trackers[0].name == "A" && trackers[0].website == "http://a.i2p/" && trackers[0].open);
	// only changed values are stored
	auto stored = Obj (Read (File (dir)));
	CHECK (stored.at ("version") == 1 && !stored.at ("values").as_object ().contains ("outbound-length"));
}

static void AllOrNothing ()
{
	auto dir = NewDir ();
	auto s = Make (dir);
	CHECK (SetError (s, R"({"dht-enabled":false,"page-size":9})") == "page-size");
	CHECK (s.IsDHTEnabled () && !fs::exists (File (dir)));
	CHECK (SetError (s, R"({"no-such-setting":1})") == "no-such-setting");
	// can't be saved: nothing changes
	std::ofstream (dir / "torrents-settings") << "a file where the directory should be";
	Errors errors;
	CHECK (!s.Set (Obj (R"({"dht-enabled":false})"), errors));
	CHECK (s.IsDHTEnabled ());
}

static void Limits ()
{
	auto s = Make (NewDir ());
	const std::vector<std::tuple<std::string, int, int> > limits
	{
		{ "inbound-quantity", 1, 10 }, { "outbound-quantity", 1, 10 },
		{ "inbound-length", 1, 4 }, { "outbound-length", 1, 4 }, { "page-size", 10, 1000 },
		{ "startup-delay", 0, 60 }, { "uploader-limit", 0, 999 }
	};
	for (const auto& [key, min, max]: limits)
	{
		auto value = [key = key](int v) { return "{\"" + key + "\":" + std::to_string (v) + "}"; };
		CHECK (Set (s, value (min)) && Set (s, value (max)));
		CHECK (SetError (s, value (min - 1)) == key && SetError (s, value (max + 1)) == key);
		CHECK (SetError (s, "{\"" + key + "\":\"5\"}") == key && SetError (s, "{\"" + key + "\":5.5}") == key);
	}
	Errors errors;
	CHECK (!s.Set (Obj (R"({"up-limit":3})"), errors) && errors.at ("up-limit") == "Must be 0 or a number from 5 to 1000000.");
	for (const auto& [key, min]: { std::pair { "up-limit", 5 }, { "down-limit", 10 } }) // KB/s
	{
		auto value = [key](int v) { return "{\"" + std::string (key) + "\":" + std::to_string (v) + "}"; };
		CHECK (Set (s, value (min)) && s.GetNumber (key) == min && Set (s, value (1000000)) && Set (s, value (0)));
		CHECK (SetError (s, value (min - 1)) == key && SetError (s, value (-1)) == key && SetError (s, value (1000001)) == key);
	}
	for (std::string key: { "auto-start", "start-added", "files-readable" })
	{
		CHECK (s.GetFlag (key) == (key != "files-readable"));
		CHECK (Set (s, "{\"" + key + "\":" + (s.GetFlag (key) ? "false" : "true") + "}") && s.GetFlag (key) == (key == "files-readable"));
		CHECK (SetError (s, "{\"" + key + "\":1}") == key);
	}
	CHECK (SetError (s, R"({"refresh-seconds":3})") == "refresh-seconds");
	CHECK (Set (s, R"({"refresh-seconds":1800})"));
	CHECK (SetError (s, R"({"theme":"pink"})") == "theme");
	CHECK (SetError (s, R"({"dht-enabled":1})") == "dht-enabled");
}

static void DataDirectory ()
{
	auto dir = NewDir ();
	auto s = Make (dir);
	s.SetActive ();
	auto set = [&s](const fs::path& path) { return SetError (s, json::serialize (json::object {{ "data-directory", path.string () }})); };
	const std::string field = "data-directory";
	CHECK (set ("relative") == field);
	CHECK (set ("") == field);
	CHECK (set (dir / "missing") == field);
	std::ofstream (dir / "file") << "x";
	CHECK (set (dir / "file") == field);
#ifdef __linux__
	{
		// even root can't write there
		TorrentsSettings::Errors errors;
		CHECK (!s.Set ({{ "data-directory", "/proc" }}, errors));
		CHECK (errors[field].find ("/etc/apparmor.d/local/usr.bin.i2pd") != std::string::npos);
	}
#endif
	fs::create_directories (dir / "torrents" / "web" / "sub");
	fs::create_directories (dir / "torrents-settings");
	CHECK (set (dir / "torrents" / "web") == field);
	CHECK (set (dir / "torrents" / "web" / "sub") == field);
	CHECK (set (dir / "torrents") == field);
	CHECK (set (dir / "torrents-settings") == field);
	CHECK (set (dir) == field); // keys and settings are here
	CHECK (set (dir / "downloads" / "..") == field);
	CHECK (set (g_Dir) == field);
	fs::create_directory_symlink (dir / "torrents" / "web", dir / "link");
	CHECK (set (dir / "link") == field);
	{
		// web UI and settings are somewhere else, keys are still here
		auto dir2 = NewDir (), outside = NewDir ();
		fs::create_directories (outside / "web");
		fs::create_directories (outside / "conf" / "settings");
		fs::create_directories (dir2 / "torrents");
		fs::create_directory_symlink (outside / "web", dir2 / "torrents" / "web");
		fs::create_directory_symlink (outside / "conf" / "settings", dir2 / "torrents-settings");
		auto s2 = Make (dir2);
		for (const auto& path: { dir2, g_Dir, dir2 / "torrents", dir2 / "torrents-settings", outside / "web", outside / "conf", outside / "conf" / "settings" })
			CHECK (SetError (s2, json::serialize (json::object {{ "data-directory", path.string () }})) == field);
	}

	CHECK (s.Get ().at ("restart-required").as_array ().empty ());
	fs::create_directories (dir / "other");
	CHECK (set (dir / "other") == "");
	CHECK (fs::is_empty (dir / "other")); // probe is removed
	CHECK (s.IsDataDirChanged () && s.GetDataDir () == (dir / "other").string ());
	CHECK (s.Get ().at ("restart-required") == json::array ({ "data-directory" }));
	// back to the one of tunnels.conf: nothing to remember
	CHECK (set (dir / "downloads") == "");
	CHECK (!s.IsDataDirChanged () && s.Get ().at ("restart-required").as_array ().empty ());
	// not there at the next start, e.g. not mounted
	CHECK (set (dir / "other") == "");
	fs::remove (dir / "other");
	auto s2 = Make (dir);
	CHECK (s2.IsDataDirChanged () && s2.GetDataDir () == (dir / "other").string ());
	CHECK (!fs::exists (dir / "other"));
}

static std::string Tracker (std::string_view announce, std::string_view website = "", std::string_view name = "T", std::string_view type = "open")
{
	return json::serialize (json::object {{ "trackers", json::array { json::object {
		{ "name", name }, { "website", website }, { "announce", announce }, { "type", type } }}}});
}

static void Trackers ()
{
	auto s = Make (NewDir ());
	for (const char * it: { "http://a.i2p/announce", "http://a.i2p:81/a?x=1", "udp://a.i2p/", "udp://a.i2p:6969/",
		"http://w7tpbzncbcocrqtwwm3nezhnnsw4ozadvi2hmvzdhrqzfxfum7wa.b32.i2p/a" })
		CHECK (Set (s, Tracker (it)));
	for (const char * it: { "", "https://a.i2p/announce", "http://example.com/announce", "http://a.i2p.example.com/", "a.i2p",
		"http://.i2p/", "http://a.i2p/a b", "http://a.i2p/\n", "http://u:p@a.i2p/", "ftp://a.i2p/" })
		CHECK (SetError (s, Tracker (it)) == "trackers.0.announce");
	CHECK (Set (s, Tracker ("http://a.i2p/", "https://a.i2p/")) && Set (s, Tracker ("http://a.i2p/", "")));
	for (const char * it: { "javascript:alert(1)", "data:text/html,x", "a.i2p", "http://", "http://a b/" })
		CHECK (SetError (s, Tracker ("http://a.i2p/", it)) == "trackers.0.website");
	CHECK (SetError (s, Tracker ("http://a.i2p/", "", "")) == "trackers.0.name");
	CHECK (SetError (s, Tracker ("http://a.i2p/", "", "a\nb")) == "trackers.0.name");
	CHECK (SetError (s, Tracker ("http://a.i2p/", "", "T", "secret")) == "trackers.0.type");
	CHECK (Set (s, Tracker ("http://a.i2p/", "", "T", "private")));
	CHECK (SetError (s, R"({"trackers":[{"name":"A","website":"","announce":"http://a.i2p/","type":"open"},
		{"name":"B","website":"","announce":"http://a.i2p/","type":"standard"}]})") == "trackers.1.announce");
	CHECK (SetError (s, R"({"trackers":[1]})") == "trackers");
	CHECK (SetError (s, R"({"trackers":{}})") == "trackers");
	CHECK (Set (s, R"({"trackers":[]})") && s.GetTrackers ().empty ()); // all deleted
	CHECK (Set (s, R"({"trackers":null})") && s.GetTrackers ().size () == 5);
}

// others could find the router then. Possible in tunnels.conf only
static void NoHops ()
{
	auto dir = NewDir ();
	Write (dir, R"({"version":1,"values":{"inbound-length":0,"outbound-length":0,"page-size":20}})");
	auto s = Make (dir);
	CHECK (s.GetTunnelOption ("inbound.length") == 3 && s.GetTunnelOption ("outbound.length") == 3);
	CHECK (s.Get ().at ("values").at ("page-size") == 20 && s.Get ().at ("problems").as_array ().empty ());
	for (std::string name: { "inbound.length", "outbound.length" })
	{
		TorrentsTunnelConfig config;
		config.tunnels.emplace (name, name.starts_with ("in") ? 0 : -1);
		auto s2 = Make (NewDir (), config);
		CHECK (s2.GetTunnelOption (name) <= 0);
		auto problems = s2.Get ().at ("problems").as_array ();
		CHECK (problems.size () == 1 && std::string (problems[0].as_string ()).find ("IP address") != std::string::npos);
	}
}

static void I2CPOptions ()
{
	auto s = Make (NewDir ());
	s.SetActive ();
	for (const char * it: { "inbound.quantity", "outbound.length", "i2cp.leaseSetPrivKey", "i2cp.leaseSetClient.dh.1",
		"i2cp.leaseSetClient.psk.1", "i2cp.leaseSetAuthType", "inbound.randomKey", "outbound.randomKey", "no.such.option" })
		CHECK (SetError (s, json::serialize (json::object {{ "i2cp-options", json::object {{ it, "1" }} }})) == std::string ("i2cp-options.") + it);
	CHECK (SetError (s, R"({"i2cp-options":{"i2p.streaming.maxResends":"many"}})") == "i2cp-options.i2p.streaming.maxResends");
	CHECK (SetError (s, R"({"i2cp-options":{"i2p.streaming.maxResends":"-1"}})") == "i2cp-options.i2p.streaming.maxResends");
	CHECK (SetError (s, R"({"i2cp-options":{"i2p.streaming.maxResends":5}})") == "i2cp-options.i2p.streaming.maxResends");
	CHECK (SetError (s, R"({"i2cp-options":{"explicitPeers":"a\nb"}})") == "i2cp-options.explicitPeers");
	CHECK (Set (s, R"({"i2cp-options":{"inbound.lengthVariance":"-1","i2p.streaming.answerPings":"false","explicitPeers":"abc,def"}})"));
	CHECK (s.GetI2CPOptions ().size () == 3);
	CHECK (s.Get ().at ("restart-required") == json::array ({ "i2cp-options" }));
}

static void BrokenFile ()
{
	auto dir = NewDir ();
	Write (dir, "{\"version\":1,\"values\":{\"dht-enab");
	auto s = Make (dir);
	CHECK (s.IsDHTEnabled ());
	CHECK (s.Get ().at ("problems").as_array ().size () == 1);
	CHECK (Read (File (dir)) == "{\"version\":1,\"values\":{\"dht-enab"); // left alone
	CHECK (Set (s, R"({"dht-enabled":false})"));
	CHECK (Read (File (dir).string () + ".bad") == "{\"version\":1,\"values\":{\"dht-enab");
	CHECK (s.Get ().at ("problems").as_array ().empty ());
	CHECK (!Make (dir).IsDHTEnabled ());
	for (const char * it: { "", "[]", "{}", "{\"values\":1}", "null" })
	{
		Write (dir, it);
		CHECK (Make (dir).IsDHTEnabled () && Make (dir).Get ().at ("problems").as_array ().size () == 1);
	}
}

static void BadValuesAreSkipped ()
{
	auto dir = NewDir ();
	Write (dir, R"({"version":7,"values":{"dht-enabled":"no","page-size":99999,"inbound-quantity":3,"from-the-future":25,
		"i2cp-options":{"i2cp.leaseSetPrivKey":"secret"}},"extra":1})");
	auto s = Make (dir);
	CHECK (s.IsDHTEnabled () && s.GetTunnelOption ("inbound.quantity") == 3);
	CHECK (s.GetI2CPOptions ().empty ());
	CHECK (json::serialize (s.Get ()).find ("secret") == std::string::npos);
	// a newer version wrote more than we know, keep it
	CHECK (Set (s, R"({"inbound-quantity":4})"));
	auto stored = Obj (Read (File (dir)));
	CHECK (stored.at ("values").at ("from-the-future") == 25 && stored.at ("values").at ("inbound-quantity") == 4);
	CHECK (!s.Get ().at ("values").as_object ().contains ("from-the-future"));
}

static void FileNames ()
{
	CHECK (TorrentsSettings::GetFileName ("torrents") == "torrents.json");
	std::vector<std::string> names { "a_b", "a/b", "a\\b", "a b", "..", ".", "", "../../etc/passwd", "\xc3\xa4", std::string (300, 'x'), std::string (301, 'x') };
	std::set<std::string> files;
	for (const auto& it: names)
	{
		auto file = TorrentsSettings::GetFileName (it);
		CHECK (file.find_first_of ("/\\ ") == std::string::npos && file[0] != '.' && file.size () < 128);
		files.insert (file);
	}
	CHECK (files.size () == names.size ());
}

static void AddOpenTracker ()
{
	auto dir = NewDir ();
	auto s = Make (dir);
	CHECK (!s.AddOpenTracker ("http://example.com/announce") && !fs::exists (File (dir)));
	CHECK (s.AddOpenTracker ("http://new.i2p/announce"));
	CHECK (s.UseOpenTrackers () && s.GetTrackers ().size () == 6);
	CHECK (s.GetTrackers ().back ().open && s.GetTrackers ().back ().name == "new.i2p");
	CHECK (s.AddOpenTracker ("http://tracker2.postman.i2p/announce.php")); // was standard
	CHECK (s.GetTrackers ().size () == 6 && s.GetTrackers ()[0].open);
	CHECK (Make (dir).GetTrackers ().size () == 6);
	// switched off on purpose
	auto s2 = Make (NewDir ());
	CHECK (Set (s2, R"({"use-open-trackers":false})") && s2.AddOpenTracker ("http://new.i2p/announce"));
	CHECK (!s2.UseOpenTrackers () && s2.GetTrackers ().size () == 6);
}

// a tunnel which is not started
struct Tunnel
{
	boost::asio::io_context service;
	std::shared_ptr<i2p::client::ClientDestination> dest;
	std::shared_ptr<TorrentsSettings> settings;
	std::shared_ptr<TorrentsTunnel> tunnel;

	Tunnel (const fs::path& dir, TorrentsTunnelConfig config = {}):
		dest (std::make_shared<i2p::client::ClientDestination> (service, i2p::data::PrivateKeys::CreateRandomKeys (), false))
	{
		if (config.dataDir.empty ()) config.dataDir = (dir / "downloads").string ();
		settings = std::make_shared<TorrentsSettings> (dir, "torrents", config);
		tunnel = std::make_shared<TorrentsTunnel> ("torrents", dest, settings->GetDataDir (), config.trackers,
			settings->IsDHTEnabled (), "", true, settings);
	}

	void Set (std::string_view values)
	{
		CHECK (::Set (*settings, values));
		tunnel->ApplySettings ();
		service.restart ();
		service.poll ();
	}

	std::set<std::string> Common () const // announced for every torrent
	{
		std::set<std::string> urls;
		for (const auto& it: tunnel->m_Trackers)
			if (std::get<1>(it)) CHECK (urls.insert (std::get<0>(it).to_string ()).second);
		return urls;
	}
};
// known without address book
static const std::string A = std::string (52, 'a') + ".b32.i2p", B = std::string (51, 'b') + "a.b32.i2p";

static void TunnelTrackers ()
{
	TorrentsTunnelConfig config;
	config.trackers = "http://" + A + "/announce,udp://" + A + ",https://example.com/announce,http://unknown.i2p/announce";
	auto dir = NewDir ();
	Tunnel t (dir, config);
	TorrentsTunnel old ("old", t.dest, config.dataDir, config.trackers, false);
	CHECK (old.m_Trackers.size () == 1 && t.tunnel->m_Trackers.size () == 1);
	const std::set<std::string> initial { std::get<0>(old.m_Trackers[0]).to_string () };
	CHECK (t.Common () == initial);
	t.Set (R"({"page-size":20})"); // has nothing to do with trackers
	CHECK (t.Common () == initial && t.tunnel->m_Trackers.size () == 1);

	int own = t.tunnel->AddTracker ("http://" + B + "/announce", false); // from a torrent
	t.Set (R"({"use-open-trackers":false})");
	CHECK (t.Common ().empty () && t.tunnel->m_Trackers.size () == 2);
	t.Set (R"({"use-open-trackers":true})");
	CHECK (t.Common ().contains (*initial.begin ()));
	CHECK (t.tunnel->GetTrackerAnnounce (own) == "http://" + B + "/announce"); // IDs stay the same

	auto list = [](const std::vector<std::pair<std::string, std::string> >& trackers)
		{
			json::array a;
			for (const auto& [announce, type]: trackers)
				a.push_back (json::object {{ "name", "T" }, { "website", "" }, { "announce", announce }, { "type", type }});
			return json::serialize (json::object {{ "trackers", a }});
		};
	t.Set (list ({{ "http://" + B + ":81/new", "open" }, { "udp://" + A + ":7000/", "open" }, { "http://" + A + "/a", "open" }}));
	CHECK (t.Common () == (std::set<std::string> { "http://" + B + ":81/new", "udp://" + A + ":7000/" }));
	CHECK (t.tunnel->GetTrackerAnnounce (own) == "http://" + B + ":81/new");
	t.Set (list ({{ "http://" + B + ":81/new", "standard" }})); // and the other one deleted
	CHECK (t.Common ().empty ());
	size_t num = t.tunnel->GetNumTrackers ();
	t.Set (list ({{ "http://not.in.addressbook.i2p/announce", "open" }}));
	t.Set (R"({"use-open-trackers":true})");
	CHECK (t.tunnel->GetNumTrackers () == num + 1);
	// same after restart
	Tunnel t2 (dir, config);
	CHECK (t2.Common () == (std::set<std::string> { "http://not.in.addressbook.i2p/announce" }));
}

static void TunnelDHT ()
{
	Tunnel t (NewDir ());
	CHECK (t.tunnel->SupportsDHT ());
	t.Set (R"({"dht-enabled":false})");
	CHECK (!t.tunnel->SupportsDHT ());
}

static void TunnelNumbers ()
{
	Tunnel t (NewDir ());
	auto pool = t.dest->GetTunnelPool ();
	t.Set (R"({"inbound-quantity":2,"outbound-quantity":3,"inbound-length":1,"outbound-length":2})");
	CHECK (pool->GetNumInboundTunnels () == 2 && pool->GetNumOutboundTunnels () == 3);
	CHECK (pool->GetNumInboundHops () == 1 && pool->GetNumOutboundHops () == 2);
	CHECK (!t.tunnel->AreKeysShared ());
	t.dest->Acquire (); // another tunnel with the same keys
	CHECK (t.tunnel->AreKeysShared ());
	t.Set (R"({"inbound-quantity":4})");
	CHECK (pool->GetNumInboundTunnels () == 2);

	Tunnel t2 (NewDir ());
	auto pool2 = t2.dest->GetTunnelPool ();
	pool2->SetExplicitPeers ({ i2p::data::IdentHash () }); // one tunnel only
	t2.Set (R"({"page-size":20})"); // has nothing to do with tunnels
	CHECK (pool2->GetNumInboundTunnels () == 1 && pool2->GetNumInboundHops () == 1);
	t2.Set (R"({"inbound-length":2})");
	CHECK (pool2->GetNumInboundHops () == 2);
	t2.Set (R"({"inbound-length":null})");
	CHECK (pool2->GetNumInboundHops () == 3);
}

static std::string TorrentFileWith (std::string_view announce)
{
	auto str = [](std::string_view s) { return std::to_string (s.size ()) + ":" + std::string (s); };
	return "d" + str ("announce") + str (announce) + str ("info") + "d" + str ("length") + "i1e" + str ("name") + str ("a") +
		str ("piece length") + "i16384e" + str ("pieces") + str (std::string (20, 'x')) + "ee";
}


// real RPC server in front of a tunnel
struct RPC: public Tunnel
{
	TorrentsRPCServer server { "127.0.0.1", 0 };
	boost::asio::executor_work_guard<boost::asio::io_context::executor_type> work { service.get_executor () };
	std::thread thread;
	bool auth, web = true;
	unsigned int status = 0;
	std::string prefetch;

	RPC (const fs::path& dir, bool auth_, TorrentsTunnelConfig config = {}): Tunnel (dir, config), auth (auth_)
	{
		settings->SetActive ();
		server.AddTunnel ("", tunnel, auth, "u", "p");
		server.Start ();
		thread = std::thread ([this]() { service.run (); });
	}
	~RPC ()
	{
		server.Stop ();
		service.stop ();
		thread.join ();
	}

	json::object Call (std::string_view method, std::string_view arguments = "{}")
	{
		namespace http = boost::beast::http;
		boost::asio::io_context ioc;
		boost::asio::ip::tcp::socket socket (ioc);
		socket.connect (server.GetAcceptor ().local_endpoint ());
		http::request<http::string_body> req (http::verb::post, "/rpc", 11);
		req.set (http::field::host, "127.0.0.1");
		req.set (http::field::content_type, "application/json");
		if (web) req.set ("X-Requested-With", "i2pd-web");
		if (auth) req.set (http::field::authorization, "Basic dTpw");
		req.body () = "{\"method\":\"" + std::string (method) + "\",\"arguments\":" + std::string (arguments) + "}";
		req.prepare_payload ();
		http::write (socket, req);
		boost::beast::flat_buffer buf;
		http::response<http::string_body> res;
		http::read (socket, buf, res);
		status = res.result_int ();
		prefetch = res["X-DNS-Prefetch-Control"];
		boost::system::error_code ec;
		auto response = json::parse (res.body (), ec);
		return ec ? json::object {} : response.as_object ();
	}
	bool Ok (std::string_view method, std::string_view arguments = "{}")
	{
		auto response = Call (method, arguments);
		return status == 200 && response.at ("result") == "success";
	}
	std::string ErrorField (std::string_view arguments)
	{
		auto response = Call ("i2pd-settings-set", arguments);
		if (response.at ("result") != "invalid settings") return "none";
		const auto& errors = response.at ("arguments").at ("errors").as_object ();
		return errors.size () == 1 ? std::string (errors.begin ()->key ()) : "several";
	}
};

static void OwnTracker ()
{
	RPC rpc (NewDir (), true);
	auto& tunnel = *rpc.tunnel;
	auto inService = [&rpc](auto f) { return boost::asio::post (rpc.service, boost::asio::use_future (f)).get (); };
	int own = tunnel.AddTracker ("udp://" + A + ":6969/", false), other = tunnel.AddTracker ("udp://" + B + ":6969/", true);
	inService ([&]()
		{
			for (auto& it: tunnel.m_Trackers)
				std::get<3>(it) = std::numeric_limits<uint64_t>::max (); // connection is pending, nothing is sent
		});
	auto torrent = tunnel.AddTorrent (TorrentFileWith ("udp://" + A + ":6969/")).torrent;
	CHECK (torrent && torrent->GetAnnounceTrackerID () == own);
	auto request = [&](int id) { return inService ([&, id]() { return tunnel.RequestTracker (id, torrent, eTrackerAnnounceEventNone); }); };
	auto numTrackers = [&rpc]()
		{
			auto torrents = rpc.Call ("torrent-get", R"({"fields":["trackers","trackerStats"]})").at ("arguments").at ("torrents").as_array ();
			auto num = torrents.at (0).at ("trackers").as_array ().size ();
			CHECK (torrents.at (0).at ("trackerStats").as_array ().size () == num);
			return num;
		};
	// the list of trackers has another name for the same address
	inService ([&]() { std::get<0>(tunnel.m_Trackers[own]) = i2p::http::URL ("udp://same.i2p:6969/"); });
	CHECK (request (own) && request (other));

	// open tracker is switched off after it was used
	inService ([&]()
		{
			torrent->SetNextTrackerRequestTime (own, 1);
			torrent->SetNextTrackerRequestTime (other, 1);
		});
	CHECK (numTrackers () == 2);
	inService ([&]() { std::get<1>(tunnel.m_Trackers[other]) = false; });
	CHECK (request (own) && !request (other));
	inService ([&]() { torrent->SetStopped (false); tunnel.HandleTrackerRequestsCheckTimer ({}); });
	CHECK (torrent->GetTrackerError (other).empty ());
	CHECK (numTrackers () == 1);
	auto isPrivate = [&rpc]()
		{
			return rpc.Call ("torrent-get", R"({"fields":["isPrivate"]})").at ("arguments").at ("torrents").as_array ().at (0).at ("isPrivate").as_bool ();
		};
	CHECK (!isPrivate ());
	torrent->m_IsPrivate = true;
	CHECK (isPrivate ());
}

static void PrivateTracker ()
{
	auto dir = NewDir ();
	Tunnel t (dir);
	auto list = [](std::string_view type)
		{
			json::array trackers;
			for (auto [host, t]: { std::pair { A, type }, std::pair { B, std::string_view ("open") } })
				trackers.push_back (json::object {{ "name", "T" }, { "website", "" }, { "announce", "http://" + host + "/announce" }, { "type", t }});
			return json::serialize (json::object {{ "use-open-trackers", true }, { "trackers", trackers }});
		};
	t.Set (list ("private"));
	CHECK (Make (dir).GetTrackers ()[0].isPrivate && !Make (dir).GetTrackers ()[0].open && !Make (dir).GetTrackers ()[1].isPrivate);
	CHECK (t.settings->Get ().at ("values").at ("trackers").at (0).at ("type") == "private");
	CHECK (t.Common () == (std::set<std::string> { "http://" + B + "/announce" }));
	auto torrent = t.tunnel->AddTorrent (TorrentFileWith ("http://" + A + "/announce")).torrent;
	auto used = [&]()
		{
			std::string ids;
			for (size_t i = 0; i < t.tunnel->GetNumTrackers (); i++)
				if (t.tunnel->IsTrackerUsed (i, *torrent)) ids += t.tunnel->GetTrackerAnnounce (i) + " ";
			return ids;
		};
	CHECK (t.tunnel->IsPrivate (*torrent) && !torrent->IsPrivate ());
	CHECK (used () == "http://" + A + "/announce ");
	CHECK (!t.settings->AddOpenTracker ("http://" + A + "/announce")); // stays private
	CHECK (!t.settings->AddOpenTracker ("http://" + A + "/other?x=1") && !t.settings->AddOpenTracker ("udp://" + A + ":6969/")); // it's the same one
	t.Set (list ("standard"));
	CHECK (!t.tunnel->IsPrivate (*torrent) && used ().size () > 2*A.size ());
	torrent->m_IsPrivate = true;
	CHECK (t.tunnel->IsPrivate (*torrent) && used () == "http://" + A + "/announce ");
	// names are the same in upper case
	Tunnel other (NewDir ());
	other.Set (Tracker ("http://tracker.i2p/a", "", "T", "private"));
	auto upper = other.tunnel->AddTorrent (TorrentFileWith ("http://Tracker.I2P/a")).torrent;
	CHECK (upper && other.tunnel->IsPrivate (*upper));
	CHECK (other.tunnel->AddTracker ("http://tracker.i2p/a", false) == other.tunnel->AddTracker ("http://Tracker.i2p/a", false));
	int id = other.tunnel->AddTracker ("http://tracker.i2p/a", false);
	upper->SetAnnounceTrackerID (-1);
	CHECK (other.tunnel->IsOwnTracker (id, *upper));
}

static void RPCSettings ()
{
	auto dir = NewDir ();
	fs::create_directories (dir / "other");
	auto other = json::serialize (json::object {{ "data-directory", (dir / "other").string () }});
	{
		RPC rpc (dir, true);
		auto args = rpc.Call ("i2pd-settings-get").at ("arguments").as_object ();
		CHECK (args.at ("values").at ("inbound-quantity") == 5 && args.at ("read-only").as_object ().empty ());
		CHECK (rpc.Ok ("i2pd-settings-set", R"({"inbound-quantity":3,"dht-enabled":false})"));
		CHECK (rpc.dest->GetTunnelPool ()->GetNumInboundTunnels () == 3); // applied, not only stored
		CHECK (rpc.Call ("session-get").at ("arguments").at ("dht-enabled") == false);
		CHECK (rpc.ErrorField (R"({"page-size":1,"inbound-quantity":4})") == "page-size");
		CHECK (rpc.settings->GetTunnelOption ("inbound.quantity") == 3);
		rpc.web = false; // signed in, but not from web UI
		CHECK (rpc.Ok ("i2pd-settings-set", other));
		CHECK (rpc.Call ("i2pd-settings-get").at ("arguments").at ("restart-required") == json::array ({ "data-directory" }));
		CHECK (rpc.Call ("session-get").at ("arguments").at ("download-dir") .as_string () == (dir / "downloads").string ()); // still in use
		rpc.auth = false;
		rpc.Call ("i2pd-settings-get");
		CHECK (rpc.status == 401);
	}
	{
		RPC rpc (NewDir (), false);
		rpc.web = false;
		auto result = rpc.Call ("i2pd-settings-set", R"({"page-size":20})");
		CHECK (result.at ("result") != "success" && rpc.settings->Get ().at ("values").at ("page-size") == 50);
		CHECK (rpc.Ok ("i2pd-settings-get"));
		rpc.web = true;
		CHECK (rpc.Ok ("i2pd-settings-set", R"({"page-size":20})"));
		CHECK (rpc.ErrorField (other) == "data-directory");
		CHECK (rpc.Call ("i2pd-settings-get").at ("arguments").at ("read-only").as_object ().contains ("data-directory"));
		rpc.dest->Acquire ();
		for (const char * it: { "inbound-quantity", "outbound-quantity", "inbound-length", "outbound-length" })
		{
			CHECK (rpc.Call ("i2pd-settings-get").at ("arguments").at ("read-only").as_object ().contains (it));
			CHECK (rpc.ErrorField (json::serialize (json::object {{ it, 2 }})) == it);
		}
		CHECK (rpc.ErrorField (R"({"i2cp-options":{}})") == "i2cp-options");
		CHECK (rpc.Ok ("i2pd-settings-set", R"({"page-size":30})"));
	}
}

// everybody who can connect could make us visible otherwise
static void RPCWithoutPassword ()
{
	TorrentsTunnelConfig config;
	config.dht = true;
	RPC rpc (NewDir (), false, config);
	auto readOnly = rpc.Call ("i2pd-settings-get").at ("arguments").at ("read-only").as_object ();
	CHECK (rpc.prefetch == "off");
	auto before = rpc.settings->Get ().at ("values");
	const std::vector<std::pair<std::string, std::string> > locked
	{
		{ "data-directory", "\"/tmp\"" }, { "files-readable", "true" }, { "dht-enabled", "false" }, { "use-open-trackers", "true" }, { "trackers", "[]" },
		{ "inbound-length", "1" }, { "outbound-length", "1" }, { "inbound-quantity", "1" }, { "outbound-quantity", "1" }, { "i2cp-options", "{}" }
	};
	for (const auto& [key, value]: locked)
	{
		CHECK (readOnly.contains (key) && std::string (readOnly.at (key).as_string ()).find ("rpcauth") != std::string::npos);
		CHECK (rpc.ErrorField ("{\"" + key + "\":" + value + "}") == key);
		CHECK (rpc.ErrorField ("{\"" + key + "\":null}") == key);
	}
	CHECK (readOnly.size () == locked.size ());
	// the same through Transmission's methods
	CHECK (!rpc.Ok ("session-set", R"({"dht-enabled":false,"speed-limit-up-enabled":true})"));
	CHECK (rpc.Ok ("session-set", R"({"dht-enabled":true})")); // nothing changes
	CHECK (!rpc.Ok ("torrent-set", R"({"ids":[1],"trackerAdd":["http://)" + A + R"(/announce"]})"));
	CHECK (rpc.Ok ("torrent-set", R"({"ids":[1],"trackerAdd":[]})"));
	CHECK (rpc.Common ().empty ());
	CHECK (rpc.settings->Get ().at ("values") == before);
	CHECK (rpc.Ok ("session-set", R"({"speed-limit-up":50,"speed-limit-up-enabled":true})"));
	CHECK (rpc.Ok ("i2pd-settings-set", R"({"theme":"dark","startup-delay":1,"auto-start":false})"));
}

// what is in a magnet link comes from other programs, web pages and mails
static void MagnetLinks ()
{
	RPC rpc (NewDir (), true);
	const std::string hash (40, 'A'), tracker = "http://" + A + "/a";
	// adds a link, returns name and announce, and removes it
	auto add = [&rpc](std::string_view link) -> std::string
		{
			if (!rpc.Ok ("torrent-add", json::serialize (json::object {{ "filename", link }}))) return "refused";
			auto torrents = rpc.tunnel->GetTorrents ();
			if (torrents.size () != 1) return "none";
			auto s = std::string (torrents.front ()->GetName ()) + " " + std::string (torrents.front ()->GetAnnounce ());
			CHECK (rpc.Ok ("torrent-remove", R"({"ids":[1]})"));
			return s;
		};
	const std::string xt = "magnet:?xt=urn:btih:" + std::string (40, 'a'), all = "My file " + tracker;
	// spaces in the name
	CHECK (add (xt + "&dn=My file&tr=" + tracker) == all);
	CHECK (add (xt + "&dn=My%20file&tr=" + tracker) == all);
	CHECK (add (xt + "&dn=My+file&tr=" + tracker) == all);
	CHECK (add (xt + "&dn=1%2B1+is%2b2&tr=" + tracker) == "1+1 is+2 " + tracker);
	CHECK (add (xt + "&tr=" + tracker + "+b") == hash + " " + tracker + "+b"); // only in the name
	// copied from the source of a web page
	CHECK (add (xt + "&amp;dn=My%20file&amp;tr=" + tracker) == all);
	CHECK (add (xt + "&amp;tr=" + tracker + "&dn=Tom&amp;Jerry") == "Tom&Jerry " + tracker);
	// & in a name which isn't encoded
	CHECK (add (xt + "&dn=Tom & Jerry&tr=" + tracker) == "Tom & Jerry " + tracker);
	CHECK (add (xt + "&dn=A & B && C&") == "A & B && C ");
	CHECK (add (xt + "&dn=a%26b&junk&tr=" + tracker + "&junk") == "a&b&junk " + tracker);
	CHECK (add ("MAGNET:?XT=URN:BTIH:" + hash + "&AMP;DN=My%20file") == "My file ");
	// not encoded at all
	CHECK (add (xt + "&dn=Sale 50%") == "Sale 50% ");
	CHECK (add (xt + "&dn=50%a test") == "50%a test ");
	// upper case, e.g. from QR codes
	CHECK (add ("MAGNET:?XT=URN:BTIH:" + hash + "&DN=My%20file&TR=" + tracker) == all);
	// no usable name
	for (std::string_view dn: { "", "&dn=", "&dn=.", "&dn=..", "&dn=a%0Ab", "&dn=+", "&dn=%20%20" })
		CHECK (add (xt + std::string (dn)) == hash + " ");
	// a tracker of the normal internet doesn't replace one of I2P
	const std::string clearnet = "udp://tracker.example.com:1337/announce";
	CHECK (add (xt + "&tr=" + tracker + "&tr=" + clearnet) == hash + " " + tracker);
	CHECK (add (xt + "&tr=" + clearnet + "&tr=" + tracker) == hash + " " + tracker);
	CHECK (add (xt + "&tr=" + tracker + "&tr=http://" + B + "/a") == hash + " " + tracker);
	CHECK (add (xt + "&tr=" + clearnet) == hash + " " + clearnet);
	// line breaks and spaces would get into the request to the tracker
	for (std::string_view bad: { "/x%20HTTP/1.1%0d%0aHost:%20b.i2p", "/x%0a", "/x%0Djunk", "/a b", "/%7f" })
	{
		CHECK (add (xt + "&tr=http://" + B + std::string (bad)) == hash + " ");
		CHECK (add (xt + "&tr=http://" + B + std::string (bad) + "&tr=" + tracker) == hash + " " + tracker);
	}
	CHECK (rpc.tunnel->AddTracker ("http://" + B + "/x\r\nHost: b.i2p", false) < 0);
	Torrent torrent ("d8:announce22:http://b.i2p/a\r\nX: 1 y4:infod4:name1:aee");
	CHECK (torrent.GetAnnounce ().empty ());
	Torrent good ("d8:announce14:http://b.i2p/a4:infod4:name1:aee");
	CHECK (good.GetAnnounce () == "http://b.i2p/a");
	CHECK (add ("magnet:?dn=My file") == "refused" && add ("magnet:") == "refused" && add ("") == "refused");
}

// strict clients can't read the whole list if there is a byte which isn't UTF-8
static void InvalidUTF8 ()
{
	RPC rpc (NewDir (), true);
	auto name = [&rpc](std::string_view dn) -> std::string
		{
			CHECK (rpc.Ok ("torrent-add", json::serialize (json::object {{ "filename", "magnet:?xt=urn:btih:" + std::string (40, 'a') + "&dn=" + std::string (dn) }})));
			auto response = rpc.Call ("torrent-get", R"({"fields":["name"]})"); // checks UTF-8
			CHECK (rpc.Ok ("torrent-remove", R"({"ids":[1]})"));
			if (!response.contains ("arguments")) return "unreadable";
			return std::string (response.at ("arguments").at ("torrents").as_array ().at (0).at ("name").as_string ());
		};
	const std::string bad = "\xef\xbf\xbd"; // U+FFFD
	CHECK (name ("%FF") == bad);
	CHECK (name ("a%FFb%C3") == "a" + bad + "b" + bad);
	CHECK (name ("%C3%A4%E2%82%AC%F0%9F%98%80") == "\xc3\xa4\xe2\x82\xac\xf0\x9f\x98\x80"); // valid with 2, 3 and 4 bytes
	CHECK (name ("%C0%AFx") == bad + bad + "x"); // overlong
	CHECK (name ("%ED%A0%80x") == bad + bad + bad + "x"); // surrogate
	CHECK (name ("%F4%90%80%80x") == bad + bad + bad + bad + "x"); // above U+10FFFF
	CHECK (name ("%E2%82x") == bad + bad + "x"); // incomplete
}

// "Copy magnet" gives a link which can be added again
static void MagnetLinkIsCopied ()
{
	RPC rpc (NewDir (), true);
	const std::string hash (40, 'A');
	auto copy = [&rpc](std::string_view name, std::string_view announce) -> std::string
		{
			Torrent::InfoHash infoHash; infoHash.fill (0xaa);
			rpc.tunnel->AddMagnet (infoHash, name, announce, true);
			auto response = rpc.Call ("torrent-get", R"({"fields":["magnetLink"]})");
			CHECK (response.at ("result") == "success"); // one torrent can't hide the others
			std::string link (response.at ("arguments").at ("torrents").as_array ().at (0).at ("magnetLink").as_string ());
			CHECK (rpc.Ok ("torrent-remove", R"({"ids":[1]})"));
			CHECK (rpc.Ok ("torrent-add", json::serialize (json::object {{ "filename", link }})));
			auto torrent = rpc.tunnel->GetTorrents ().front ();
			CHECK (torrent->GetName () == name && torrent->GetAnnounce () == announce);
			CHECK (rpc.Ok ("torrent-remove", R"({"ids":[1]})"));
			return link;
		};
	const std::string xt = "magnet:?xt=urn:btih:" + hash, tracker = "http://" + A + "/a";
	CHECK (copy ("My file", "") == xt + "&dn=My%20file");
	CHECK (copy ("1+1 & 100% \xc3\xa4", "") == xt + "&dn=1%2B1%20%26%20100%25%20%C3%A4");
	copy ("a", tracker);
	copy ("a", tracker + "?x=1&y=%20+z");
	copy ("a", tracker + "%zz"); // not a valid URL
	copy ("a", "http://[");
}

static void RPCTransmission ()
{
	auto dir = NewDir ();
	RPC rpc (dir, true);
	rpc.web = false;
	CHECK (rpc.Ok ("session-set", R"({"dht-enabled":false,"download-dir":"/tmp"})"));
	CHECK (!Make (dir).IsDHTEnabled () && !Make (dir).IsDataDirChanged ());
	CHECK (rpc.Ok ("torrent-set", R"({"ids":[1],"trackerAdd":["http://)" + A + R"(/announce"]})"));
	CHECK (rpc.Common () == (std::set<std::string> { "http://" + A + "/announce" }));
	CHECK (Make (dir).UseOpenTrackers () && Make (dir).GetTrackers ().size () == 6);
	CHECK (!rpc.Ok ("torrent-set", R"({"trackerAdd":["http://example.com/announce"]})"));
	// speed limits
	auto limits = [&rpc]()
		{
			auto s = rpc.Call ("session-get").at ("arguments").as_object ();
			std::string all;
			for (auto it: { "speed-limit-up-enabled", "speed-limit-up", "speed-limit-down-enabled", "speed-limit-down" })
				all += json::serialize (s.at (it)) + " ";
			return all;
		};
	CHECK (limits () == "false 100 false 100 ");
	CHECK (rpc.Ok ("session-set", R"({"speed-limit-up":50})")); // still off
	CHECK (limits () == "false 50 false 100 " && !Make (dir).GetNumber ("up-limit"));
	CHECK (rpc.Ok ("session-set", R"({"speed-limit-up-enabled":true,"speed-limit-down-enabled":true,"speed-limit-down":3})"));
	CHECK (limits () == "true 50 true 10 "); // not less than possible
	CHECK (Make (dir).GetNumber ("up-limit") == 50 && Make (dir).GetNumber ("down-limit") == 10);
	boost::asio::post (rpc.service, boost::asio::use_future ([&rpc]() { CHECK (rpc.tunnel->GetLimits ()->m_Up.limiter.m_Rate == 50000); })).get ();
	CHECK (rpc.Ok ("session-set", R"({"speed-limit-up-enabled":false,"speed-limit-down":20})"));
	CHECK (limits () == "false 50 true 20 " && !Make (dir).GetNumber ("up-limit"));
}

static void MissingDataDirectory ()
{
	auto dir = NewDir ();
	fs::create_directories (dir / "disk");
	{
		auto s = Make (dir);
		CHECK (Set (s, json::serialize (json::object {{ "data-directory", (dir / "disk").string () }})));
	}
	fs::remove (dir / "disk"); // not mounted
	RPC rpc (dir, true);
	auto start = [&rpc]()
		{
			boost::asio::post (rpc.service, boost::asio::use_future ([&rpc]() { rpc.tunnel->Start (); })).get ();
		};
	start ();
	CHECK (rpc.Call ("torrent-get", R"({"fields":["id"]})").at ("arguments").at ("torrents").as_array ().empty ());
	CHECK (rpc.Call ("i2pd-settings-get").at ("arguments").at ("problems").as_array ().size () == 1);
	auto result = rpc.Call ("torrent-add", R"({"filename":"0123456789012345678901234567890123456789"})");
	CHECK (result.at ("result") != "success" && rpc.tunnel->GetTorrents ().empty ());
	CHECK (!fs::exists (dir / "disk"));
	boost::asio::post (rpc.service, boost::asio::use_future ([&rpc]() { rpc.tunnel->Stop (); })).get ();
	rpc.dest->Stop (); // like ClientContext
}

// length is changed while a tunnel without hops is created
static void LengthChangedMeanwhile ()
{
	struct: public i2p::tunnel::ITunnelPeerSelector
	{
		bool SelectPeers (i2p::tunnel::Path&, int, bool) override { return true; } // the old length was 0
	} selector;
	Tunnel t (NewDir ());
	auto pool = t.dest->GetTunnelPool ();
	pool->SetCustomPeerSelector (&selector);
	CHECK (pool->GetNumInboundHops () > 0 && pool->GetNumOutboundHops () > 0);
	i2p::context.m_Keys = i2p::data::PrivateKeys::CreateRandomKeys (); // end of tunnels without hops
	pool->CreateInboundTunnel (0);
	CHECK (pool->GetInboundTunnels (5).size () == 1 && !pool->GetInboundTunnels (5)[0]->GetNumHops ());
	pool->CreateOutboundTunnel (0);
	auto outbound = pool->GetNextOutboundTunnel ();
	CHECK (outbound && !outbound->GetNumHops ());
	pool->UnsetCustomPeerSelector ();
	pool->DetachTunnels ();
}

// DHT is switched off while its expired timer waits for the thread. -fsanitize=address finds access to deleted DHT
static void ExpiredTimerOfDHT ()
{
	Tunnel t (NewDir ());
	boost::asio::steady_timer first (t.service);
	first.expires_after (std::chrono::seconds (DHT_QUERY_EXPIRATION_CHECK_INTERVAL - 1));
	first.async_wait ([&t](const boost::system::error_code&)
		{
			t.tunnel->m_DHT->Stop ();
			t.tunnel->m_DHT = nullptr;
		});
	t.tunnel->m_DHT->Start ();
	std::this_thread::sleep_for (std::chrono::milliseconds (DHT_QUERY_EXPIRATION_CHECK_INTERVAL*1000 + 200));
	t.service.poll ();
	CHECK (!t.tunnel->SupportsDHT ());
}

static void StopWhileDHTIsSwitched (int count)
{
	auto dir = NewDir ();
	RPC rpc (dir, true);
	boost::asio::post (rpc.service, boost::asio::use_future ([&rpc]() { rpc.tunnel->Start (); })).get ();
	for (int i = 0; i < count; i++) // odd: the last one switches off
		CHECK (rpc.Ok ("i2pd-settings-set", json::serialize (json::object {{ "dht-enabled", bool (i & 1) }})));
	rpc.server.Stop ();
	auto ts = std::chrono::steady_clock::now ();
	rpc.tunnel->Stop (); // from another thread, like ClientContext
	CHECK (std::chrono::steady_clock::now () - ts < std::chrono::seconds (3));
	rpc.tunnel->StartDHT (); // too late
	boost::asio::post (rpc.service, boost::asio::use_future ([&rpc]() { CHECK (!rpc.tunnel->SupportsDHT ()); })).get ();
	rpc.dest->Stop ();
}

// i2pd with a torrents tunnel from start to stop
struct Running: public RPC
{
	Running (const fs::path& dir): RPC (dir, true)
	{
		InService ([this]() { tunnel->Start (); });
		Sync ();
	}
	~Running ()
	{
		InService ([this]() { tunnel->Stop (); });
		dest->Stop ();
	}
	void InService (std::function<void ()> f) { boost::asio::post (service, boost::asio::use_future (std::move (f))).get (); }
	void Sync ()
	{
		for (int i = 0; i < 3; i++) // one posts to the other
		{
			InService ([]() {});
			boost::asio::post (tunnel->GetDiskIOService (), boost::asio::use_future ([]() {})).get ();
		}
	}
	static std::string Info (const std::string& name, char piece, bool isFolder = false)
	{
		return std::string ("d") + (isFolder ? "5:filesld6:lengthi16384e4:pathl1:feee" : "6:lengthi16384e") + "4:name" + std::to_string (name.size ()) + ":" + name +
			"12:piece lengthi16384e6:pieces20:" + std::string (20, piece) + "e";
	}
	json::object AddInfo (const std::string& info, std::string_view more = "")
	{
		std::string content = "d4:info" + info + "e", base64 (4*content.size (), 0);
		base64.resize (boost::beast::detail::base64::encode (base64.data (), content.data (), content.size ()));
		auto response = Call ("torrent-add", "{\"metainfo\":\"" + base64 + "\"" + std::string (more) + "}");
		CHECK (response.at ("result") == "success");
		Sync ();
		return response.at ("arguments").as_object ();
	}
	int Add (const std::string& name, std::string_view more = "")
	{
		return AddInfo (Info (name, name[0]), more).at ("torrent-added").at ("id").as_int64 ();
	}
	std::shared_ptr<Torrent> Find (const std::string& name, char piece)
	{
		for (const auto& it: tunnel->GetTorrents ())
			if (it->GetName () == name && std::string ((const char *)it->GetInfo ().data (), it->GetInfo ().size ()).find (std::string (20, piece)) != std::string::npos)
				return it;
		return nullptr;
	}
	std::string PathOf (const std::string& name, char piece) // in the data directory
	{
		auto torrent = Find (name, piece);
		if (!torrent) return "not found";
		return torrent->GetFullPath ().lexically_relative (tunnel->GetTorrentsDir ()).string ();
	}
	void Remove (const std::string& name, char piece, bool withFiles)
	{
		CHECK (Ok ("torrent-remove", "{\"ids\":[" + std::to_string (tunnel->FindTorrentID (Find (name, piece))) +
			"],\"delete-local-data\":" + (withFiles ? "true" : "false") + "}"));
		Sync ();
	}
	void Do (std::string_view method, const std::string& name)
	{
		for (const auto& it: tunnel->GetTorrents ())
			if (it->GetName () == name)
				CHECK (Ok (method, "{\"ids\":[" + std::to_string (tunnel->FindTorrentID (it)) + "]}"));
		Sync ();
	}
	std::string Active () // names of torrents which run
	{
		std::set<std::string> names;
		for (const auto& it: tunnel->GetTorrents ())
			if (!it->IsStopped ()) names.emplace (it->GetName ());
		std::string all;
		for (const auto& it: names) all += it;
		return all;
	}
};

// torrents never share files, whatever their names are
static void SameNames ()
{
	auto dir = NewDir (), data = dir / "downloads";
	auto create = [&](const std::string& name) { fs::create_directories ((data / name).parent_path ()); std::ofstream (data / name) << "data"; };
	std::string b, f;
	{
		Running r (dir);
		r.AddInfo (r.Info ("movie.mkv", 'a'));
		r.AddInfo (r.Info ("movie.mkv", 'b'));
		r.AddInfo (r.Info ("season 1.2", 'e', true));
		r.AddInfo (r.Info ("season 1.2", 'f', true));
		CHECK (r.PathOf ("movie.mkv", 'a') == "movie.mkv" && r.PathOf ("season 1.2", 'e') == "season 1.2");
		b = r.PathOf ("movie.mkv", 'b'); f = r.PathOf ("season 1.2", 'f');
		CHECK (b == "movie [" + r.Find ("movie.mkv", 'b')->GetInfoHash ().ToHexString ().substr (0, 16) + "].mkv");
		CHECK (f == "season 1.2 [" + r.Find ("season 1.2", 'f')->GetInfoHash ().ToHexString ().substr (0, 16) + "]");
		CHECK (r.Find ("season 1.2", 'f')->GetFiles ().front ()->GetFullFilePath () == data / f / "f");
		CHECK (r.Find ("movie.mkv", 'b')->GetFiles ().front ()->GetFullFilePath () == data / b);
		create ("movie.mkv.part"); create (b + ".part"); create ("season 1.2/f.part"); create (f + "/f.part");
	}
	{
		Running r (dir); // the same after restart
		CHECK (r.tunnel->GetTorrents ().size () == 4);
		CHECK (r.PathOf ("movie.mkv", 'a') == "movie.mkv" && r.PathOf ("movie.mkv", 'b') == b);
		CHECK (r.PathOf ("season 1.2", 'e') == "season 1.2" && r.PathOf ("season 1.2", 'f') == f);
		r.Remove ("movie.mkv", 'b', true);
		CHECK (fs::exists (data / "movie.mkv.part") && fs::exists (data / "movie.mkv.torrent"));
		CHECK (!fs::exists (data / (b + ".part")) && !fs::exists (data / (b + ".torrent")));
		r.Remove ("season 1.2", 'e', true);
		CHECK (!fs::exists (data / "season 1.2") && fs::exists (data / f / "f.part"));
	}
	{
		Running r (dir); // stays there, also if the name is free now
		CHECK (r.tunnel->GetTorrents ().size () == 2 && r.PathOf ("season 1.2", 'f') == f);
	}
}

// the name of a magnet link's torrent comes from its peers
static void SameNameOfMagnet ()
{
	Running r (NewDir ());
	r.AddInfo (r.Info ("m", 'a'));
	auto info = r.Info ("m", 'b');
	Torrent::InfoHash infoHash;
	SHA1 ((const uint8_t *)info.data (), info.size (), infoHash.data ());
	auto torrent = r.tunnel->AddInfoHash (infoHash).torrent;
	r.Sync ();
	r.InService ([&]()
		{
			torrent->m_Info.assign (info.begin (), info.end ());
			r.tunnel->UpdateTorrentInfo (torrent);
		});
	r.Sync ();
	CHECK (r.PathOf ("m", 'a') == "m" && r.PathOf ("m", 'b') == "m [" + infoHash.ToHexString ().substr (0, 16) + "]");
	CHECK (fs::exists (r.tunnel->GetTorrentsDir () / "m.torrent") && fs::exists (r.tunnel->GetTorrentsDir () / (r.PathOf ("m", 'b') + ".torrent")));
}

// i2pd's own files are next to the content
static void NamesOfOwnFiles ()
{
	auto dir = NewDir (), data = dir / "downloads";
	{
		Running r (dir);
		for (std::string name: { "x.torrent", "x.TORRENT", "x.magnet", "x.resume", "x.part" })
		{
			r.AddInfo (r.Info (name, 'a'));
			auto hash = r.Find (name, 'a')->GetInfoHash ().ToHexString ().substr (0, 16);
			CHECK (r.PathOf (name, 'a') == name + " [" + hash + "]");
			std::ofstream (data / r.PathOf (name, 'a')) << "d4:info" + r.Info ("evil", 'e') + "e";
		}
		r.AddInfo (r.Info ("x", 'a'));
		CHECK (r.PathOf ("x", 'a') == "x");
		// name which another one could get
		r.AddInfo (r.Info ("x [0123456789ABCDEF].mkv", 'a'));
		CHECK (r.PathOf ("x [0123456789ABCDEF].mkv", 'a').size () == 43);
		// too long with the hash
		std::string name (240, 'l');
		r.AddInfo (r.Info (name, 'a')); r.AddInfo (r.Info (name, 'b'));
		CHECK (r.PathOf (name, 'a') == name && r.PathOf (name, 'b') == r.Find (name, 'b')->GetInfoHash ().ToHexString ());
	}
	{
		Running r (dir);
		CHECK (r.PathOf (std::string (240, 'l'), 'b').size () == 40);
		CHECK (r.tunnel->GetTorrents ().size () == 9 && !r.Find ("evil", 'e'));
	}
	// from earlier versions
	auto dir1 = NewDir (); data = dir1 / "downloads";
	auto content = "d4:info" + Running::Info ("evil", 'e') + "e";
	auto length = std::to_string (content.size ());
	std::ofstream (data / "y.torrent") << content;
	std::ofstream (data / "y.torrent.torrent") << "d4:infod6:lengthi" + length + "e4:name9:y.torrent12:piece lengthi16384e6:pieces20:" + std::string (20, 'y') + "ee";
	{
		Running r (dir1);
		CHECK (r.tunnel->GetTorrents ().size () == 1 && r.PathOf ("y.torrent", 'y') == "y.torrent"); // its data is there
		r.AddInfo (r.Info ("y", 'z'));
		CHECK (r.PathOf ("y", 'z').starts_with ("y ["));
		CHECK (Read (data / "y.torrent") == content);
	}
}

// put there by hand, with any name
static void SameNamesInDataDirectory ()
{
	auto dir = NewDir (), data = dir / "downloads";
	for (char it: { 'a', 'b', 'c' })
		std::ofstream (data / (std::string (1, it) + ".torrent")) << "d4:info" + Running::Info ("c", it) + "e";
	std::string a;
	{
		Running r (dir);
		CHECK (r.tunnel->GetTorrents ().size () == 3 && r.PathOf ("c", 'c') == "c"); // its file is named like that
		a = r.PathOf ("c", 'a');
		CHECK (a.starts_with ("c [") && r.PathOf ("c", 'b').starts_with ("c [") && r.PathOf ("c", 'b') != a);
		r.Remove ("c", 'c', false);
		r.Remove ("c", 'b', false);
	}
	Running r (dir);
	CHECK (r.tunnel->GetTorrents ().size () == 1 && r.PathOf ("c", 'a') == a);
}

// names on disk are safe there as well, and removed ones don't come back
static void FilesPutByHand ()
{
	auto dir = NewDir (), data = dir / "downloads";
	auto put = [&](const std::string& file, const std::string& name, char piece)
		{ std::ofstream (data / file) << "d4:info" + Running::Info (name, piece) + "e"; };
	// from earlier versions, together with its content
	auto content = "d4:info" + Running::Info ("evil", 'e') + "e";
	std::ofstream (data / "x.torrent") << content;
	std::ofstream (data / "x.torrent.torrent") << "d4:infod6:lengthi" + std::to_string (content.size ()) + "e4:name9:x.torrent12:piece lengthi16384e6:pieces20:" + std::string (20, 'x') + "ee";
	put ("1.torrent", "evil.torrent", 'a');
	put ("2.torrent", "movie [0123456789ABCDEF].mkv", 'a');
	put ("3.torrent", "x", 'a');
	put ("4.torrent", "free", 'a');
	put ("5.torrent", "damaged", 'a');
	std::ofstream (data / "damaged.torrent") << "d4:inf";
	{
		Running r (dir);
		CHECK (r.tunnel->GetTorrents ().size () == 6);
		CHECK (r.PathOf ("damaged", 'a').starts_with ("damaged [") && !fs::exists (data / "5.torrent"));
		r.Remove ("damaged", 'a', false);
		CHECK (Read (data / "damaged.torrent") == "d4:inf");
		CHECK (r.PathOf ("evil.torrent", 'a').starts_with ("evil.torrent ["));
		CHECK (r.PathOf ("movie [0123456789ABCDEF].mkv", 'a').starts_with ("movie [0123456789ABCDEF] ["));
		CHECK (r.PathOf ("x.torrent", 'x') == "x.torrent" && r.PathOf ("x", 'a').starts_with ("x ["));
		CHECK (r.PathOf ("free", 'a') == "free" && fs::exists (data / "free.torrent") && !fs::exists (data / "4.torrent"));
		r.Remove ("x", 'a', false);
		CHECK (Read (data / "x.torrent") == content);
		r.Remove ("free", 'a', false);
	}
	put ("0.torrent", "evil.torrent", 'b'); // comes first
	std::string path;
	{
		Running r (dir);
		CHECK (r.tunnel->GetTorrents ().size () == 4 && !r.Find ("free", 'a') && !r.Find ("x", 'a'));
		path = r.PathOf ("evil.torrent", 'a');
	}
	Running r (dir);
	CHECK (r.PathOf ("evil.torrent", 'a') == path && r.PathOf ("evil.torrent", 'b') != path);
}

static void MagnetFiles ()
{
	auto dir = NewDir (), data = dir / "downloads";
	std::string hash (40, 'a'), magnet = "dn=evil\ntr=http://evil.i2p/a\n";
	std::ofstream (data / (hash + ".magnet")) << magnet; // content of a torrent from earlier versions
	std::ofstream (data / (hash + ".magnet.torrent")) << "d4:infod6:lengthi" + std::to_string (magnet.size ()) + "e4:name47:" + hash +
		".magnet12:piece lengthi16384e6:pieces20:" + std::string (20, 'm') + "ee";
	for (const auto& name: { std::string ("deadbeef"), std::string (40, 'b') + "cc", std::string (40, 'z') })
		std::ofstream (data / (name + ".magnet")) << magnet;
	std::ofstream (data / (std::string (40, 'c') + ".magnet")) << "dn=good\n";
	Running r (dir);
	CHECK (r.tunnel->GetTorrents ().size () == 2 && r.Find (hash + ".magnet", 'm'));
}

// somebody has the name on disk which would be ours
static void UniqueNameIsUsed ()
{
	auto dir = NewDir (), data = dir / "downloads";
	auto info = Running::Info ("movie.mkv", 'b');
	Torrent::InfoHash infoHash;
	SHA1 ((const uint8_t *)info.data (), info.size (), infoHash.data ());
	auto hash = infoHash.ToHexString (), used = "movie [" + hash.substr (0, 16) + "].mkv";
	std::ofstream (data / (used + ".torrent")) << "d4:info" + Running::Info (used, 'u') + "e";
	{
		Running r (dir);
		r.AddInfo (r.Info ("movie.mkv", 'a'));
		r.AddInfo (info);
		CHECK (r.PathOf (used, 'u') == used && r.PathOf ("movie.mkv", 'b') == hash);
	}
	Running r (dir);
	CHECK (r.PathOf (used, 'u') == used && r.PathOf ("movie.mkv", 'b') == hash && r.PathOf ("movie.mkv", 'a') == "movie.mkv");
}

// a magnet's info arrives at the same time as it's removed
static void InfoOfRemoved ()
{
	Running r (NewDir ());
	auto info = r.Info ("m", 'b');
	Torrent::InfoHash infoHash;
	SHA1 ((const uint8_t *)info.data (), info.size (), infoHash.data ());
	auto torrent = r.tunnel->AddInfoHash (infoHash).torrent;
	r.Sync ();
	r.InService ([&]()
		{
			r.tunnel->RemoveTorrent (r.tunnel->FindTorrentID (torrent), true);
			torrent->m_Info.assign (info.begin (), info.end ());
			r.tunnel->UpdateTorrentInfo (torrent);
		});
	r.Sync ();
	CHECK (fs::is_empty (r.tunnel->GetTorrentsDir ()));
}

// paths are known at once, not when the disk thread has time
static void PathsOfFiles ()
{
	Running r (NewDir ());
	std::promise<void> done;
	boost::asio::post (r.tunnel->GetDiskIOService (), [&done]() { done.get_future ().wait (); });
	r.tunnel->AddTorrent ("d4:info" + r.Info ("folder", 'a', true) + "e");
	std::string name (240, 'n');
	name += "123456789"; // name.torrent is too long
	r.tunnel->AddTorrent ("d4:info" + r.Info (name, 'a') + "e");
	auto torrents = r.Call ("torrent-get", R"({"fields":["name","files"]})").at ("arguments").at ("torrents").as_array ();
	done.set_value ();
	for (const auto& it: torrents)
		CHECK (it.at ("name").as_string () == std::string_view (name) || it.at ("files").at (0).at ("name") == "folder/f");
	r.Sync ();
	CHECK (r.PathOf (name, 'a').size () == 40 && fs::exists (r.tunnel->GetTorrentsDir () / (r.PathOf (name, 'a') + ".torrent")));
}

// what is removed must not take away what is added right after it
static void RemovedAndAdded ()
{
	Running r (NewDir ());
	auto data = r.tunnel->GetTorrentsDir ();
	r.AddInfo (r.Info ("x", 'a'));
	std::promise<void> done;
	boost::asio::post (r.service, [&done]() { done.get_future ().wait (); });
	r.tunnel->RemoveTorrent (r.tunnel->FindTorrentID (r.Find ("x", 'a')), true);
	r.tunnel->AddTorrent ("d4:info" + r.Info ("x", 'b') + "e");
	std::this_thread::sleep_for (std::chrono::milliseconds (100));
	done.set_value ();
	r.Sync ();
	CHECK (r.PathOf ("x", 'b') == "x" && fs::exists (data / "x.torrent"));
	CHECK (Read (data / "x.torrent").find (std::string (20, 'b')) != std::string::npos);
}

static void Duplicates ()
{
	Running r (NewDir ());
	auto first = r.AddInfo (r.Info ("x", 'a'));
	CHECK (first.contains ("torrent-added") && !first.contains ("torrent-duplicate"));
	std::string hash (first.at ("torrent-added").at ("hashString").as_string ());
	auto check = [&](const json::object& response)
		{
			CHECK (!response.contains ("torrent-added") && response.at ("torrent-duplicate").at ("id") == first.at ("torrent-added").at ("id"));
			CHECK (response.at ("torrent-duplicate").at ("name") == "x");
		};
	check (r.AddInfo (r.Info ("x", 'a')));
	for (const auto& link: { hash, "magnet:?xt=urn:btih:" + hash + "&dn=y" })
	{
		auto response = r.Call ("torrent-add", json::serialize (json::object {{ "filename", link }}));
		CHECK (response.at ("result") == "success");
		check (response.at ("arguments").as_object ());
	}
	auto other = r.Call ("torrent-add", json::serialize (json::object {{ "filename", std::string (40, 'd') }}));
	CHECK (other.at ("arguments").as_object ().contains ("torrent-added"));
}

static void StoppedByHand ()
{
	auto dir = NewDir ();
	auto state = dir / "torrents-settings" / "torrents.state";
	{
		Running r (dir);
		r.Add ("a"); r.Add ("b"); r.Add ("c", ",\"paused\":true");
		CHECK (r.Ok ("torrent-add", R"({"filename":"0123456789012345678901234567890123456789"})")); // magnet
		CHECK (r.Active ().find ("ab") != std::string::npos);
		r.Do ("torrent-stop", "a");
		r.Do ("torrent-stop", "0123456789012345678901234567890123456789");
		CHECK (r.Active () == "b");
	}
#ifndef _WIN32
	CHECK (fs::status (state).permissions () == (fs::perms::owner_read | fs::perms::owner_write));
#endif
	{
		Running r (dir);
		CHECK (r.tunnel->GetTorrents ().size () == 4 && r.Active () == "b");
		r.Do ("torrent-start", "a");
		r.Do ("torrent-stop", "b");
		r.Do ("torrent-remove", "c");
		CHECK (r.Active () == "a");
		// stopped for other reasons
		r.InService ([&r]()
			{
				for (const auto& it: r.tunnel->GetTorrents ())
					if (it->GetName () == "a") r.tunnel->StopTorrent (it);
			});
	}
	{
		Running r (dir);
		CHECK (r.Active () == "a");
		r.Add ("c"); // was forgotten
		CHECK (r.Active () == "ac");
		CHECK (r.Ok ("torrent-stop"));
		r.Sync ();
		CHECK (r.Active ().empty ());
	}
	{
		Running r (dir);
		CHECK (r.Active ().empty ());
		CHECK (r.Ok ("torrent-start"));
		r.Sync ();
	}
	{
		Running r (dir);
		CHECK (r.Active () == "0123456789012345678901234567890123456789abc");
	}
	std::ofstream (state) << "no hash\n\n" << std::string (39, 'a');
	Running r (dir);
	CHECK (r.Active ().size () == 43);
}

static void AutoStartOff ()
{
	auto dir = NewDir ();
	{
		Running r (dir);
		r.Add ("a"); r.Add ("b");
		r.Do ("torrent-stop", "b");
		CHECK (r.Ok ("i2pd-settings-set", R"({"auto-start":false,"start-added":false})"));
		CHECK (r.Active () == "a"); // only from now on
		r.Add ("c");
		r.Add ("d", ",\"paused\":false");
		CHECK (r.Active () == "ad");
	}
	{
		Running r (dir);
		CHECK (r.Active ().empty ());
		r.Do ("torrent-start", "c");
		CHECK (r.Active () == "c");
		CHECK (r.Ok ("i2pd-settings-set", R"({"auto-start":null,"start-added":null})"));
	}
	Running r (dir);
	CHECK (r.Active () == "acd"); // only b was stopped by hand
}

static void StartAddedOnly ()
{
	auto dir = NewDir ();
	{
		Running r (dir);
		r.web = false; // Transmission client
		auto get = [&r]() { return r.Call ("session-get").at ("arguments").at ("start-added-torrents").as_bool (); };
		CHECK (get ());
		CHECK (r.Ok ("session-set", R"({"start-added-torrents":false})"));
		CHECK (!get ());
		r.Add ("a"); r.Add ("b", ",\"paused\":false"); r.Add ("c", ",\"paused\":0");
		CHECK (r.Active () == "bc");
		CHECK (Make (dir).GetFlag ("auto-start") && !Make (dir).GetFlag ("start-added"));
	}
	Running r (dir);
	CHECK (r.Active () == "bc");
}

static void StartupDelay ()
{
	auto dir = NewDir ();
	{
		Running r (dir);
		r.Add ("a"); r.Add ("b"); r.Add ("c"); r.Add ("d");
		r.Do ("torrent-stop", "d");
		CHECK (r.Ok ("i2pd-settings-set", R"({"startup-delay":2})"));
		CHECK (r.Active () == "abc" && !r.tunnel->GetSecondsToStart ());
	}
	{
		Running r (dir);
		CHECK (r.Active ().empty ());
		auto seconds = r.Call ("session-get").at ("arguments").at ("i2pd-seconds-to-start").as_int64 ();
		CHECK (seconds > 110 && seconds <= 120);
		r.Do ("torrent-start", "a");
		r.Do ("torrent-stop", "b");
		r.Add ("e");
		CHECK (r.Active () == "ae" && r.tunnel->GetSecondsToStart ());
		r.Do ("torrent-stop", "c");
		CHECK (!r.tunnel->GetSecondsToStart ()); // nobody waits anymore
		r.Do ("torrent-start", "c"); r.Do ("torrent-start", "a");
	} // stopped while waiting
	Running r (dir);
	CHECK (r.Active ().empty ());
	r.InService ([&r]() { r.tunnel->HandleStartupTimer ({}); });
	CHECK (r.Active () == "ace" && !r.tunnel->GetSecondsToStart ());
}

#ifndef _WIN32
static void ReadableFiles ()
{
	auto oldMask = umask (077);
	auto dir = NewDir (), data = dir / "downloads", outside = dir / "outside";
	auto mode = [](const fs::path& p) { return (int)fs::symlink_status (p).permissions (); };
	auto create = [](const fs::path& p) { fs::create_directories (p.parent_path ()); std::ofstream (p) << "data"; };
	// folder with files, one of them in a folder which is somewhere else
	auto files = std::string ("l6:lengthi4e4:pathl1:d1:xee") + "d6:lengthi4e4:pathl4:link1:yee" + "d6:lengthi0e4:pathl1:d5:emptyeee";
	files.replace (0, 1, "ld");
	std::ofstream (data / "m.torrent") << "d4:infod5:files" + files + "4:name1:m12:piece lengthi16384e6:pieces20:" + std::string (20, 'm') + "ee";
	create (data / "m/d/x"); create (data / "m/d/other"); create (data / "single"); create (outside / "y");
	fs::create_directory_symlink (outside, data / "m/link");
	std::string on = R"({"files-readable":true})", off = R"({"files-readable":false})";
	auto expect = [&](int folder, int file)
		{
			CHECK (mode (data / "m") == folder && mode (data / "m/d") == folder);
			CHECK (mode (data / "m/d/x") == file && mode (data / "m/d/empty") == file && mode (data / "single") == file);
			CHECK (mode (data / "m/d/other") == 0600 && mode (outside) == 0700 && mode (outside / "y") == 0600);
			CHECK (mode (data / "m.torrent") == 0600 && mode (dir) == 0700);
		};
	fs::permissions (dir, fs::perms (0700)); fs::permissions (data, fs::perms (0700));
	{
		Running r (dir);
		r.Add ("single");
		expect (0700, 0600); // never touched
		CHECK (r.Ok ("i2pd-settings-set", R"({"page-size":20})") && r.Ok ("i2pd-settings-set", off));
		r.Sync ();
		expect (0700, 0600);
		CHECK (mode (data) == 0700);
		fs::permissions (data / "m/d/x", fs::perms (0660));
		CHECK (r.Ok ("i2pd-settings-set", on));
		r.Sync ();
		CHECK (mode (data / "m/d/x") == 0664); // nobody loses something
		fs::permissions (data / "m/d/x", fs::perms (0644));
		expect (0755, 0644);
		CHECK (mode (data) == 0755);
		// new one
		r.Add ("new");
		CHECK (!fs::exists (data / "new.part"));
		boost::asio::post (r.tunnel->GetDiskIOService (), boost::asio::use_future ([&r]()
			{
				for (const auto& it: r.tunnel->GetTorrents ())
					if (it->GetName () == "new") CHECK (it->GetFiles ().front ()->Save (0, (const uint8_t *)"data", 4));
			})).get ();
		CHECK (mode (data / "new.part") == 0644);
		// folder above
		auto problems = [&r]() { return r.Call ("i2pd-settings-get").at ("arguments").at ("problems").as_array (); };
		CHECK (problems ().size () == 1 && std::string (problems ()[0].as_string ()).find (dir.string ()) != std::string::npos);
		fs::permissions (dir, fs::perms (0711));
		CHECK (problems ().empty ());
		fs::permissions (dir, fs::perms (0700));
	}
	fs::permissions (data / "single", fs::perms (0600));
	{
		Running r (dir);
		expect (0755, 0644);
		CHECK (r.Ok ("i2pd-settings-set", off));
		r.Sync ();
		expect (0750, 0640);
		CHECK (mode (data) == 0755 && mode (data / "new.part") == 0640); // others might use this folder as well
		CHECK (r.Call ("i2pd-settings-get").at ("arguments").at ("problems").as_array ().empty ());
	}
	umask (oldMask);
}

static void ReadableInOrder ()
{
	auto oldMask = umask (077);
	auto dir = NewDir (), data = dir / "downloads";
	auto mode = [&]() { return (int)fs::status (data / "e").permissions (); };
	std::ofstream (data / "e.torrent") << "d4:infod6:lengthi4e4:name1:e12:piece lengthi16384e6:pieces20:" + std::string (20, 'e') + "ee";
	std::ofstream (data / "e") << "data";
	{
		Running r (dir);
		CHECK (r.tunnel->GetTorrents ().size () == 1 && mode () == 0600);
		// a list of files might be filled in tunnel's thread right now
		std::promise<void> done;
		boost::asio::post (r.service, [&done]() { done.get_future ().wait (); });
		CHECK (Set (*r.settings, R"({"files-readable":true})"));
		r.tunnel->ApplySettings ();
		boost::asio::post (r.tunnel->GetDiskIOService (), boost::asio::use_future ([]() {})).get ();
		CHECK (mode () == 0600);
		done.set_value ();
		r.Sync ();
		CHECK (mode () == 0644);
	}
	umask (oldMask);
}
#endif

static void StartupDelayOfNothing ()
{
	auto dir = NewDir ();
	auto s = Make (dir);
	CHECK (Set (s, R"({"startup-delay":2})"));
	Running r (dir);
	CHECK (!r.tunnel->GetSecondsToStart ());
	r.Add ("a");
	CHECK (r.Active () == "a");
}

// something to find for -fsanitize=thread
static void ManyThreads ()
{
	RPC rpc (NewDir (), true);
	auto pool = rpc.dest->GetTunnelPool ();
	std::atomic<bool> isDone = false;
	std::thread reader ([&]()
		{
			while (!isDone)
			{
				CHECK (pool->GetNumInboundTunnels () > 0 && pool->GetNumOutboundTunnels () > 0);
				rpc.dest->Acquire ();
				rpc.dest->Release ();
				std::this_thread::yield ();
			}
		});
	for (int i = 0; i < 20; i++)
	{
		bool isEnabled = i & 1;
		CHECK (rpc.Ok ("i2pd-settings-set", json::serialize (json::object {{ "dht-enabled", isEnabled }})));
		rpc.Call ("i2pd-settings-set", json::serialize (json::object {{ "inbound-length", 1 + (i & 1) }})); // refused while keys look shared
		CHECK (rpc.Call ("dht-stats").at ("arguments").at ("supported") == isEnabled);
	}
	isDone = true;
	reader.join ();
}

int main ()
{
	g_Dir = fs::temp_directory_path () / ("i2pd-test-settings-" + std::to_string (std::random_device ()()));
	fs::create_directories (g_Dir);
	Defaults ();
	ValuesOfTunnelsConf ();
	SaveAndLoad ();
	AllOrNothing ();
	Limits ();
	DataDirectory ();
	Trackers ();
	I2CPOptions ();
	NoHops ();
	BrokenFile ();
	BadValuesAreSkipped ();
	FileNames ();
	AddOpenTracker ();
	TunnelTrackers ();
	TunnelDHT ();
	TunnelNumbers ();
	OwnTracker ();
	PrivateTracker ();
	RPCSettings ();
	MagnetLinks ();
	InvalidUTF8 ();
	MagnetLinkIsCopied ();
	RPCTransmission ();
	RPCWithoutPassword ();
	MissingDataDirectory ();
	SameNames ();
	SameNameOfMagnet ();
	NamesOfOwnFiles ();
	SameNamesInDataDirectory ();
	FilesPutByHand ();
	MagnetFiles ();
	UniqueNameIsUsed ();
	InfoOfRemoved ();
	PathsOfFiles ();
	RemovedAndAdded ();
	Duplicates ();
	StoppedByHand ();
	AutoStartOff ();
	StartAddedOnly ();
	StartupDelay ();
	StartupDelayOfNothing ();
#ifndef _WIN32
	ReadableFiles ();
	ReadableInOrder ();
#endif
	ManyThreads ();
	StopWhileDHTIsSwitched (11);
	StopWhileDHTIsSwitched (12);
	ExpiredTimerOfDHT ();
	LengthChangedMeanwhile ();
	fs::remove_all (g_Dir);
	return 0;
}
