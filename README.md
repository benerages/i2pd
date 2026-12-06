# i2pd (benerages/i2pd)

[![GitHub release](https://img.shields.io/github/v/release/benerages/i2pd?label=latest%20release)](https://github.com/benerages/i2pd/releases/latest)
[![License](https://img.shields.io/github/license/benerages/i2pd)](https://github.com/benerages/i2pd/blob/openssl/LICENSE)
[![Downloads](https://img.shields.io/github/downloads/benerages/i2pd/total)](https://github.com/benerages/i2pd/releases)

A security-hardened fork of **[PurpleI2P/i2pd](https://github.com/PurpleI2P/i2pd)** (the C++ I2P router daemon) with a modernized offline BitTorrent Web UI, salted SHA-256 RPC authentication, memory-leak fixes, and prebuilt **Debian 13 (`trixie`)** packages for **`amd64`** and **`arm64`**.

I2P (Invisible Internet Protocol) is a universal anonymous network layer. All communications over I2P are anonymous and end-to-end encrypted without exposing real IP addresses.

---

## What's Different in This Fork

Synced with upstream `PurpleI2P/i2pd` (`openssl` branch) plus:

* **Security & Concurrency Hardening**
  * Cryptographic & NetDb fixes: `LeaseSet2::Update` signature validation before mutation, NetDb store-key binding (`AddLeaseSet`/`AddLeaseSet2`), fresh ephemeral keys per ECIES-X25519 NSR (no ChaCha20-Poly1305 key/nonce reuse), checked X25519/ML-KEM/Ed25519ph OpenSSL return values, P-521 DER buffer sizing, and removal of `buf[-1]` heap underflow.
  * Protocol & memory safety: bounds checks across SSU2 ACK range caching, `CreateDatabaseStoreMsg`, Garlic/Streaming/I2CP/SAM parsers, async lifetime fixes (`NTCP2`, `Streaming`, `HTTPServer`, `HTTPProxy`, `SOCKS`), Gzip decompression cap, UPnP safety fixes, and non-blocking async I2PControl reads with timeout.
  * Thread safety: synchronized `NetDb::m_RouterInfos`, `StreamingDestination::m_Streams`, `Stream::m_RemoteIdentity`, `SSU2Server::m_ConnectedRecently`, `ClientContext` tunnel maps, `TorrentsTunnel::m_Torrents`, and atomic daemon shutdown flags.
  * Build hardening: passes `$(CPPFLAGS)` to the compiler so Debian's `-D_FORTIFY_SOURCE=3` and full hardening flags apply cleanly.
* **Modern Offline Torrents Web UI & Password Utility**
  * Zero-dependency dark/light Web UI bundled directly into `/usr/share/i2pd/torrents/web/` (overridable via `<datadir>/torrents/web`), with no external CDNs or network leaks.
  * Drag-and-drop `.torrent` uploads, multi-line Magnet/InfoHash modal, search & status filters, bulk actions (*Start / Pause / Verify / Reannounce / Copy Magnet / Delete*), tabbed details drawer (interactive Bar/Grid piece map, Files, Peers, Trackers + Add Tracker), and real disk free-space reporting.
  * **Password-manager & BitTorrent-client compatible auth:** standards-compliant `<form>` Sign-In modal (`autocomplete="username"` / `autocomplete="current-password"` for Bitwarden, KeePassXC, 1Password, and browser managers), constant-time HTTP Basic Auth (`CRYPTO_memcmp`), optional salted `sha256:<salt>:<hash>` passwords in `tunnels.conf`, built-in offline **RPC / Pass** generator modal, and cross-origin CSRF protection.
* **Torrents Memory Usage Fix**
  * Releases buffers of abandoned incomplete torrent pieces and prioritizes partially downloaded pieces to prevent unbounded memory growth.

---

## Installing on Debian 13 (`trixie`)

Download the latest `.deb` for your architecture from the [Releases](https://github.com/benerages/i2pd/releases/latest) page:

```bash
# x86_64 (amd64)
sudo apt install ./i2pd_*_amd64.deb

# ARM64 / aarch64 (Raspberry Pi, ARM servers)
sudo apt install ./i2pd_*_arm64.deb
```

Both packages include UPnP support, OpenSSL 3.5 post-quantum (`ML-KEM`) support, Debian hardening flags (`hardening=+all` with `_FORTIFY_SOURCE=3`), and the bundled Torrents Web UI at `/usr/share/i2pd/torrents/web/`.

---

## Configuring the Torrents Web UI & RPC Auth

Add a `torrents` tunnel section to `/etc/i2pd/tunnels.conf` (or `/etc/i2pd/tunnels.conf.d/torrents.conf`):

```ini
[torrents]
type = torrents
torrentsdir = /var/lib/i2pd/torrents
keys = torrents-keys.dat
dht = true
web = true
rpcaddress = 127.0.0.1
rpcport = 9091
rpcauth = true
rpcuser = i2p
rpcpass = sha256:<salt>:<64-hex-sha256>
```

* Open `http://127.0.0.1:9091/web/` in your browser (visiting `/web` redirects automatically to `/web/`).
* `rpcpass` accepts either a plaintext password or a salted SHA-256 hash (`sha256:<salt>:<hex>` where `hash = SHA256(salt + password)`). You can generate a ready-to-paste `tunnels.conf` snippet offline using the **RPC / Pass** button inside the Web UI, or from the shell:
  ```bash
  SALT=$(openssl rand -hex 8)
  PASS="your-strong-password"
  echo "rpcpass = sha256:${SALT}:$(printf '%s' "${SALT}${PASS}" | sha256sum | awk '{print $1}')"
  ```
* External Transmission-compatible clients (`transmission-remote`, `transgui`, `tremc`, Sonarr/Radarr) connect to `http://127.0.0.1:9091/rpc` using standard HTTP Basic Auth with your username and plaintext password.

---

## Building from Source

### Dependencies (Debian 13 / Ubuntu)

```bash
sudo apt install build-essential debhelper dpkg-dev quilt \
  libboost-program-options-dev libboost-json-dev libboost-url-dev \
  libminiupnpc-dev libssl-dev zlib1g-dev
```

### Build Binary & Run Tests

```bash
make -j"$(nproc)" USE_UPNP=yes
make -C tests -j"$(nproc)" run
```

### Build Debian 13 `.deb` Packages (`amd64` & `arm64`)

```bash
# Apply Debian UPnP patch and build native amd64 .deb
QUILT_PATCHES=debian/patches quilt push -a
dpkg-buildpackage -b -us -uc -j"$(nproc)"

# Cross-build arm64 .deb on amd64 Debian 13
sudo dpkg --add-architecture arm64 && sudo apt update
sudo apt install crossbuild-essential-arm64 \
  libboost-program-options-dev:arm64 libboost-json-dev:arm64 libboost-url-dev:arm64 \
  libminiupnpc-dev:arm64 libssl-dev:arm64 zlib1g-dev:arm64
CXX=aarch64-linux-gnu-g++ CC=aarch64-linux-gnu-gcc AR=aarch64-linux-gnu-ar \
  dpkg-buildpackage -a arm64 -b -us -uc -j"$(nproc)"
```

---

## Links & Documentation

* **Releases & Packages:** [github.com/benerages/i2pd/releases](https://github.com/benerages/i2pd/releases)
* **Issues:** [github.com/benerages/i2pd/issues](https://github.com/benerages/i2pd/issues)
* **Example Config:** [contrib/i2pd.conf](https://github.com/benerages/i2pd/blob/openssl/contrib/i2pd.conf) & [contrib/tunnels.conf](https://github.com/benerages/i2pd/blob/openssl/contrib/tunnels.conf)
* **Upstream Project & Docs:** [PurpleI2P/i2pd](https://github.com/PurpleI2P/i2pd) · [i2pd.readthedocs.io](https://i2pd.readthedocs.io/en/latest/) · [I2P Specifications](https://geti2p.net/spec)

## License

This project is licensed under the BSD 3-clause license — see [LICENSE](https://github.com/benerages/i2pd/blob/openssl/LICENSE).
