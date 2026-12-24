// Settings of a torrents tunnel: what is changed in the browser goes before tunnels.conf
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
#include <set>
#include <string>
#include <vector>
#include "TorrentsSettings.h"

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
		{ "inbound-length", 0, 4 }, { "outbound-length", 0, 4 }, { "page-size", 10, 1000 }
	};
	for (const auto& [key, min, max]: limits)
	{
		auto value = [key = key](int v) { return "{\"" + key + "\":" + std::to_string (v) + "}"; };
		CHECK (Set (s, value (min)) && Set (s, value (max)));
		CHECK (SetError (s, value (min - 1)) == key && SetError (s, value (max + 1)) == key);
		CHECK (SetError (s, "{\"" + key + "\":\"5\"}") == key && SetError (s, "{\"" + key + "\":5.5}") == key);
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
	CHECK (SetError (s, Tracker ("http://a.i2p/", "", "T", "private")) == "trackers.0.type"); // not yet
	CHECK (SetError (s, R"({"trackers":[{"name":"A","website":"","announce":"http://a.i2p/","type":"open"},
		{"name":"B","website":"","announce":"http://a.i2p/","type":"standard"}]})") == "trackers.1.announce");
	CHECK (SetError (s, R"({"trackers":[1]})") == "trackers");
	CHECK (SetError (s, R"({"trackers":{}})") == "trackers");
	CHECK (Set (s, R"({"trackers":[]})") && s.GetTrackers ().empty ()); // all deleted
	CHECK (Set (s, R"({"trackers":null})") && s.GetTrackers ().size () == 5);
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
	Write (dir, R"({"version":7,"values":{"dht-enabled":"no","page-size":99999,"inbound-quantity":3,"up-limit":25,
		"i2cp-options":{"i2cp.leaseSetPrivKey":"secret"}},"extra":1})");
	auto s = Make (dir);
	CHECK (s.IsDHTEnabled () && s.GetTunnelOption ("inbound.quantity") == 3);
	CHECK (s.GetI2CPOptions ().empty ());
	CHECK (json::serialize (s.Get ()).find ("secret") == std::string::npos);
	// a newer version wrote more than we know, keep it
	CHECK (Set (s, R"({"inbound-quantity":4})"));
	auto stored = Obj (Read (File (dir)));
	CHECK (stored.at ("values").at ("up-limit") == 25 && stored.at ("values").at ("inbound-quantity") == 4);
	CHECK (!s.Get ().at ("values").as_object ().contains ("up-limit"));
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
	BrokenFile ();
	BadValuesAreSkipped ();
	FileNames ();
	AddOpenTracker ();
	fs::remove_all (g_Dir);
	return 0;
}
