# Torrents UI, sign-in page and settings (deb13u14) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Release 1 of the design: a new torrents web UI without `<dialog>`/popover, a separate sign-in page and server-side settings that can be changed in the browser.

**Architecture:** `TorrentsSettings` stores overrides of `tunnels.conf` in one JSON file per tunnel and validates every change. `TorrentsTunnel` applies them live (DHT, trackers, tunnel numbers), `ClientContext` applies them at start (data directory, I2CP options), the RPC exposes `i2pd-settings-get`/`-set`. The UI stays plain JavaScript: `login.html` for sign-in, `index.html` with the torrent view and the settings view.

**Tech Stack:** C++20, Boost.JSON/Beast, vanilla JS/CSS, Playwright with `node:test`.

**Spec:** `docs/superpowers/specs/2026-12-24-torrents-ui-settings-design.md` (rows with R = 1)

## Global Constraints

- CSP unchanged: no inline script/style attributes, no `innerHTML`, no foreign sources, no build step, no framework.
- No `<dialog>`, no `popover` attribute, no `showModal()`/`showPopover()` in `contrib/torrents/web`.
- `tunnels.conf` is never written. Without a settings file i2pd behaves exactly as deb13u13.
- Settings from release 2 do not appear in the UI. UI text is English.
- Must still compile with `NO_TORRENTS` and with Boost older than 1.81 (settings then stay at `tunnels.conf` values).

## Review Focus

1. Data directory on an unmounted disk: empty list, visible error, adding a torrent is refused, the folder is not created. (Task 1, 3)
2. Tracker website `javascript:...`: refused by the server and never rendered as a link. (Task 1, 6)
3. Refresh of the page or poll while someone edits a settings form: typed values stay. (Task 6)
4. Session expires while a settings form has unsaved changes: sign-in page comes, afterwards the same area opens. (Task 5, 6)
5. Downgrade: a file with keys from a newer version keeps those keys when saved. (Task 1)

## Files

| File | Purpose |
|---|---|
| `libi2pd_client/TorrentsSettings.{h,cpp}` (new) | storage, validation, effective values |
| `libi2pd_client/TorrentsTunnel.{h,cpp}` | apply settings, locked tracker list |
| `libi2pd_client/ClientContext.cpp` | load settings when a torrents tunnel is created |
| `libi2pd_client/TorrentsRPC.cpp` | two methods, permission rules, `session-set`, `trackerAdd` |
| `contrib/torrents/web/login.{html,js}` (new) | sign-in page |
| `contrib/torrents/web/{index.html,main.js,style.css,theme.js,utils.js}` | torrent view |
| `contrib/torrents/web/settings.js` (new) | settings view |
| `tests/test-torrents-settings.cpp` (new) | unit tests |
| `tests/web/` (new) | `package.json`, `server.mjs` (fake RPC), `*.test.mjs` |
| `.github/workflows/web-ui.yml` (new) | runs `tests/web` |

---

### Task 1: TorrentsSettings

**Interfaces (Produces):**

```cpp
struct TorrentsTracker { std::string name, website, announce; bool open; };
struct TorrentsTunnelConfig // what tunnels.conf says
{
	std::string dataDir;
	std::optional<bool> dht;
	std::string trackers; // comma separated
	std::map<std::string, int> tunnels; // only explicitly set inbound/outbound.quantity/length
};
class TorrentsSettings
{
	public:
		TorrentsSettings (const std::filesystem::path& i2pdDir, std::string_view tunnelName, TorrentsTunnelConfig config);
		static std::string GetFileName (std::string_view tunnelName);
		void Load ();
		std::string GetDataDir () const; bool IsDataDirChanged () const; // changed: other than tunnels.conf
		bool IsDHTEnabled () const; bool UseOpenTrackers () const;
		bool AreTrackersChanged () const; // list or switch
		std::vector<TorrentsTracker> GetTrackers () const;
		int GetTunnelOption (std::string_view i2cpName) const;
		std::map<std::string, std::string> GetI2CPOptions () const;
		void SetActive (); // values used by the running tunnel, for "restart required"
		void AddProblem (std::string_view text);
#ifdef TORRENTS_SETTINGS_SUPPORTED
		using Errors = std::map<std::string, std::string>; // field -> message
		bool Set (const boost::json::object& values, Errors& errors); // all or nothing, null resets
		bool AddOpenTracker (std::string_view announce); // trackerAdd
		boost::json::object Get () const; // values, origins, restart-required, problems
#endif
};
```

Keys: `data-directory`, `dht-enabled`, `use-open-trackers`, `trackers` (array of `{name, website, announce, type: "standard"|"open"}`), `inbound-quantity`, `outbound-quantity`, `inbound-length`, `outbound-length`, `i2cp-options` (object name → string), `theme` (`system|light|dark`), `refresh-seconds` (0,2,5,10,15,30,60,120,300,600,1800), `page-size` (10–1000), `smart-sorting`, `collapsible-panels`. Error fields are the key, for list entries `trackers.<index>.<name>` and `i2cp-options.<name>`. File: `{"version":1,"values":{...}}`.

