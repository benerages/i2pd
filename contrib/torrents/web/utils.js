(() => {
    "use strict";

    // Pure-JS SHA-256 fallback so password hashing works even over plain HTTP LAN / I2P origins
    function sha256Fallback(str) {
        const bytes = new TextEncoder().encode(str);
        const K = [
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
        ];
        const H = [0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19];
        const bitLen = bytes.length * 8;
        const padLen = ((bytes.length + 9 + 63) & ~63);
        const buf = new Uint8Array(padLen);
        buf.set(bytes);
        buf[bytes.length] = 0x80;
        const view = new DataView(buf.buffer);
        view.setUint32(padLen - 8, Math.floor(bitLen / 0x100000000), false);
        view.setUint32(padLen - 4, bitLen >>> 0, false);

        const W = new Uint32Array(64);
        for (let off = 0; off < padLen; off += 64) {
            for (let i = 0; i < 16; i++) W[i] = view.getUint32(off + i * 4, false);
            for (let i = 16; i < 64; i++) {
                const s0 = ((W[i - 15] >>> 7) | (W[i - 15] << 25)) ^ ((W[i - 15] >>> 18) | (W[i - 15] << 14)) ^ (W[i - 15] >>> 3);
                const s1 = ((W[i - 2] >>> 17) | (W[i - 2] << 15)) ^ ((W[i - 2] >>> 19) | (W[i - 2] << 13)) ^ (W[i - 2] >>> 10);
                W[i] = (W[i - 16] + s0 + W[i - 7] + s1) >>> 0;
            }
            let [a, b, c, d, e, f, g, h] = H;
            for (let i = 0; i < 64; i++) {
                const S1 = ((e >>> 6) | (e << 26)) ^ ((e >>> 11) | (e << 21)) ^ ((e >>> 25) | (e << 7));
                const ch = (e & f) ^ (~e & g);
                const temp1 = (h + S1 + ch + K[i] + W[i]) >>> 0;
                const S0 = ((a >>> 2) | (a << 30)) ^ ((a >>> 13) | (a << 19)) ^ ((a >>> 22) | (a << 10));
                const maj = (a & b) ^ (a & c) ^ (b & c);
                const temp2 = (S0 + maj) >>> 0;
                h = g; g = f; f = e; e = (d + temp1) >>> 0;
                d = c; c = b; b = a; a = (temp1 + temp2) >>> 0;
            }
            H[0] = (H[0] + a) >>> 0; H[1] = (H[1] + b) >>> 0; H[2] = (H[2] + c) >>> 0; H[3] = (H[3] + d) >>> 0;
            H[4] = (H[4] + e) >>> 0; H[5] = (H[5] + f) >>> 0; H[6] = (H[6] + g) >>> 0; H[7] = (H[7] + h) >>> 0;
        }
        return H.map(v => v.toString(16).padStart(8, "0")).join("");
    }

    function encodeBasicAuth(user, pass) {
        const bytes = new TextEncoder().encode(`${user}:${pass}`);
        let bin = "";
        for (let i = 0; i < bytes.length; i++) bin += String.fromCharCode(bytes[i]);
        return `Basic ${btoa(bin)}`;
    }

    // Older versions kept the Basic credentials in Web Storage (readable by any script on the page): purge them
    const LEGACY_AUTH_KEY = `i2pd_torrents_auth:${window.location.pathname}`;
    try {
        sessionStorage.removeItem(LEGACY_AUTH_KEY);
        localStorage.removeItem(LEGACY_AUTH_KEY);
    } catch (_) { /* storage disabled */ }

    async function sessionCall(method, { auth = null, body = null } = {}) {
        const headers = { "X-Requested-With": "i2pd-web" };
        if (auth) headers["Authorization"] = auth;
        if (body !== null) headers["Content-Type"] = "application/json";
        const res = await fetch(`${util.rpc.endpoint}/session`, {
            method,
            headers,
            credentials: "same-origin",
            cache: "no-store",
            body: body !== null ? JSON.stringify(body) : undefined
        });
        if (!res.ok) {
            const err = new Error(`HTTP ${res.status} ${res.statusText}`);
            err.status = res.status;
            throw err;
        }
        return res.json();
    }

    // where to go after sign-in: own views only
    const VIEW = /^#\/(settings\/[a-z]+)?$/;
    const RETURN_KEY = "i2pd_torrents_return", REASON_KEY = "i2pd_torrents_reason";

    function take(key) {
        try {
            const value = sessionStorage.getItem(key);
            sessionStorage.removeItem(key);
            return value;
        } catch (_) {
            return null;
        }
    }

    function put(key, value) {
        try { sessionStorage.setItem(key, value); } catch (_) { /* storage disabled */ }
    }

    window.util = {
        store: { take, put },

        // creates an element. Text always stays text
        h(tag, props = {}, ...children) {
            const e = document.createElement(tag);
            for (const [key, value] of Object.entries(props)) {
                if (value === undefined || value === null || value === false) continue;
                if (key === "class") e.className = value;
                else if (key === "data") for (const [k, v] of Object.entries(value)) e.dataset[k] = v;
                else if (key.startsWith("on")) e.addEventListener(key.slice(2), value);
                else if (key in e && key !== "list") e[key] = value;
                else e.setAttribute(key, value === true ? "" : value);
            }
            e.append(...children.flat().filter(c => c !== null && c !== undefined && c !== false));
            return e;
        },

        // replaces the content, but the focused control and its text selection stay (found by data-key)
        replace(container, ...children) {
            const active = container.contains(document.activeElement) ? document.activeElement : null;
            const key = active?.dataset.key;
            const range = key && active.matches("input[type=text], textarea") ? [active.selectionStart, active.selectionEnd] : null;
            container.replaceChildren(...children.filter(Boolean));
            if (!key) return;
            const next = container.querySelector(`[data-key="${CSS.escape(key)}"]`);
            next?.focus({ preventScroll: true });
            if (next && range) next.setSelectionRange(...range);
        },

        // Areas which cover the page. Ordinary elements on purpose, the native ones use the browser's
        // top layer and password managers fight for that place
        panel: {
            current: null,
            open(el, { focus = null, onClose = null } = {}) {
                if (this.current) this.close();
                this.current = { el, onClose, back: document.activeElement };
                document.getElementById("app").inert = true;
                el.hidden = false;
                (focus || el.querySelector("[data-close]")).focus();
            },
            close() {
                if (!this.current) return;
                const { el, onClose, back } = this.current;
                this.current = null;
                el.hidden = true;
                document.getElementById("app").inert = false;
                if (back?.isConnected && back.checkVisibility()) back.focus();
                else document.getElementById("btn-add").focus();
                onClose?.();
            }
        },

        settings: {
            data: null, // null if i2pd doesn't support it
            async load() {
                const res = await util.rpc.request("i2pd-settings-get");
                this.data = res.result === "success" ? res.arguments : null;
                window.dispatchEvent(new Event("i2pd-settings"));
            },
            async set(values) { // returns errors by field, or null
                const res = await util.rpc.request("i2pd-settings-set", values);
                if (res.result !== "success") {
                    if (res.arguments?.errors) return res.arguments.errors;
                    throw new Error(res.result);
                }
                this.data = res.arguments;
                window.dispatchEvent(new Event("i2pd-settings"));
                return null;
            }
        },

        auth: {
            leaving: false,
            toLogin(reason = "") {
                if (this.leaving) return;
                this.leaving = true;
                if (VIEW.test(location.hash) && reason !== "signed-out") put(RETURN_KEY, location.hash);
                if (reason) put(REASON_KEY, reason);
                location.replace("./login.html");
            },
            takeReason() { return take(REASON_KEY); },
            toView() {
                const view = take(RETURN_KEY);
                location.replace(`./${view && VIEW.test(view) ? view : ""}`);
            },
            // the session lives in an HttpOnly, SameSite=Strict cookie: scripts never see credentials or token
            async status() {
                return sessionCall("GET");
            },
            async login(user, pass, remember = false) {
                await sessionCall("POST", { auth: encodeBasicAuth(user, pass), body: { remember: Boolean(remember) } });
            },
            async logout() {
                await sessionCall("DELETE");
            },
            async sha256Hex(str) {
                if (window.crypto?.subtle) {
                    const data = new TextEncoder().encode(str);
                    const hash = await window.crypto.subtle.digest("SHA-256", data);
                    return Array.from(new Uint8Array(hash), b => b.toString(16).padStart(2, "0")).join("");
                }
                return sha256Fallback(str);
            },
            randomHex(bytesLen = 8) {
                const arr = new Uint8Array(bytesLen);
                if (window.crypto?.getRandomValues) window.crypto.getRandomValues(arr);
                else for (let i = 0; i < bytesLen; i++) arr[i] = Math.floor(Math.random() * 256);
                return Array.from(arr, b => b.toString(16).padStart(2, "0")).join("");
            },
            randomPassword(len = 24) {
                const chars = "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789-_!@#%";
                const arr = new Uint8Array(len);
                if (window.crypto?.getRandomValues) window.crypto.getRandomValues(arr);
                else for (let i = 0; i < len; i++) arr[i] = Math.floor(Math.random() * 256);
                return Array.from(arr, b => chars[b % chars.length]).join("");
            }
        },

        copy: {
            async text(text) {
                if (!text) return false;
                if (navigator.clipboard?.writeText) {
                    try {
                        await navigator.clipboard.writeText(text);
                        return true;
                    } catch (_) {
                        // fallback below
                    }
                }
                const ta = document.createElement("textarea");
                ta.value = text;
                ta.className = "offscreen-copy";
                document.body.appendChild(ta);
                ta.select();
                let ok = false;
                try {
                    ok = document.execCommand("copy");
                } finally {
                    ta.remove();
                }
                return ok;
            }
        },

        fmt: {
            speed(bps) {
                if (!Number.isFinite(bps) || bps <= 0) return "0 B/s";
                const units = ["B/s", "KiB/s", "MiB/s", "GiB/s", "TiB/s"];
                const i = Math.min(Math.floor(Math.log(bps) / Math.log(1024)), units.length - 1);
                return `${(bps / (1024 ** i)).toFixed(i === 0 ? 0 : 1)} ${units[i]}`;
            },
            size(bytes) {
                if (!Number.isFinite(bytes) || bytes <= 0) return "0 B";
                const units = ["B", "KiB", "MiB", "GiB", "TiB", "PiB"];
                const i = Math.min(Math.floor(Math.log(bytes) / Math.log(1024)), units.length - 1);
                return `${(bytes / (1024 ** i)).toFixed(i === 0 ? 0 : 2)} ${units[i]}`;
            },
            ratio(downloaded, uploaded) {
                if (!Number.isFinite(uploaded) || uploaded <= 0) return "0.00";
                if (!Number.isFinite(downloaded) || downloaded <= 0) return "∞";
                return (uploaded / downloaded).toFixed(2);
            },
            eta(torrent) {
                const speed = torrent.rateDownload || 0;
                const remaining = Math.max(0, (torrent.totalSize || 0) * (1 - (torrent.percentDone || 0)));
                if (torrent.status === 0 || speed <= 0 || remaining <= 0) return "–";
                const sec = remaining / speed;
                if (sec < 60) return `${Math.ceil(sec)}s`;
                if (sec < 3600) return `${Math.floor(sec / 60)}m ${Math.floor(sec % 60)}s`;
                if (sec < 86400) return `${(sec / 3600).toFixed(1)}h`;
                return `${(sec / 86400).toFixed(1)}d`;
            },
            status(torrent) {
                if ((torrent.metadataPercentComplete ?? 1) < 1 && torrent.status > 0) {
                    return { label: "Metadata", cls: "is-checking" };
                }
                switch (torrent.status) {
                    case 0: return { label: "Stopped", cls: "is-stopped" };
                    case 1: return { label: "Verify queued", cls: "is-checking" };
                    case 2: return { label: "Verifying", cls: "is-checking" };
                    case 3: return { label: "Queued", cls: "is-downloading" };
                    case 4: return { label: "Downloading", cls: "is-downloading" };
                    case 5: return { label: "Seed queued", cls: "is-seeding" };
                    case 6: return { label: "Seeding", cls: "is-seeding" };
                    default: return { label: `Status ${torrent.status}`, cls: "is-stopped" };
                }
            },
            relativeTime(unixSec) {
                if (!unixSec) return "Never";
                const diff = Math.floor(Date.now() / 1000) - unixSec;
                if (diff < 0) return `in ${Math.abs(diff)}s`;
                if (diff < 60) return `${diff}s ago`;
                if (diff < 3600) return `${Math.floor(diff / 60)}m ago`;
                if (diff < 86400) return `${Math.floor(diff / 3600)}h ago`;
                return `${Math.floor(diff / 86400)}d ago`;
            }
        },

        rpc: {
            endpoint: "../rpc",
            onUnauthorized: null,

            fullEndpointUrl() {
                return new URL(this.endpoint, window.location.href).href;
            },

            // the same, but everything except success is an error
            async call(method, args) {
                const res = await this.request(method, args);
                if (res?.result !== "success") throw new Error(res?.result || "No answer");
                return res.arguments || {};
            },

            async request(method, args = {}) {
                const headers = {
                    "Content-Type": "application/json",
                    "X-Requested-With": "i2pd-web"
                };

                const res = await fetch(this.endpoint, {
                    method: "POST",
                    headers,
                    credentials: "same-origin",
                    cache: "no-store",
                    body: JSON.stringify({ method, arguments: args })
                });

                if (res.status === 401) {
                    this.onUnauthorized?.();
                    const err = new Error("Authentication required");
                    err.status = 401;
                    throw err;
                }

                if (!res.ok) {
                    const text = await res.text().catch(() => "");
                    const err = new Error(`HTTP ${res.status} ${res.statusText}`);
                    err.details = text;
                    err.status = res.status;
                    throw err;
                }

                return res.json();
            },

            session: () => util.rpc.call("session-get"),
            stats: () => util.rpc.call("session-stats"),
            dhtStats: () => util.rpc.call("dht-stats", { fields: ["numNodes", "numBuckets", "numTorrents", "numHeardFrom", "numFailedPeers"] }),
            dhtHashes: () => util.rpc.call("dht-stats", { fields: ["torrentHashes"] }),

            torrent: {
                fields: [
                    "id", "name", "status", "isPrivate", "error", "errorString",
                    "pieces", "pieceCount", "pieceSize", "piecesAvailable",
                    "rateDownload", "rateUpload",
                    "downloadedEver", "uploadedEver",
                    "totalSize", "haveValid", "percentDone",
                    "files", "fileStats", "peers", "trackers", "trackerStats",
                    "magnetLink", "hashString", "metadataPercentComplete"
                ],
                get() { return util.rpc.call("torrent-get", { fields: this.fields }); },
                start: ids => util.rpc.call("torrent-start", { ids }),
                stop: ids => util.rpc.call("torrent-stop", { ids }),
                verify: ids => util.rpc.call("torrent-verify", { ids }),
                reannounce: ids => util.rpc.call("torrent-reannounce", { ids }),
                addTracker: (ids, url) => util.rpc.call("torrent-set", { ids, trackerAdd: [url] }),
                addUrl: url => util.rpc.call("torrent-add", { filename: url }),
                addFile: b64 => util.rpc.call("torrent-add", { metainfo: b64 }),
                remove: (ids, withFiles) => util.rpc.call("torrent-remove", {
                    ids: ids.length === 1 ? ids[0] : ids,
                    "delete-local-data": Boolean(withFiles)
                })
            }
        },

        bitfield: {
            decode(b64) {
                if (!b64) return null;
                try {
                    const bin = window.atob(b64);
                    const out = new Uint8Array(bin.length);
                    for (let i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
                    return out;
                } catch (_) {
                    return null;
                }
            },

            pieces(pieceCount, haveB64, availB64) {
                const have = this.decode(haveB64);
                const avail = this.decode(availB64);
                if (!pieceCount || !have) return [];
                const res = new Array(pieceCount);
                for (let i = 0; i < pieceCount; i++) {
                    const mask = 0x80 >> (i & 7);
                    const idx = i >> 3;
                    if (have[idx] & mask) res[i] = 2; // downloaded
                    else if (!avail || (avail[idx] & mask)) res[i] = 1; // available
                    else res[i] = 0; // unavailable
                }
                return res;
            },

            stats(pieces) {
                let have = 0, avail = 0, missing = 0;
                for (let i = 0; i < pieces.length; i++) {
                    if (pieces[i] === 2) have++;
                    else if (pieces[i] === 1) avail++;
                    else missing++;
                }
                return { have, avail, missing };
            },

            // piece map of one torrent for the list: every column shows how much of its part is there
            strip(torrent) {
                const WIDTH = 200;
                const pieces = this.pieces(torrent.pieceCount, torrent.pieces, torrent.piecesAvailable);
                const percent = Math.max(0, Math.min(1, torrent.percentDone || 0));
                const styles = getComputedStyle(document.documentElement);
                const color = name => styles.getPropertyValue(name).trim();
                const canvas = util.h("canvas", { class: "strip", width: WIDTH, height: 1, role: "img", "aria-label": `${(percent * 100).toFixed(1)}% complete` });
                const ctx = canvas.getContext("2d");
                const have = color(torrent.status === 0 ? "--strip-stopped" : percent >= 1 ? "--strip-done" : "--strip-have");
                if (percent >= 1 || !pieces.length) {
                    ctx.fillStyle = have;
                    ctx.fillRect(0, 0, Math.round(WIDTH * percent), 1);
                    return canvas;
                }
                const none = color("--strip-none");
                for (let x = 0; x < WIDTH; x++) {
                    const start = Math.floor(x * pieces.length / WIDTH);
                    const end = Math.max(start + 1, Math.floor((x + 1) * pieces.length / WIDTH));
                    let done = 0, missing = 0;
                    for (let i = start; i < end; i++) {
                        if (pieces[i] === 2) done++;
                        else if (pieces[i] === 0) missing++;
                    }
                    if (missing && torrent.status !== 0) {
                        ctx.globalAlpha = missing / (end - start);
                        ctx.fillStyle = none;
                        ctx.fillRect(x, 0, 1, 1);
                    }
                    if (done) {
                        ctx.globalAlpha = done / (end - start);
                        ctx.fillStyle = have;
                        ctx.fillRect(x, 0, 1, 1);
                    }
                }
                return canvas;
            },

            draw(pieces, width, gridMode) {
                const canvas = document.createElement("canvas");
                canvas.className = "piece-canvas";
                const w = Math.max(240, Math.floor(width || 600));
                const ctx = canvas.getContext("2d");
                const styles = getComputedStyle(document.documentElement);
                const colHave = styles.getPropertyValue("--strip-have").trim();
                const colAvail = styles.getPropertyValue("--strip-avail").trim();
                const colMiss = styles.getPropertyValue("--strip-none").trim();

                if (!gridMode) {
                    canvas.width = w;
                    canvas.height = 18;
                    const step = pieces.length / w;
                    for (let x = 0; x < w; x++) {
                        const start = Math.floor(x * step);
                        const end = Math.max(start + 1, Math.floor((x + 1) * step));
                        let hasMiss = false, hasAvail = false, hasHave = false;
                        for (let j = start; j < end && j < pieces.length; j++) {
                            if (pieces[j] === 2) hasHave = true;
                            else if (pieces[j] === 1) hasAvail = true;
                            else hasMiss = true;
                        }
                        ctx.fillStyle = hasHave && !hasAvail && !hasMiss
                            ? colHave
                            : hasMiss && !hasHave
                                ? colMiss
                                : hasHave ? colHave : colAvail;
                        ctx.fillRect(x, 0, 1, canvas.height);
                    }
                } else {
                    const cell = pieces.length > 4000 ? 4 : pieces.length > 1200 ? 6 : 9;
                    const gap = cell > 4 ? 1 : 0;
                    const cols = Math.max(1, Math.floor(w / (cell + gap)));
                    const rows = Math.ceil(pieces.length / cols);
                    canvas.width = cols * (cell + gap);
                    canvas.height = Math.max(18, rows * (cell + gap));
                    for (let i = 0; i < pieces.length; i++) {
                        const c = i % cols;
                        const r = Math.floor(i / cols);
                        ctx.fillStyle = pieces[i] === 2 ? colHave : pieces[i] === 1 ? colAvail : colMiss;
                        ctx.fillRect(c * (cell + gap), r * (cell + gap), cell, cell);
                    }
                }
                return canvas;
            }
        }
    };
})();
