# Torrents settings, second part (deb13u15) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Release 2 of the design: automatic start, startup delay, bandwidth and uploader limits, private trackers and files readable by all.

**Architecture:** `TorrentsSettings` gets the new values. Two new small classes hold logic that can be tested without a network: `BandwidthLimiter` (token bucket with explicit time) and `TorrentsState` (torrents stopped by hand, one JSON file per tunnel). `TorrentsTunnel` owns them and wakes waiting `PeerConnection`s with one timer. Everything of the torrent core stays in the tunnel's thread, files in the disk thread.

**Tech Stack:** C++20, Boost.JSON/Asio, vanilla JS/CSS, Playwright with `node:test`.

**Spec:** `docs/superpowers/specs/2026-12-24-torrents-ui-settings-design.md` (rows with R = 2)

## Global Constraints

- After the update nothing changes until someone changes a setting. Only exception, from the design: torrents marked `private` don't use DHT, peer exchange and open trackers anymore.
- 1 KB = 1000 bytes, counted is the data of blocks. At most 10 % above the limit on average over 30 s. No connection is closed because of a limit.
- `tunnels.conf` is never written. Transmission clients keep working.
- CSP unchanged, no `<dialog>`/popover, no build step, UI text in English.
- Must still compile with `NO_TORRENTS` and with Boost older than 1.81 (then nothing is limited and everything starts as today).

## Settings

| Key | Default | Allowed |
|---|---|---|
| `files-readable` | false | bool |
| `auto-start` | true | bool, start of i2pd |
| `start-added` | true | bool, new torrents |
| `startup-delay` | 0 | 0–60 minutes |
| `uploader-limit` | 0 | 0–999 |
| `up-limit` | 0 | 0 or 5–1000000 KB/s |
| `down-limit` | 0 | 0 or 10–1000000 KB/s |
| `trackers[].type` | – | plus `private` |

## Review Focus

1. A limit is switched on, changed or off while blocks wait: nothing hangs, waiting blocks go on. (Task 2)
2. Peer disconnects or torrent is removed while it waits for a limit or a slot: slot is free again, no access to a deleted connection. (Task 2, 3)
3. i2pd stops during the startup delay: torrents stopped by hand stay stopped, the others start next time. (Task 1)
4. Verification and disk errors stop a torrent for a moment: that isn't "stopped by hand". (Task 1)
5. Private torrent as magnet: it's known only after the metadata, DHT and peer exchange end then. (Task 4)

---

### Task 1: Automatic start

**Files:** create `libi2pd_client/TorrentsState.{h,cpp}`; modify `TorrentsSettings.{h,cpp}`, `TorrentsTunnel.{h,cpp}`, `TorrentsRPC.cpp`, build files (as for `TorrentsSettings`); test `tests/test-torrents-settings.cpp`

**Produces:**

```cpp
class TorrentsState // torrents stopped by hand. <i2pd dir>/torrents-settings/<name>.state
{
	TorrentsState (const std::filesystem::path& path);
	bool IsStopped (const Torrent::InfoHash&) const;
	void SetStopped (const Torrent::InfoHash&, bool isStopped); // saved at once if changed
};
bool TorrentsSettings::GetFlag (std::string_view key) const;  // auto-start, start-added, files-readable
int TorrentsSettings::GetNumber (std::string_view key) const; // startup-delay and limits
AddTorrent (content, std::optional<bool> paused = {}); // also AddMagnet, AddInfoHash
int TorrentsTunnel::GetSecondsToStart () const; // 0 if not waiting
```

- [ ] Tests: `StoppedByHand` (stop, restart → stopped; start, restart → running; removed → forgotten; verify and error don't count; broken state file → all start), `AutoStartOff` (restart → all stopped, added → stopped, manual start works), `StartAddedOnly` (off: new torrent stopped and stays so after restart, i2pd start unaffected; explicit `paused` goes before the setting in both directions), `StartupDelay` (stopped at first, manual start works, others run after the delay, stop by hand during the delay stays), `NoAnnounceWhileStopped` (no tracker request and no DHT for torrents which don't run)
- [ ] Run → fail
- [ ] Implement. Start after the delay only sets the torrent running, the existing check spreads the first requests. `session-get`: `start-added-torrents`, `i2pd-seconds-to-start`; `session-set`: `start-added-torrents` changes `start-added` only
- [ ] Run → pass, commit

### Task 2: Up and down limit

**Files:** create `libi2pd_client/TorrentsLimits.{h,cpp}`; modify `Torrents.{h,cpp}`, `TorrentsTunnel.{h,cpp}`, `TorrentsRPC.cpp`; test `tests/test-torrents-limits.cpp`

**Produces:**

```cpp
class BandwidthLimiter // of one direction, used in the tunnel's thread
{
	void SetRate (size_t bytesPerSecond, uint64_t ts);     // 0 = unlimited
	bool Take (size_t bytes, uint64_t ts);                 // false: wait
	void GiveBack (size_t bytes);                          // rejected or never requested
	uint64_t GetWaitTime (uint64_t ts) const;              // milliseconds until Take might work
};
bool TorrentsTunnel::TakeUpload (std::shared_ptr<PeerConnection>, size_t bytes);   // false: connection is called later
bool TorrentsTunnel::TakeDownload (std::shared_ptr<PeerConnection>, size_t bytes);
void PeerConnection::ContinueUpload ();   // called in turns, one block each
void PeerConnection::ContinueDownload ();
```