- [ ] Write `tests/test-torrents-settings.cpp` and add it to `tests/Makefile`: defaults without file (DHT on, open trackers off without `trackers`, on with); list = config trackers open + the 5 I2PSnark URLs standard; save → new object loads the same; file mode 0600; `null` resets; one bad value of two → nothing changes and only that field has an error; limits of every number; data directory relative/missing/file/overlapping `torrents/web`, inside `torrents-settings` or a parent of the i2pd directory refused; missing at load is kept; announce `https://`, clearnet and duplicate refused; website `javascript:` refused; I2CP own-field, key, auth, unknown and non-numeric values refused; broken file → defaults, problem, `.bad` at next save; bad single value skipped; unknown keys kept; `GetFileName ("a/b") != GetFileName ("a_b")`, never contains `/` or starts with `.`; `AddOpenTracker` turns the switch on only if nobody set it
- [ ] Run `make -C tests test-torrents-settings`, expect a compile failure
- [ ] Implement, run, expect PASS; commit

### Task 2: Tunnel uses the settings

**Interfaces (Produces):** last constructor argument `std::shared_ptr<TorrentsSettings> settings = nullptr`; `GetSettings ()`; `void ApplySettings ()` (DHT, trackers, tunnel numbers); `bool AreKeysShared () const` (reference counter > 1); `bool IsDataDirAvailable () const`.

- [ ] Tests in `tests/test-torrents-settings.cpp` with a real tunnel: without settings file the tracker list equals the one of the old constructor; open tracker on/off changes the common flag and keeps IDs; changed URL on the same host is used; of http and udp on one host udp wins; deleted tracker stays in the list, not common; quantity change reaches the tunnel pool; shared destination leaves the pool alone
- [ ] Run, expect failure; put `m_Trackers` behind `m_TrackersMutex`, implement `ApplySettings`
- [ ] `ClientContext.cpp`: build `TorrentsTunnelConfig` from the section, load settings, merge numbers and I2CP options into `options` unless another section of the file or an existing destination uses the same keys, pass `GetDataDir ()` and `IsDHTEnabled ()` to the tunnel
- [ ] Run all unit tests, expect PASS; commit

### Task 3: RPC

**Interfaces (Produces):** `i2pd-settings-get` → `TorrentsSettings::Get ()` plus `read-only` (field → reason); `i2pd-settings-set` with `arguments` = values → same as get, or `result: "invalid settings"` with `arguments.errors`.

- [ ] Tests over a real `TorrentsRPCServer` on 127.0.0.1: get; set; 401 without credentials when auth is on; without auth refused unless `X-Requested-With: i2pd-web`; `data-directory` refused without auth; tunnel fields refused while keys are shared; `session-set dht-enabled` is saved; `torrent-set trackerAdd` is saved as open; `torrent-add` refused while a changed data directory is missing
- [ ] Run, expect failure; implement; run, expect PASS; commit

### Task 4: Test bench for the UI

- [ ] `tests/web/server.mjs`: `startServer ({auth, torrents, settings})` serves `contrib/torrents/web` below `/web/` with the CSP from `TorrentsRPC.cpp`, answers `/rpc` and `/rpc/session`, records requests, applies settings
- [ ] `tests/web/package.json` (`npm test` → `node --test`), `.github/workflows/web-ui.yml` (Node LTS, `npm ci`, `npx playwright install --with-deps chromium`)

### Task 5: Sign-in page and torrent view

**Interfaces (Produces, for Task 6):** `util.panel.open(el, {onClose})`, `util.panel.close(el)`, `util.auth.toLogin()`, `util.settings.get()/set(values)`, event `i2pd-settings` on `window` with the settings after load and save.

- [ ] Tests `login.test.mjs`: signed out → `login.html`; nothing of the torrent view was visible before; wrong password message; success returns to the stored view; stored value `https://evil.example` ignored; `auth: false` never shows it; 401 while polling → sign-in page; sign out
- [ ] Tests `torrents.test.mjs`: add (file, magnet), delete with focus return, Escape and `inert`; every shortcut; context menu; drag & drop; details with all tabs; DHT hashes; selection buttons hidden without selection; paging; smart sorting ignores a leading `the`/`a`; collapsible panels remember their state; cards at 360 px and no horizontal page scroll at 360/768/1440
- [ ] Test `no-top-layer.test.mjs`: after clicking through every view `document.querySelectorAll("dialog, [popover]")` is empty; no file contains `showModal`, `showPopover`, `<dialog` or ` popover`
- [ ] Run, expect failure; implement; run, expect PASS; commit

### Task 6: Settings view

- [ ] Tests `settings.test.mjs`: all areas reachable by URL; every R = 1 field loads and saves only what changed; server error appears at its field; unsaved change asks before leaving, also on reload; polling keeps typed values; tracker add/edit/delete/restore; `javascript:` website is not a link; read-only fields with reason; restart notice; problems shown; Access content works and has `data-bwignore`; theme/refresh/page size act at once; no fields of release 2
- [ ] Run, expect failure; implement; run, expect PASS; commit

### Task 7: Documentation, package, review

- [ ] README (features line 36, section "Configuring the Torrents Web UI & RPC Auth"), `debian/changelog` for deb13u14
- [ ] Full unit tests, ASan/UBSan run of the new test, web tests, amd64 package with upgrade from deb13u13 and a run without network, arm64 build
- [ ] Independent review of the branch, check and fix findings
- [ ] Screenshots light/dark at 360, 768, 1440 px for the user; then stop: PR, Bitwarden test and release only as agreed with the user
