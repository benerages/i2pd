// Torrent view, and everything around it: session, navigation, refreshing
(() => {
    "use strict";
    const { h } = util;
    const $ = id => document.getElementById(id);
    const COLLAPSED_KEY = "i2pd_torrents_collapsed";

    const state = {
        torrents: [],
        session: null,
        selected: new Set(),
        activeId: null,
        detailTab: "overview",
        pieceGrid: false,
        trackerInput: "",
        filter: "all",
        search: "",
        sort: { col: "id", asc: true },
        page: 0,
        view: null, // "" for torrents or area of settings
        timer: null,
        refreshing: false,
        disconnected: false,
        deleteIds: [],
        collapsed: new Set()
    };
    try { state.collapsed = new Set(JSON.parse(localStorage.getItem(COLLAPSED_KEY) || "[]")); } catch (_) { /* storage disabled or broken */ }

    const setting = (name, fallback) => util.settings.data?.values[name] ?? fallback;

    // --- Messages ---
    function toast(message, type = "info") {
        const div = h("div", { class: `toast ${type}` }, message);
        $("toast-stack").append(div);
        setTimeout(() => div.remove(), type === "error" ? 8000 : 3500);
    }
    window.app = { toast };

    function showError(message = "", details = "") {
        $("error").hidden = !message;
        $("error-message").textContent = message;
        $("error-details").textContent = details;
        $("error-details").hidden = !details;
    }
    $("error-dismiss").addEventListener("click", () => showError());

    window.addEventListener("error", ev => showError(`Script error: ${ev.message}`, `${ev.filename}:${ev.lineno}`));
    window.addEventListener("unhandledrejection", ev => {
        if (ev.reason?.status !== 401) showError(`Error: ${ev.reason?.message || ev.reason}`, ev.reason?.details || "");
    });

    // runs an action of the user and tells how it went
    async function attempt(action, done) {
        try {
            await action();
            if (done) toast(done, "success");
            return true;
        } catch (err) {
            if (err.status !== 401) toast(err.message, "error");
            return false;
        }
    }

    function renderNotices() {
        const { problems = [], "restart-required": restart = [] } = util.settings.data || {};
        util.replace($("notices"),
            ...problems.map(text => h("p", { class: "notice bad" }, text)),
            restart.length && h("p", { class: "notice" }, `Restart i2pd to use the new value of: ${restart.map(settingsView.label).join(", ")}`));
    }

    // --- Selection, filter, order ---
    const actionIds = () => state.selected.size ? [...state.selected] : state.activeId ? [state.activeId] : [];

    function matches(t, filter) {
        const complete = (t.percentDone || 0) >= 1;
        switch (filter) {
            case "downloading": return t.status === 3 || t.status === 4 || (t.status > 0 && !complete);
            case "seeding": return t.status === 5 || t.status === 6 || (t.status > 0 && complete);
            case "stopped": return t.status === 0;
            default: return true;
        }
    }

    const COLUMNS = [ // key, label, value to sort by
        ["id", "Added", t => t.id],
        ["name", "Name", t => setting("smart-sorting", false) ? t.name?.replace(/^(the|an?)[\s._-]+/i, "") : t.name],
        ["percentDone", "Progress", t => t.percentDone],
        ["status", "Status", t => t.status],
        ["size", "Size", t => t.totalSize],
        ["rateDownload", "Down", t => t.rateDownload],
        ["rateUpload", "Up", t => t.rateUpload],
        ["ratio", "Ratio", t => t.downloadedEver > 0 ? t.uploadedEver / t.downloadedEver : t.uploadedEver > 0 ? 1e9 : 0],
        ["eta", "Time left", t => t.rateDownload > 0 ? (t.totalSize || 0) * (1 - (t.percentDone || 0)) / t.rateDownload : 1e15],
        ["peers", "Peers", t => (t.peers || []).length]
    ];

    const BIGGEST_FIRST = ["percentDone", "size", "rateDownload", "rateUpload", "ratio", "peers"]; // on phones, where nothing turns it around

    function found() {
        const q = state.search.trim().toLowerCase();
        const value = COLUMNS.find(c => c[0] === state.sort.col)[2];
        const dir = state.sort.asc ? 1 : -1;
        return state.torrents
            .filter(t => matches(t, state.filter) && (!q || (t.name || "").toLowerCase().includes(q) || (t.hashString || "").toLowerCase().includes(q)))
            .sort((a, b) => dir * (state.sort.col === "name"
                ? String(value(a) || "").localeCompare(String(value(b) || ""))
                : (value(a) || 0) - (value(b) || 0)) || a.id - b.id);
    }

    function onPage(list = found()) {
        const size = setting("page-size", 50);
        state.page = Math.max(0, Math.min(state.page, Math.ceil(list.length / size) - 1));
        return list.slice(state.page * size, (state.page + 1) * size);
    }

    function sortBy(col, asc = state.sort.col === col ? !state.sort.asc : true) {
        state.sort = { col, asc };
        state.page = 0;
        renderList();
    }

    // --- List ---
    function renderList() {
        document.querySelectorAll("[data-count]").forEach(e => { e.textContent = state.torrents.filter(t => matches(t, e.dataset.count)).length; });
        const list = found(), rows = onPage(list);
        renderSelection();
        renderToolbar();

        const size = setting("page-size", 50);
        $("pager").hidden = list.length <= size;
        $("page-info").textContent = `${state.page * size + 1}–${state.page * size + rows.length} of ${list.length}`;
        $("page-prev").disabled = state.page === 0;
        $("page-next").disabled = (state.page + 1) * size >= list.length;

        if (!rows.length) {
            util.replace($("torrents"), h("div", { class: "empty-state" }, state.torrents.length
                ? [h("h2", {}, "No torrent matches"), h("p", {}, "Clear the search or show all torrents."),
                    h("button", { type: "button", onclick: showAll }, "Show all")]
                : [h("h2", {}, "No torrents yet"), h("p", {}, "Add a magnet link or drop .torrent files on this page."),
                    h("button", { type: "button", class: "primary", onclick: openAdd }, "Add torrent")]));
            return;
        }

        const all = h("input", { type: "checkbox", "data-key": "check-all", "aria-label": "Select all on this page",
            checked: rows.every(t => state.selected.has(t.id)), onchange: ev => {
                rows.forEach(t => ev.target.checked ? state.selected.add(t.id) : state.selected.delete(t.id));
                renderList();
            } });
        const head = ([key, label]) => h("th", { "data-sort": key, class: `cell-${key}`, scope: "col",
            "aria-sort": state.sort.col === key ? (state.sort.asc ? "ascending" : "descending") : null },
        h("button", { type: "button", "data-key": `sort-${key}`, onclick: () => sortBy(key) }, key === "id" ? "#" : label));
        util.replace($("torrents"), h("table", { class: "torrents" },
            h("thead", {}, h("tr", {}, h("th", { class: "cell-check" }, all), COLUMNS.filter(c => c[0] !== "status").map(head))),
            h("tbody", {}, rows.map(renderRow))));
    }

    function renderRow(t) {
        const status = util.fmt.status(t);
        const cell = (key, label, text, cls = "") => h("td", { class: `cell-${key} ${cls}`, "data-label": label }, text);
        const percent = `${((t.percentDone || 0) * 100).toFixed(1)}%`;
        return h("tr", { class: `torrent-row${state.selected.has(t.id) ? " selected" : ""}${state.activeId === t.id ? " active" : ""}`, "data-id": t.id },
            h("td", { class: "cell-check" }, h("input", { type: "checkbox", "data-key": `check-${t.id}`, "aria-label": `Select ${t.name}`,
                checked: state.selected.has(t.id), onchange: ev => {
                    if (ev.target.checked) state.selected.add(t.id);
                    else state.selected.delete(t.id);
                    renderList();
                } })),
            cell("id", "#", t.id),
            h("td", { class: "cell-name" },
                h("button", { type: "button", class: "torrent-name", "data-key": `name-${t.id}` }, t.name || t.hashString || `Torrent ${t.id}`),
                t.errorString && h("p", { class: "torrent-error" }, t.errorString)),
            h("td", { class: "cell-percentDone" }, util.bitfield.strip(t),
                h("span", { class: "progress-text" }, h("span", { class: status.cls }, status.label), h("span", {}, percent))),
            cell("size", "Size", util.fmt.size(t.totalSize)),
            cell("rateDownload", "Down", t.rateDownload > 0 ? util.fmt.speed(t.rateDownload) : "–", t.rateDownload > 0 ? "down" : "idle"),
            cell("rateUpload", "Up", t.rateUpload > 0 ? util.fmt.speed(t.rateUpload) : "–", t.rateUpload > 0 ? "up" : "idle"),
            cell("ratio", "Ratio", util.fmt.ratio(t.downloadedEver, t.uploadedEver)),
            cell("eta", "Time left", util.fmt.eta(t), util.fmt.eta(t) === "–" ? "idle" : ""),
            cell("peers", "Peers", (t.peers || []).length));
    }

    function renderSelection() {
        const ids = actionIds();
        $("selection-bar").hidden = !ids.length;
        document.body.classList.toggle("has-selection", ids.length > 0);
        if (ids.length)
            $("selection-count").textContent = state.selected.size ? `${ids.length} selected` : state.torrents.find(t => t.id === ids[0])?.name || "1 selected";
    }

    const isCollapsed = name => setting("collapsible-panels", true) && state.collapsed.has(name);
    function toggleCollapsed(name) {
        if (!state.collapsed.delete(name)) state.collapsed.add(name);
        try { localStorage.setItem(COLLAPSED_KEY, JSON.stringify([...state.collapsed])); } catch (_) { /* storage disabled */ }
    }

    function renderToolbar() {
        const collapsed = isCollapsed("filters");
        const active = [state.filter !== "all" && state.filter, state.search.trim() && `“${state.search.trim()}”`].filter(Boolean);
        const button = $("btn-toggle-filters");
        button.hidden = !setting("collapsible-panels", true);
        button.setAttribute("aria-expanded", String(!collapsed));
        // a hidden filter must not look like missing torrents
        button.textContent = collapsed && active.length ? `Filters: ${active.join(", ")}` : "Filters";
        $("filter-bar").hidden = collapsed;
        $("filter-tabs").querySelectorAll("[data-filter]").forEach(b => b.setAttribute("aria-pressed", String(b.dataset.filter === state.filter)));
        $("sort-select").value = state.sort.col;
    }

    function showAll() {
        state.filter = "all";
        state.search = $("search-input").value = "";
        renderList();
    }

    // --- Details ---
    function closeDetails() {
        state.activeId = null;
        renderDetails();
        renderList();
    }

    function renderDetails() {
        const t = state.torrents.find(x => x.id === state.activeId);
        $("details").hidden = !t;
        if (!t) {
            $("details").replaceChildren();
            return;
        }
        const collapsed = isCollapsed("details");
        const tabs = {
            overview: ["Overview", overviewTab],
            files: [`Files (${(t.files || []).length})`, filesTab],
            peers: [`Peers (${(t.peers || []).length})`, peersTab],
            trackers: [`Trackers (${(t.trackerStats || []).length})`, trackersTab]
        };
        util.replace($("details"),
            h("div", { class: "details-head" },
                h("h2", {}, t.name || t.hashString, t.isPrivate && h("span", { class: "badge", title: "Gets peers only from its own tracker" }, "Private")),
                setting("collapsible-panels", true) && h("button", { type: "button", id: "btn-toggle-details", class: "quiet toggle", "data-key": "toggle-details",
                    "aria-expanded": String(!collapsed), "aria-controls": "details-body", onclick: () => { toggleCollapsed("details"); renderDetails(); } }, "Details"),
                h("button", { type: "button", class: "quiet", "data-key": "close-details", title: "Close details (Esc)", onclick: closeDetails }, "Close")),
            !collapsed && h("div", { class: "details-body", id: "details-body" },
                h("div", { class: "tabs" }, Object.entries(tabs).map(([key, [label]]) => h("button", { type: "button", "data-tab": key, "data-key": `tab-${key}`,
                    "aria-pressed": String(key === state.detailTab), onclick: () => { state.detailTab = key; renderDetails(); } }, label))),
                h("div", { class: "tab-content" }, tabs[state.detailTab][1](t))));
    }

    function table(head, rows) { // head: [label, isNumber]
        return h("div", { class: "scroll" }, h("table", { class: "plain" },
            h("thead", {}, h("tr", {}, head.map(([label, num]) => h("th", { scope: "col", class: num ? "num" : null }, label)))),
            h("tbody", {}, rows.map(row => h("tr", {}, row.map((value, i) => h("td", { class: head[i][1] ? "num" : null }, value)))))));
    }
    const hint = text => h("p", { class: "hint" }, text);

    function overviewTab(t) {
        const pieces = util.bitfield.pieces(t.pieceCount, t.pieces, t.piecesAvailable);
        const st = util.bitfield.stats(pieces);
        const toggle = () => { state.pieceGrid = !state.pieceGrid; renderDetails(); };
        let map = null;
        if (pieces.length) {
            const canvas = util.bitfield.draw(pieces, Math.max(240, $("details").clientWidth - 34), state.pieceGrid);
            canvas.addEventListener("click", toggle);
            map = h("div", { class: "piece-map" },
                h("div", { class: "row" },
                    h("p", {}, `${t.pieceCount} pieces of ${util.fmt.size(t.pieceSize)}: `,
                        h("span", { class: "key have" }, `${st.have} here`), h("span", { class: "key avail" }, `${st.avail} available`),
                        h("span", { class: "key none" }, `${st.missing} not available`)),
                    h("button", { type: "button", id: "btn-piece-view", class: "quiet", "data-key": "piece-view", onclick: toggle }, state.pieceGrid ? "Show as bar" : "Show as grid")),
                canvas);
        }
        const facts = [
            ["Size", util.fmt.size(t.totalSize)],
            ["Verified", `${util.fmt.size(t.haveValid)} (${((t.percentDone || 0) * 100).toFixed(2)}%)`],
            ["Downloaded", util.fmt.size(t.downloadedEver)],
            ["Uploaded", util.fmt.size(t.uploadedEver)],
            ["Ratio", util.fmt.ratio(t.downloadedEver, t.uploadedEver)],
            ["Download speed", util.fmt.speed(t.rateDownload)],
            ["Upload speed", util.fmt.speed(t.rateUpload)],
            ["Folder", state.session?.["download-dir"] || "–"],
            ["Info hash", t.hashString || "–"]
        ];
        return [map, h("dl", { class: "facts" }, facts.map(([name, value]) => h("div", {}, h("dt", {}, name), h("dd", {}, value)))),
            t.magnetLink && h("button", { type: "button", "data-key": "copy-magnet", onclick: () => runAction("magnet", [t.id]) }, "Copy magnet link")].filter(Boolean);
    }

    function filesTab(t) {
        const files = t.files || [];
        if (!files.length) return hint("The list of files is not known yet. It comes from the first peers.");
        return table([["File"], ["Size", true], ["Completed", true], ["Progress", true]], files.map((f, i) => {
            const done = f.bytesCompleted ?? t.fileStats?.[i]?.bytesCompleted ?? 0;
            return [f.name || `File ${i + 1}`, util.fmt.size(f.length), util.fmt.size(done), `${(f.length > 0 ? Math.min(100, done / f.length * 100) : 100).toFixed(1)}%`];
        }));
    }

    function peersTab(t) {
        const peers = [...(t.peers || [])].sort((a, b) => (b.rateToClient || 0) - (a.rateToClient || 0));
        if (!peers.length) return hint("No connected peers.");
        return table([["Address"], ["Client"], ["Progress", true], ["Down", true], ["Up", true], ["Flags"]], peers.map(p => [
            p.address || "–", p.clientName || "Unknown", `${((p.progress || 0) * 100).toFixed(1)}%`,
            util.fmt.speed(p.rateToClient), util.fmt.speed(p.rateToPeer), p.flagStr || ""]));
    }

    function trackersTab(t) {
        const trackers = t.trackerStats || [];
        const reason = util.settings.data?.["read-only"].trackers;
        const form = h("form", { class: "row", onsubmit: async ev => {
            ev.preventDefault();
            const url = state.trackerInput.trim();
            if (!url || !await attempt(() => util.rpc.torrent.addTracker([t.id], url), "Tracker added for all torrents")) return;
            state.trackerInput = "";
            util.settings.load().catch(() => {});
            await attempt(refresh);
        } },
        h("input", { id: "tracker-input", type: "text", "data-key": "tracker-input", "data-bwignore": true, autocomplete: "off", spellcheck: false,
            "aria-label": "Announce address", placeholder: "http://tracker2.postman.i2p/announce.php", value: state.trackerInput,
            oninput: ev => { state.trackerInput = ev.target.value; } }),
        h("button", { type: "submit", id: "btn-add-tracker", "data-key": "add-tracker" }, "Add tracker for all torrents"));
        return [reason ? h("p", { class: "hint locked" }, reason) : form, trackers.length
            ? table([["Tracker"], ["Status"], ["Seeders", true], ["Leechers", true], ["Last announce", true]], trackers.map(trk => [
                trk.announce || trk.host || "–",
                h("span", { class: trk.lastAnnounceSucceeded ? null : "is-error" }, trk.lastAnnounceResult || (trk.lastAnnounceSucceeded ? "OK" : "Pending")),
                trk.seederCount >= 0 ? trk.seederCount : "–", trk.leecherCount >= 0 ? trk.leecherCount : "–", util.fmt.relativeTime(trk.lastAnnounceTime)]))
            : hint(t.isPrivate ? "This torrent is private but has no tracker i2pd can use, so it can't find new peers." : "This torrent has no tracker.")];
    }

    // --- Actions ---
    const count = ids => ids.length === 1 ? "torrent" : `${ids.length} torrents`;
    const ACTIONS = {
        start: [util.rpc.torrent.start, "Started"],
        pause: [util.rpc.torrent.stop, "Paused"],
        verify: [util.rpc.torrent.verify, "Verifying"],
        reannounce: [util.rpc.torrent.reannounce, "Reannounced"]
    };

    async function runAction(type, ids) {
        if (!ids.length) return;
        if (type === "magnet") {
            const links = state.torrents.filter(t => ids.includes(t.id) && t.magnetLink).map(t => t.magnetLink);
            if (links.length && await util.copy.text(links.join("\n"))) toast(links.length === 1 ? "Magnet link copied" : `${links.length} magnet links copied`, "success");
        } else if (type === "delete" || type === "delete_files") {
            openDelete(ids, type === "delete_files");
        } else {
            const [call, done] = ACTIONS[type];
            if (await attempt(() => call(ids), `${done} ${count(ids)}`)) await attempt(refresh);
        }
    }

    function openDelete(ids, withFiles) {
        state.deleteIds = ids;
        $("delete-panel-title").textContent = `Remove ${count(ids)}`;
        $("delete-list").replaceChildren(...state.torrents.filter(t => ids.includes(t.id)).map(t => h("li", {}, t.name || t.hashString)));
        $("delete-with-files").checked = withFiles;
        util.panel.open($("delete-panel"));
    }

    $("delete-confirm").addEventListener("click", async () => {
        const ids = state.deleteIds, withFiles = $("delete-with-files").checked;
        util.panel.close();
        if (await attempt(() => util.rpc.torrent.remove(ids, withFiles), `Removed ${count(ids)}${withFiles ? " and files" : ""}`)) await attempt(refresh);
    });

    function openAdd() {
        $("magnet-input").value = "";
        $("add-error").hidden = true;
        util.panel.open($("add-panel"), { focus: $("magnet-input") });
    }

    // adds one after another, failed ones are returned with the reason
    async function addAll(items, add) {
        const failed = [];
        let known = 0;
        for (const item of items) {
            try {
                if ((await add(item))["torrent-duplicate"]) known++;
            } catch (err) {
                if (err.status === 401) return failed;
                failed.push([item, err.message]);
            }
        }
        const added = items.length - failed.length - known;
        if (known) toast(known === 1 ? "Torrent is in the list already" : `${known} torrents are in the list already`);
        if (added) {
            toast(added === 1 ? "Torrent added" : `${added} torrents added`, "success");
            await attempt(refresh);
        }
        return failed;
    }

    async function addFiles(fileList) {
        const files = [...fileList].filter(f => f.name.toLowerCase().endsWith(".torrent") || !f.name.includes("."));
        if (!files.length) {
            toast("Only .torrent files can be added", "error");
            return;
        }
        const failed = await addAll(files, async file => {
            const bytes = new Uint8Array(await file.arrayBuffer());
            let bin = "";
            for (let i = 0; i < bytes.length; i += 0x8000) bin += String.fromCharCode(...bytes.subarray(i, i + 0x8000));
            return util.rpc.torrent.addFile(btoa(bin));
        });
        for (const [file, reason] of failed) toast(`${file.name}: ${reason}`, "error");
        if (!failed.length && util.panel.current?.el === $("add-panel")) util.panel.close();
    }

    // One per line, several in a line are possible too. Only names (dn) of magnet links may contain spaces and "&"
    const splitLinks = text => text.split("\n").flatMap(line => line.split(/\s+(?=magnet:\?|[\da-f]{40}(?:\s|$))/i))
        .flatMap(part => {
            const [link] = part.trim().match(/^(?=magnet:)(?:[?&;]dn=(?:[^&]|&(?!(?:amp;)?[a-z][a-z.\d]*=))*|\S)+/i) || [""];
            return [link.trim(), ...part.trim().slice(link.length).split(/\s+/)];
        }).filter(Boolean);

    $("add-form").addEventListener("submit", async ev => {
        ev.preventDefault();
        const items = splitLinks($("magnet-input").value);
        if (!items.length) return;
        $("add-submit").disabled = true;
        const failed = await addAll(items, util.rpc.torrent.addUrl);
        $("add-submit").disabled = false;
        if (!failed.length) {
            util.panel.close();
            return;
        }
        // keep what didn't work, to correct it or try again
        $("magnet-input").value = failed.map(f => f[0]).join("\n");
        $("add-error").textContent = `Not added: ${[...new Set(failed.map(f => f[1]))].join(", ")}`;
        $("add-error").hidden = false;
    });

    // --- Buttons ---
    $("btn-add").addEventListener("click", openAdd);
    $("btn-choose-files").addEventListener("click", () => $("file-input").click());
    $("file-input").addEventListener("change", async ev => {
        await addFiles(ev.target.files);
        ev.target.value = "";
    });
    for (const [id, type] of [["btn-start", "start"], ["btn-pause", "pause"], ["btn-verify", "verify"], ["btn-reannounce", "reannounce"],
        ["btn-copy-magnet", "magnet"], ["btn-delete", "delete"]])
        $(id).addEventListener("click", () => runAction(type, actionIds()));
    $("btn-clear").addEventListener("click", () => {
        state.selected.clear();
        closeDetails();
    });
    $("btn-refresh").addEventListener("click", () => refreshAll());
    $("page-prev").addEventListener("click", () => { state.page--; renderList(); });
    $("page-next").addEventListener("click", () => { state.page++; renderList(); });
    $("btn-toggle-filters").addEventListener("click", () => { toggleCollapsed("filters"); renderToolbar(); });
    $("filter-tabs").addEventListener("click", ev => {
        const button = ev.target.closest("[data-filter]");
        if (!button) return;
        state.filter = button.dataset.filter;
        state.page = 0;
        renderList();
    });
    $("search-input").addEventListener("input", ev => {
        state.search = ev.target.value;
        state.page = 0;
        renderList();
    });
    $("sort-select").append(...COLUMNS.map(([key, label]) => h("option", { value: key }, `Sort by ${label.toLowerCase()}`)));
    $("sort-select").addEventListener("change", ev => sortBy(ev.target.value, !BIGGEST_FIRST.includes(ev.target.value)));

    $("btn-dht").addEventListener("click", () => attempt(async () => {
        const hashes = (await util.rpc.dhtHashes()).torrentHashes || [];
        const lines = hashes.map(hash => {
            const t = state.torrents.find(x => (x.hashString || "").toLowerCase() === hash.toLowerCase());
            return t ? `${hash}  ${t.name}` : hash;
        });
        $("dht-hashes").textContent = lines.join("\n") || "None yet.";
        $("dht-copy").disabled = !lines.length;
        util.panel.open($("dht-panel"));
    }));
    $("dht-copy").addEventListener("click", async () => {
        if (await util.copy.text($("dht-hashes").textContent)) toast("Info hashes copied", "success");
    });

    // panels close with their buttons and with a click beside them
    document.addEventListener("click", ev => {
        if (ev.target.closest("[data-close]") || (ev.target.classList.contains("layer") && util.panel.current)) util.panel.close();
        if (!$("rcm").contains(ev.target)) $("rcm").hidden = true;
    });

    // --- Rows ---
    $("torrents").addEventListener("click", ev => {
        const row = ev.target.closest(".torrent-row");
        if (!row || ev.target.closest(".cell-check")) return;
        const id = Number(row.dataset.id);
        if (ev.shiftKey && state.activeId) {
            const ids = onPage().map(t => t.id);
            const a = ids.indexOf(state.activeId), b = ids.indexOf(id);
            if (a >= 0) ids.slice(Math.min(a, b), Math.max(a, b) + 1).forEach(x => state.selected.add(x));
        } else if (ev.ctrlKey || ev.metaKey) {
            if (!state.selected.delete(id)) state.selected.add(id);
        }
        state.activeId = id;
        renderList();
        renderDetails();
    });

    $("torrents").addEventListener("contextmenu", ev => {
        const row = ev.target.closest(".torrent-row");
        if (!row) return;
        ev.preventDefault();
        const id = Number(row.dataset.id);
        const ids = state.selected.has(id) ? [...state.selected] : [id];
        const targets = state.torrents.filter(t => ids.includes(t.id));
        const item = (action, label, cls) => h("button", { type: "button", role: "menuitem", class: cls, "data-action": action, onclick: () => {
            $("rcm").hidden = true;
            runAction(action, ids);
        } }, ids.length > 1 ? `${label} (${ids.length})` : label);
        const menu = $("rcm");
        menu.replaceChildren(...[
            targets.some(t => t.status === 0) && item("start", "Start"),
            targets.some(t => t.status > 0) && item("pause", "Pause"),
            targets.some(t => t.status > 0) && item("reannounce", "Reannounce"),
            item("verify", "Verify"), h("hr"), item("magnet", "Copy magnet link"), h("hr"),
            item("delete", "Remove", "danger"), item("delete_files", "Remove with files", "danger")].filter(Boolean));
        menu.hidden = false;
        const { width, height } = menu.getBoundingClientRect();
        menu.style.left = `${Math.max(6, Math.min(ev.clientX, innerWidth - width - 6))}px`;
        menu.style.top = `${Math.max(6, Math.min(ev.clientY, innerHeight - height - 6))}px`;
        state.activeId = id;
        renderList();
        renderDetails();
    });

    // --- Dropped files ---
    let dragDepth = 0;
    const hasFiles = ev => ev.dataTransfer?.types?.includes("Files");
    function dragEnd() {
        dragDepth = 0;
        $("drop-overlay").hidden = true;
    }
    window.addEventListener("dragenter", ev => {
        if (!hasFiles(ev)) return;
        dragDepth++;
        $("drop-overlay").hidden = false;
    });
    window.addEventListener("dragover", ev => { if (hasFiles(ev)) ev.preventDefault(); });
    window.addEventListener("dragleave", ev => { if (hasFiles(ev) && --dragDepth <= 0) dragEnd(); });
    window.addEventListener("drop", ev => {
        if (!hasFiles(ev)) return;
        ev.preventDefault();
        dragEnd();
        addFiles(ev.dataTransfer.files);
    });

    // --- Keyboard ---
    document.addEventListener("keydown", ev => {
        if (ev.key === "Escape") {
            if (!$("rcm").hidden) $("rcm").hidden = true;
            else if (util.panel.current) util.panel.close();
            else if (state.view === "" && state.selected.size) { state.selected.clear(); renderList(); }
            else if (state.view === "" && state.activeId) closeDetails();
            return;
        }
        if (state.view !== "" || util.panel.current || ev.altKey || ev.target.closest("input:not([type=checkbox]), textarea, select")) return;
        const ids = actionIds(), ctrl = ev.ctrlKey || ev.metaKey;
        let action = null;
        if (ctrl && ev.code === "KeyA") {
            action = () => { onPage().forEach(t => state.selected.add(t.id)); renderList(); };
        } else if (ids.length) {
            const type = ctrl
                // selected text is what should be copied
                ? ev.code === "KeyC" && !String(getSelection()) ? "magnet" : null
                : { KeyS: "start", KeyP: "pause", KeyV: "verify", KeyR: "reannounce" }[ev.code];
            if (type) action = () => runAction(type, ids);
            else if (ev.code === "Delete") action = () => openDelete(ids, ev.shiftKey || ctrl);
        }
        if (!action) return;
        ev.preventDefault();
        action();
    });

    // --- Refreshing ---
    const asked = { torrents: 0, stats: 0, session: 0, dht: 0 };
    async function newest(name, request) { // null if it was asked again meanwhile, this answer is older
        const number = ++asked[name];
        const answer = await request;
        return number === asked[name] ? answer : null;
    }

    async function refresh() {
        const answer = await newest("torrents", util.rpc.torrent.get());
        if (!answer) return;
        state.torrents = answer.torrents || [];
        const ids = new Set(state.torrents.map(t => t.id));
        state.selected.forEach(id => { if (!ids.has(id)) state.selected.delete(id); });
        if (!ids.has(state.activeId)) state.activeId = null;
        if (state.view !== "") return;
        renderList();
        renderDetails();
    }

    async function refreshStats() {
        const stats = (await newest("stats", util.rpc.stats()))?.["current-stats"];
        if (!stats) return;
        $("stat-down").textContent = util.fmt.speed(stats.downloadSpeed);
        $("stat-up").textContent = util.fmt.speed(stats.uploadSpeed);
        $("stat-total").textContent = `${util.fmt.size(stats.downloadedBytes)} downloaded, ${util.fmt.size(stats.uploadedBytes)} uploaded`;
    }

    async function refreshSession() {
        const session = await newest("session", util.rpc.session());
        if (!session) return;
        state.session = session;
        const free = state.session["download-dir-free-space"];
        $("stat-disk").textContent = free >= 0 ? `${util.fmt.size(free)} free` : "";
        const seconds = session["i2pd-seconds-to-start"] || 0;
        $("startup").hidden = !seconds;
        $("startup").textContent = `Torrents start in ${Math.ceil(seconds / 60)} min. You can start them by hand now.`;
    }

    async function refreshDht() {
        const dht = await newest("dht", util.rpc.dhtStats());
        if (!dht) return;
        $("btn-dht").hidden = !dht.supported;
        $("btn-dht").textContent = `DHT: ${dht.numNodes || 0} nodes`;
    }

    // everything for the torrent view. Errors are shown until it works again
    let updates = 0;
    async function update(...parts) {
        const number = ++updates;
        state.refreshing = true;
        try {
            await Promise.all(parts.map(part => part()));
            if (number !== updates) return;
            if (state.disconnected) showError();
            state.disconnected = false;
        } catch (err) {
            if (err.status !== 401 && number === updates) {
                state.disconnected = true;
                showError("Can't get data from i2pd. Trying again.", `${err.message}${err.details ? `\n${err.details}` : ""}`);
            }
        } finally {
            if (number === updates) state.refreshing = false;
        }
    }
    function dropUpdates() { // answers which are still on their way
        updates++;
        for (const name in asked) asked[name]++;
        state.refreshing = false;
    }
    const refreshAll = () => update(refresh, refreshStats, refreshSession, refreshDht);

    let polls = 0;
    function startPolling() {
        clearInterval(state.timer);
        const seconds = setting("refresh-seconds", 5);
        if (!seconds || state.view !== "") return; // nothing changes under the hands of who edits settings
        state.timer = setInterval(() => {
            if (document.hidden || state.refreshing) return;
            if (++polls % 6 && $("startup").hidden) update(refresh, refreshStats);
            else refreshAll();
        }, seconds * 1000);
    }

    // --- Settings ---
    window.addEventListener("i2pd-settings", () => {
        renderNotices();
        // without a choice on the server an older one of this browser stays
        const { data } = util.settings;
        if (data && data.origins.theme !== "default") theme.apply(data.values.theme);
    });
    window.addEventListener("i2pd-theme", () => { // maps are drawn with the colors of the theme
        if (state.view !== "") return;
        renderList();
        renderDetails();
    });

    // --- Navigation ---
    function parseView(hash) {
        const name = /^#\/settings\/(\w+)$/.exec(hash)?.[1];
        return name && settingsView.has(name) ? name : "";
    }
    const hashOf = view => view ? `#/settings/${view}` : "#/";

    // asks if there are unsaved changes
    function guard(next) {
        if (!settingsView.isDirty()) {
            next();
            return;
        }
        util.panel.open($("unsaved-panel"));
        $("unsaved-discard").onclick = () => {
            settingsView.discard();
            util.panel.close();
            next();
        };
    }

    function show(view) {
        state.view = view;
        $("torrent-view").hidden = view !== "";
        $("speeds").hidden = view !== "";
        $("settings").hidden = view === "";
        document.body.classList.remove("has-selection");
        if (view) {
            dropUpdates();
            if (state.disconnected) showError(); // nobody tries again here
            state.disconnected = false;
            $("btn-settings").setAttribute("aria-current", "page");
            settingsView.open(view);
        } else {
            $("btn-settings").removeAttribute("aria-current");
            settingsView.close();
            renderList();
            refreshAll();
        }
        startPolling();
    }

    window.addEventListener("hashchange", () => {
        const view = parseView(location.hash);
        if (view === state.view) return;
        if (settingsView.isDirty()) history.pushState(null, "", hashOf(state.view)); // stay here until it's decided
        guard(() => {
            if (location.hash !== hashOf(view)) history.replaceState(null, "", hashOf(view));
            show(view);
        });
    });

    // --- Session ---
    util.rpc.onUnauthorized = () => {
        settingsView.stash();
        util.auth.toLogin("expired");
    };

    $("btn-logout").addEventListener("click", () => guard(() => attempt(async () => {
        await util.auth.logout();
        util.auth.toLogin("signed-out");
    })));

    async function boot() {
        try {
            const st = await util.auth.status();
            if (st.authRequired && !st.authenticated) {
                util.auth.toLogin();
                return;
            }
            $("btn-logout").hidden = !st.authRequired;
            await util.settings.load();
        } catch (err) {
            if (err.status === 401) return;
            $("app").hidden = false;
            state.disconnected = true;
            showError("Can't reach i2pd. Trying again.", err.message);
            setTimeout(boot, 5000);
            return;
        }
        if (state.disconnected) showError();
        state.disconnected = false;
        $("app").hidden = false;
        show(parseView(location.hash));
    }
    boot();
})();