Bucket: may go below zero by one block, holds at most one second of the rate or one block. Waiting connections are `weak_ptr` in order of arrival.

- [ ] Tests: `Limiter` (for 5, 10, 100, 5000 KB/s: 30 s of simulated time give 90–110 % of the rate; unlimited never waits; change of the rate takes effect at once), `UploadLimit` and `DownloadLimit` with real connections over a fake stream or, if that isn't possible, two tunnels in one process: measured bytes, fair between two peers, limit off while waiting → all blocks arrive, peer leaves while waiting
- [ ] Run → fail
- [ ] Implement. Upload: blocks which can't be sent wait in `m_IncomingRequestsQueue`; a waiting block whose piece was released from memory meanwhile is loaded again instead of rejected. Download: tokens are taken per requested block and given back on reject and choke
- [ ] Transmission: `speed-limit-up/-down` and `-enabled` in `session-get`/`session-set`; `enabled` false = 0; values below the minimum are raised to it; the last value is remembered while disabled
- [ ] Run → pass, commit

### Task 3: Total uploader limit

**Files:** modify `Torrents.{h,cpp}`, `TorrentsTunnel.{h,cpp}`; test `tests/test-torrents-limits.cpp`

**Produces:** `bool TorrentsTunnel::RequestUploadSlot (std::shared_ptr<PeerConnection>)`, `void ReleaseUploadSlot (PeerConnection *)`

- [ ] Tests: `UploadSlots` (limit 2 with 3 peers: third stays choked; first is not interested anymore, disconnects or its torrent stops → third is unchoked; limit lowered → extra peers are choked and their waiting requests rejected; limit 0 → all unchoked; a peer without a request for 60 s makes room if someone waits)
- [ ] Run → fail, implement, run → pass, commit

### Task 4: Private trackers and torrents

**Files:** modify `TorrentsSettings.{h,cpp}` (`TorrentsTracker::type`), `Torrents.{h,cpp}` (`private` of the info dictionary), `TorrentsTunnel.{h,cpp}`, `TorrentsRPC.cpp` (`isPrivate`); test `tests/test-torrents-settings.cpp`

**Produces:** `bool TorrentsTunnel::IsPrivate (const Torrent&) const` – flag of the torrent or its tracker has the type private

- [ ] Tests: `PrivateTorrent` (flag `private` 0/1/missing/wrong type), `PrivateTracker` (only the own tracker is used, no DHT request or announce, no peer exchange sent, received or offered, peers from DHT/PEX refused; type changed back → everything on again), magnet that turns out private
- [ ] Run → fail, implement in one place each (announce to DHT, extension handshake, `ConnectToNewPeers`, `IsTrackerUsed`), run → pass, commit

### Task 5: Files readable by all

**Files:** modify `Torrents.{h,cpp}` (`TorrentFile`), `TorrentsTunnel.{h,cpp}`, `TorrentsSettings.cpp`; test `tests/test-torrents-settings.cpp`

- [ ] Tests: `ReadableFiles` (on: files 0644 and folders 0755 up to the data directory, existing and new ones, with umask 077; off again: others lose their rights; never touched: nothing changes; other files in the folder, symlinks and the folder above stay as they are; folder above closed → notice in `problems`)
- [ ] Run → fail, implement in the disk thread, run → pass, commit

### Task 6: Web UI

**Files:** modify `contrib/torrents/web/{settings.js,main.js,index.html,style.css}`, `tests/web/server.mjs`; test `tests/web/settings.test.mjs`, `tests/web/torrents.test.mjs`

- [ ] Tests: Files with three new fields (the switch for automatic start sets `auto-start` and `start-added`; if both differ it says so), area Bandwidth (limits with checks 0/5/10), type Private in the tracker list with a hint, line „Torrents start in 12 min“ in the torrent view, badge „Private“ in the details; reset and restore buttons are disabled while a save is on its way
- [ ] Run → fail, implement, run → pass (also 360 px), commit

### Task 7: Documentation, checks, release

- [ ] README, `contrib/tunnels.conf` comments if affected, `debian/changelog` deb13u15
- [ ] Whole C++ suite, new tests with ASan/UBSan and TSan, web tests, build without torrents, packages amd64 and arm64, upgrade from deb13u14 and back
- [ ] Live network: limits measured with two instances and a self-made torrent
- [ ] Review by Gemini Neon, fixes, PR in the fork, release `v3.0.0-deb13u15`

## Decisions

- Off for "Files readable by all" takes read rights only from others, not from the group.
- Private torrents without a working I2P tracker don't find new peers anymore; the details view says why.
- deb13u14 doesn't know the type Private. After a downgrade it ignores the whole list and uses `tunnels.conf`; the release notes say so.
