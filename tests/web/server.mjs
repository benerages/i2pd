// Serves contrib/torrents/web with the same paths and headers as i2pd, in front of a fake RPC
import http from "node:http";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "../..");
export const WEB = path.join(ROOT, "contrib/torrents/web");
const MIME = { ".html": "text/html; charset=utf-8", ".js": "application/javascript; charset=utf-8", ".css": "text/css; charset=utf-8" };
const CSP = [...fs.readFileSync(path.join(ROOT, "libi2pd_client/TorrentsRPC.cpp"), "utf8")
    .match(/WEB_CSP =([^;]|;(?=[^\n]*"))*/)[0].matchAll(/"([^"]*)"/g)].map(m => m[1]).join("");
if (!CSP.includes("trusted-types")) throw new Error("CSP not found in TorrentsRPC.cpp");

const bits = (count, have) => {
    const b = Buffer.alloc(Math.ceil(count / 8));
    for (let i = 0; i < count; i++) if (have(i)) b[i >> 3] |= 0x80 >> (i & 7);
    return b.toString("base64");
};

export function torrent(id, name, { done = 1, status = done < 1 ? 4 : 6, down = 0, up = 0, peers = 0, error = "", isPrivate = false } = {}) {
    const size = 1.5e9 + id * 1e7, count = 400;
    const hash = id.toString(16).padStart(40, "a");
    return {
        id, name, status, isPrivate, error: error ? 3 : 0, errorString: error, pieceCount: count, pieceSize: 4194304,
        pieces: bits(count, i => i / count < done && (done === 1 || i % 7)), piecesAvailable: bits(count, i => i % 11),
        rateDownload: down, rateUpload: up, downloadedEver: size * done, uploadedEver: size / 3, totalSize: size, haveValid: size * done,
        percentDone: done, metadataPercentComplete: 1, hashString: hash, magnetLink: `magnet:?xt=urn:btih:${hash}`,
        files: [{ name: `${name}/a.bin`, length: size, bytesCompleted: size * done }], fileStats: [{ bytesCompleted: size * done }],
        peers: Array.from({ length: peers }, (_, i) => ({ address: `peer${i}`, clientName: "I2PSnark", progress: 0.5, rateToClient: 1000 * i, rateToPeer: 0, flagStr: "D" })),
        trackers: [], trackerStats: [{ announce: "http://tracker2.postman.i2p/announce.php", host: "tracker2.postman.i2p", lastAnnounceResult: "Success",
            lastAnnounceSucceeded: true, seederCount: 12, leecherCount: 3, lastAnnounceTime: Math.floor(Date.now() / 1000) - 90 }]
    };
}

export const defaultSettings = () => ({
    "data-directory": "/var/lib/i2pd/downloads", "dht-enabled": true, "use-open-trackers": false,
    trackers: [
        { name: "Postman", website: "http://tracker2.postman.i2p/", announce: "http://tracker2.postman.i2p/announce.php", type: "standard" },
        { name: "DgTrack", website: "http://opentracker.dg2.i2p/", announce: "http://w7tpbzncbcocrqtwwm3nezhnnsw4ozadvi2hmvzdhrqzfxfum7wa.b32.i2p/a", type: "standard" }
    ],
    "inbound-quantity": 5, "outbound-quantity": 5, "inbound-length": 3, "outbound-length": 3, "i2cp-options": {},
    "files-readable": false, "auto-start": true, "start-added": true, "startup-delay": 0, "uploader-limit": 0, "up-limit": 0, "down-limit": 0,
    theme: "system", "refresh-seconds": 5, "page-size": 50, "smart-sorting": false, "collapsible-panels": true
});

// options: auth, torrents, settings, readOnly, problems, check (values) -> errors, supported
export async function startServer(options = {}) {
    const o = { auth: false, torrents: [], settings: {}, readOnly: {}, problems: [], check: () => ({}), supported: true, ...options };
    const state = { options: o, torrents: o.torrents, sessions: new Set(), calls: [], changed: { ...o.settings }, restart: [], failing: false, downloadSpeed: 122880 };
    const sid = req => /sid=(\w+)/.exec(req.headers.cookie || "")?.[1];

    const settings = () => ({
        values: { ...defaultSettings(), ...state.changed },
        origins: Object.fromEntries(Object.keys(defaultSettings()).map(k => [k, k in state.changed ? "file" : k === "data-directory" ? "tunnels.conf" : "default"])),
        "restart-required": state.restart, problems: o.problems, "read-only": o.readOnly
    });
    const methods = {
        "torrent-get": () => ({ torrents: state.torrents }),
        "session-get": () => ({ "dht-enabled": settings().values["dht-enabled"], "download-dir": "/var/lib/i2pd/downloads", "download-dir-free-space": 5e11, "i2pd-seconds-to-start": o.secondsToStart || 0 }),
        "session-stats": () => ({ "current-stats": { downloadSpeed: state.downloadSpeed, uploadSpeed: 40960, downloadedBytes: 5e9, uploadedBytes: 1e9 } }),
        "dht-stats": a => a.fields?.includes("torrentHashes") ? { torrentHashes: ["ab".repeat(20)] } : { supported: settings().values["dht-enabled"], numNodes: 143, numTorrents: 1 },
        "torrent-remove": a => { const ids = [a.ids].flat(); state.torrents = state.torrents.filter(t => !ids.includes(t.id)); return {}; },
        "torrent-add": () => { const id = state.torrents.length + 1; state.torrents.push(torrent(id, `added ${id}`)); return {}; }
    };
    const rpc = ({ method, arguments: args = {} }) => {
        if (method.startsWith("i2pd-settings-")) {
            if (!o.supported) return { result: "Method not found", arguments: {} };
            if (method.endsWith("set")) {
                const errors = o.check(args);
                if (Object.keys(errors).length) return { result: "invalid settings", arguments: { errors } };
                for (const [k, v] of Object.entries(args)) {
                    if (v === null) delete state.changed[k]; else state.changed[k] = v;
                    if (k === "data-directory" || k === "i2cp-options") state.restart = [k];
                }
            }
            return { result: "success", arguments: settings() };
        }
        return { result: "success", arguments: methods[method]?.(args) || {} };
    };

    const server = http.createServer((req, res) => {
        const url = new URL(req.url, "http://x");
        const send = (code, body, headers = {}) => { res.writeHead(code, headers); res.end(body); };
        const json = (code, body, headers = {}) => send(code, JSON.stringify(body), { "Content-Type": "application/json", ...headers });
        if (url.pathname.startsWith("/web/")) {
            const file = path.join(WEB, url.pathname.slice(5) || "index.html");
            if (!file.startsWith(WEB) || !fs.existsSync(file)) return send(404, "");
            return send(200, fs.readFileSync(file), { "Content-Type": MIME[path.extname(file)], "Content-Security-Policy": CSP, "Cache-Control": "no-cache" });
        }
        let body = "";
        req.on("data", d => body += d);
        req.on("end", async () => {
            const authenticated = !o.auth || state.sessions.has(sid(req));
            if (url.pathname === "/rpc/session") {
                if (req.method === "GET") return json(200, { authRequired: o.auth, authenticated });
                if (req.headers["x-requested-with"] !== "i2pd-web") return json(403, {});
                if (req.method === "DELETE") { state.sessions.delete(sid(req)); return json(200, {}); }
                if (o.lockedOut) return json(429, {});
                if (req.headers.authorization !== `Basic ${Buffer.from("i2p:secret").toString("base64")}`) return json(401, {});
                const id = `s${state.sessions.size + 1}${Date.now()}`;
                if (!o.cookiesBlocked) state.sessions.add(id);
                return json(200, { result: "success" }, { "Set-Cookie": `sid=${id}; Path=/; HttpOnly; SameSite=Strict` });
            }
            if (url.pathname !== "/rpc" || req.method !== "POST") return json(404, {});
            if (!authenticated) return json(401, {});
            if (state.failing) return send(500, "broken");
            const request = JSON.parse(body);
            state.calls.push(request);
            const response = rpc(request); // what is true now, even if it arrives later
            if (await state.hold?.(request.method) === "fail") return send(500, "broken");
            json(200, response);
        });
    });
    await new Promise(r => server.listen(Number(options.port) || 0, "127.0.0.1", r));
    state.url = `http://127.0.0.1:${server.address().port}/web/`;
    // the next answer to this method waits until release() is called
    state.holdNext = method => {
        const held = {};
        held.arrived = new Promise(arrived => {
            state.hold = m => {
                if (m !== method) return undefined;
                state.hold = null;
                arrived();
                return new Promise(r => { held.release = r; });
            };
        });
        return held;
    };
    state.sent = method => state.calls.filter(c => c.method === method).map(c => c.arguments);
    state.close = () => { server.closeAllConnections(); return new Promise(r => server.close(r)); };
    return state;
}
