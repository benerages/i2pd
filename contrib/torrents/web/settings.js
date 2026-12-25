// Settings view. The server checks everything, this only collects what was changed
(() => {
    "use strict";
    const { h } = util;
    const $ = id => document.getElementById(id);
    const DRAFT_KEY = "i2pd_torrents_draft";

    const seconds = [[2, "2 seconds"], [5, "5 seconds"], [10, "10 seconds"], [15, "15 seconds"], [30, "30 seconds"], [60, "1 minute"],
        [120, "2 minutes"], [300, "5 minutes"], [600, "10 minutes"], [1800, "30 minutes"], [0, "Never"]];

    // how a value looks while it's edited (format), and back (parse)
    const plain = { format: v => v, parse: v => v };
    const number = {
        format: v => String(v),
        parse(v) {
            if (!/^-?\d+$/.test(v.trim())) throw new Error("Enter a whole number.");
            return Number(v);
        }
    };
    const FIELDS = {
        "data-directory": { ...plain, label: "Data directory", parse: v => v.trim() },
        "files-readable": { ...plain, label: "Files readable by all" },
        "auto-start": { ...plain, label: "Start torrents automatically" }, // the switch sets both
        "start-added": { ...plain, label: "Start new torrents" },
        "startup-delay": { ...number, label: "Startup delay", min: 0, max: 60 },
        "uploader-limit": { ...number, label: "Peers to upload to at the same time", min: 0, max: 999 },
        "up-limit": { ...number, label: "Upload limit", min: 0, max: 1000000 },
        "down-limit": { ...number, label: "Download limit", min: 0, max: 1000000 },
        "dht-enabled": { ...plain, label: "Enable DHT" },
        "use-open-trackers": { ...plain, label: "Use open trackers also" },
        trackers: { ...plain, label: "Trackers" },
        "inbound-quantity": { ...number, label: "Inbound tunnels", min: 1, max: 10 },
        "outbound-quantity": { ...number, label: "Outbound tunnels", min: 1, max: 10 },
        "inbound-length": { ...number, label: "Inbound length", min: 1, max: 4 },
        "outbound-length": { ...number, label: "Outbound length", min: 1, max: 4 },
        "i2cp-options": {
            label: "I2CP options",
            format: v => Object.entries(v).map(([name, value]) => `${name}=${value}`).join("\n"),
            parse(text) {
                const options = {};
                for (const line of text.split("\n").map(l => l.trim()).filter(Boolean)) {
                    const pos = line.indexOf("=");
                    if (pos < 1) throw new Error(`"${line}" is not name=value.`);
                    options[line.slice(0, pos).trim()] = line.slice(pos + 1).trim();
                }
                return options;
            }
        },
        theme: { ...plain, label: "Theme" },
        "refresh-seconds": { label: "Refresh the list every", format: String, parse: Number },
        "page-size": { ...number, label: "Torrents per page", min: 10, max: 1000 },
        "smart-sorting": { ...plain, label: "Smart sorting" },
        "collapsible-panels": { ...plain, label: "Collapsible panels" }
    };

    let area = "", draft = {}, saving = false;

    const same = (a, b) => JSON.stringify(a) === JSON.stringify(b);
    const clone = v => JSON.parse(JSON.stringify(v));
    const isLocked = key => Boolean(util.settings.data["read-only"][key]);
    const isDirty = () => Object.keys(draft).length > 0;

    function stored(key) {
        const { values, origins } = util.settings.data;
        // nobody chose a theme on the server yet: this browser may have its own from an older version
        if (key === "theme" && origins.theme === "default") return theme.saved;
        return FIELDS[key].format(values[key]);
    }
    const current = key => key in draft ? draft[key] : stored(key);

    function edit(key, value) {
        // what is stored changes with the answer
        if (!saving && same(value, stored(key))) delete draft[key];
        else draft[key] = value;
        showError(key, "");
        updateSave();
        updateWarnings();
    }

    // tunnels might be shorter than their length by a negative variance, but have one hop at least
    function isOneHop(key) {
        let variance = 0;
        try {
            variance = Number(FIELDS["i2cp-options"].parse(current("i2cp-options"))[key.replace("-length", ".lengthVariance")]) || 0;
        } catch { /* not finished yet */ }
        const length = Number(current(key));
        return length > 0 && length + Math.min(variance, 0) <= 1; // 0 is reported by the server
    }

    function updateWarnings() {
        $("settings").querySelectorAll("[data-warning]").forEach(e => { e.hidden = !isOneHop(e.dataset.warning); });
    }

    function updateSave() {
        const button = $("settings-save");
        if (button) button.disabled = saving || !isDirty();
        $("settings").querySelectorAll(".reset, #tracker-restore").forEach(b => { b.disabled = saving || (b.id === "tracker-restore" && isLocked("trackers")); });
    }

    // --- Building blocks ---
    const errorOf = field => h("p", { class: "field-error", role: "alert", id: `error-${field}`, "data-error": field, hidden: true });

    function showError(field, text) {
        const e = $("settings").querySelector(`[data-error="${CSS.escape(field)}"]`);
        if (!e) return false;
        e.textContent = text;
        e.hidden = !text;
        const control = $("settings").querySelector(`[data-field="${CSS.escape(field)}"]`);
        if (text) control?.setAttribute("aria-invalid", "true");
        else control?.removeAttribute("aria-invalid");
        return true;
    }

    const common = key => ({
        id: `field-${key}`, "data-field": key, "data-key": key, "data-bwignore": true, "aria-describedby": `error-${key}`,
        disabled: isLocked(key)
    });

    function below(key, hint, keys = [key]) { // reason if it can't be changed, hint, way back, error
        const reason = util.settings.data["read-only"][key];
        const isChanged = keys.some(k => util.settings.data.origins[k] === "file") && !reason;
        return [
            hint && h("p", { class: "hint" }, hint),
            reason && h("p", { class: "hint locked" }, reason),
            isChanged && h("button", { type: "button", class: "quiet reset", "data-reset": key, disabled: saving,
                onclick: () => apply(Object.fromEntries(keys.map(k => [k, null]))) }, "Reset to default"),
            errorOf(key)
        ];
    }

    const field = (key, control, hint) => h("div", { class: "field" },
        h("label", { htmlFor: `field-${key}` }, FIELDS[key].label), control, ...below(key, hint));
    const text = (key, hint) => field(key, h("input", { ...common(key), type: "text", value: current(key), spellcheck: false, autocomplete: "off",
        oninput: ev => edit(key, ev.target.value) }), hint);
    const numeric = (key, hint) => field(key, h("input", { ...common(key), type: "number", min: FIELDS[key].min, max: FIELDS[key].max, value: current(key),
        oninput: ev => edit(key, ev.target.value) }), hint);
    const choice = (key, options, hint) => field(key, h("select", { ...common(key), onchange: ev => edit(key, ev.target.value) },
        options.map(([value, label]) => h("option", { value: String(value), selected: String(value) === current(key) }, label))), hint);
    const toggle = (key, hint) => h("div", { class: "field" },
        h("label", { class: "check" }, h("input", { ...common(key), type: "checkbox", checked: current(key), onchange: ev => edit(key, ev.target.checked) }),
            h("span", {}, FIELDS[key].label)), ...below(key, hint));

    const hops = key => {
        const e = numeric(key, "1 to 4 hops");
        e.append(h("p", { class: "hint locked", role: "status", id: `warning-${key}`, "data-warning": key, hidden: !isOneHop(key) },
            "Tunnels can have only one hop. That single router sees your IP address and can link it to your torrents. Use 3 to stay anonymous."));
        return e;
    };

    // one switch for two settings, Transmission clients change only the second one
    function autoStart() {
        const keys = ["auto-start", "start-added"], [onStart, added] = keys.map(current);
        const mixed = h("p", { class: "hint", hidden: onStart === added }, onStart
            ? "At the moment torrents start together with i2pd, but new ones stay stopped. Another program changed this."
            : "At the moment new torrents start at once, but nothing starts together with i2pd.");
        return h("div", { class: "field" },
            h("label", { class: "check" }, h("input", { ...common("auto-start"), type: "checkbox", checked: onStart && added, indeterminate: onStart !== added,
                onchange: ev => { keys.forEach(key => edit(key, ev.target.checked)); mixed.hidden = true; } }), h("span", {}, FIELDS["auto-start"].label)),
            mixed, ...below("auto-start", "Together with i2pd and when they are added. Torrents you paused stay paused.", keys));
    }

    // --- Areas ---
    function trackerRows() {
        const list = current("trackers"), disabled = isLocked("trackers");
        const isWebsite = address => /^https?:\/\//i.test(address);
        const change = (index, name, value) => {
            const next = clone(current("trackers"));
            next[index][name] = value;
            edit("trackers", next);
            showError(`trackers.${index}.${name}`, "");
            if (name === "website") $("settings").querySelector(`[data-copy="${index}"]`).hidden = !isWebsite(value);
        };
        return list.map((tracker, i) => {
            const input = (name, label) => {
                const key = `trackers.${i}.${name}`;
                return h("div", { class: `field tracker-${name}` }, h("label", { htmlFor: `field-${key}` }, label),
                    h("input", { id: `field-${key}`, "data-field": key, "data-key": key, "data-bwignore": true, "aria-describedby": `error-${key}`,
                        type: "text", value: tracker[name], spellcheck: false, autocomplete: "off", disabled, oninput: ev => change(i, name, ev.target.value) }),
                    errorOf(key));
            };
            const type = `trackers.${i}.type`;
            return h("li", { class: "tracker-row" },
                input("name", "Name"),
                input("announce", "Announce address"),
                input("website", "Website"),
                h("div", { class: "field tracker-type" }, h("label", { htmlFor: `field-${type}` }, "Type"),
                    h("select", { id: `field-${type}`, "data-field": type, "data-key": type, "data-bwignore": true, disabled, onchange: ev => change(i, "type", ev.target.value) },
                        [["standard", "Standard"], ["open", "Open"], ["private", "Private"]].map(([value, label]) => h("option", { value, selected: value === tracker.type }, label))),
                    errorOf(type)),
                h("div", { class: "tracker-actions" },
                    // not a link: browsers look up the names of links, outside of I2P
                    h("button", { type: "button", class: "quiet", "data-copy": i, hidden: !isWebsite(tracker.website), "aria-label": `Copy website address of ${tracker.name}`,
                        onclick: async () => {
                            if (await util.copy.text(current("trackers")[i].website)) app.toast("Website address copied", "success");
                        } }, "Copy website address"),
                    h("button", { type: "button", class: "quiet danger", "data-remove": i, disabled, "aria-label": `Remove ${tracker.name}`, onclick: () => {
                        edit("trackers", current("trackers").filter((_, n) => n !== i));
                        render();
                    } }, "Remove")));
        });
    }

    function addTracker() {
        const next = [...clone(current("trackers")), { name: "", website: "", announce: "", type: "standard" }];
        edit("trackers", next);
        render();
        $(`field-trackers.${next.length - 1}.name`).focus();
    }

    function access() {
        const rpcUrl = util.rpc.fullEndpointUrl();
        const copy = (label, get, done) => h("button", { type: "button", onclick: async () => {
            if (await util.copy.text(get())) app.toast(done, "success");
        } }, label);
        const user = h("input", { id: "pwgen-user", type: "text", autocomplete: "off", spellcheck: false, "data-bwignore": true });
        const pass = h("input", { id: "pwgen-pass", type: "text", autocomplete: "off", spellcheck: false, "data-bwignore": true });
        const result = h("pre", { id: "pwgen-result", class: "code", hidden: true });
        const copies = h("div", { class: "row", hidden: true },
            copy("Copy lines", () => result.textContent, "Lines for tunnels.conf copied"),
            copy("Copy password", () => pass.value, "Password copied"));
        const url = h("input", { id: "rpc-url", type: "text", readOnly: true, value: rpcUrl, "data-bwignore": true });
        return [
            h("h2", {}, "Other programs"),
            h("p", { class: "hint" }, "Transmission clients such as transmission-remote, Transmission Remote GUI, tremc, Sonarr and Radarr can use this address."),
            h("div", { class: "field" }, h("label", { htmlFor: "rpc-url" }, "RPC address"),
                h("div", { class: "row" }, url, copy("Copy address", () => rpcUrl, "Address copied"))),
            h("pre", { id: "rpc-example", class: "code" },
                `transmission-remote ${new URL(rpcUrl).host} --auth user:password -l\n\n` +
                `curl -u user:password -H "Content-Type: application/json" \\\n  -d '{"method":"session-stats"}' ${rpcUrl}`),
            h("h2", {}, "Password for the sign-in"),
            h("p", { class: "hint" }, "The password is set in tunnels.conf. This creates lines with a hash of it, so the password itself is not in the file. It's calculated in your browser and not sent."),
            h("div", { class: "field" }, h("label", { htmlFor: "pwgen-user" }, "Username"), user),
            h("div", { class: "field" }, h("label", { htmlFor: "pwgen-pass" }, "Password"),
                h("div", { class: "row" }, pass, h("button", { type: "button", id: "pwgen-random", onclick: () => { pass.value = util.auth.randomPassword(24); } }, "Random password"))),
            h("button", { type: "button", id: "pwgen-create", class: "primary", onclick: async () => {
                if (!pass.value) { app.toast("Enter a password first", "error"); pass.focus(); return; }
                const salt = util.auth.randomHex(8);
                const hash = await util.auth.sha256Hex(salt + pass.value);
                result.textContent = `rpcauth = true\nrpcuser = ${user.value.trim() || "i2p"}\nrpcpass = sha256:${salt}:${hash}`;
                result.hidden = copies.hidden = false;
            } }, "Create lines for tunnels.conf"),
            result, copies
        ];
    }

    const AREAS = {
        files: ["Files", () => [
            text("data-directory", "Where torrents are stored. Existing files are not moved. Used after a restart of i2pd."),
            toggle("files-readable", "Other users and programs of this computer can read the downloaded files."),
            autoStart(),
            numeric("startup-delay", "Minutes from the start of i2pd until torrents start, 0 to 60. Gives i2pd time to build tunnels.")
        ]],
        bandwidth: ["Bandwidth", () => [
            h("p", { class: "hint" }, "The limits are for all torrents together. 0 means no limit."),
            h("div", { class: "pair" }, numeric("up-limit", "KB per second, at least 5"), numeric("down-limit", "KB per second, at least 10")),
            numeric("uploader-limit", "Others wait until it's their turn.")
        ]],
        trackers: ["Trackers", () => [
            toggle("dht-enabled", "Finds peers without a tracker."),
            toggle("use-open-trackers", "Announces every torrent to the trackers of type Open as well, not only to its own."),
            h("h2", {}, "List of trackers"),
            h("p", { class: "hint" }, "Standard trackers are used by torrents which name them. Open trackers are used for every torrent. " +
                "Torrents which name one of the private trackers get peers only from there, without DHT, exchange between peers and open trackers."),
            isLocked("trackers") && h("p", { class: "hint locked" }, util.settings.data["read-only"].trackers),
            errorOf("trackers"),
            h("ul", { class: "trackers" }, trackerRows()),
            h("div", { class: "row" },
                h("button", { type: "button", id: "tracker-new", disabled: isLocked("trackers"), onclick: addTracker }, "Add tracker"),
                h("button", { type: "button", id: "tracker-restore", class: "quiet", disabled: saving || isLocked("trackers"), onclick: () => util.panel.open($("restore-panel")) }, "Restore defaults"))
        ]],
        tunnels: ["Tunnels", () => [
            h("p", { class: "hint" }, "More tunnels are more reliable. Shorter tunnels are faster but protect you less."),
            h("div", { class: "pair" }, numeric("inbound-quantity", "1 to 10"), hops("inbound-length")),
            h("div", { class: "pair" }, numeric("outbound-quantity", "1 to 10"), hops("outbound-length")),
            field("i2cp-options", h("textarea", { ...common("i2cp-options"), rows: 4, spellcheck: false, value: current("i2cp-options"),
                oninput: ev => edit("i2cp-options", ev.target.value) }),
            "One name=value per line, for example i2p.streaming.maxConcurrentStreams=200. Used after a restart of i2pd.")
        ]],
        display: ["Display", () => [
            choice("theme", [["system", "Same as the system"], ["light", "Light"], ["dark", "Dark"]]),
            choice("refresh-seconds", seconds),
            numeric("page-size", "10 to 1000"),
            toggle("smart-sorting", "Ignores words such as “the” at the beginning of a name."),
            toggle("collapsible-panels", "Filters and torrent details can be folded away.")
        ]],
        access: ["Access", access]
    };

    // --- View ---
    function render() {
        const supported = Boolean(util.settings.data);
        const [title, content] = AREAS[area];
        const hasForm = area !== "access";
        const form = h("form", { id: "settings-form", noValidate: true, autocomplete: "off", onsubmit: ev => { ev.preventDefault(); save(); } },
            h("h1", {}, title),
            hasForm && !supported ? h("p", {}, "Settings are not available in this build of i2pd. Use tunnels.conf.") : content(),
            hasForm && supported && h("div", { class: "form-actions" },
                h("p", { class: "field-error", role: "alert", "data-error": "", hidden: true }),
                h("button", { type: "submit", id: "settings-save", class: "primary", disabled: saving || !isDirty(), "data-key": "save" }, "Save changes")));
        util.replace($("settings"),
            h("nav", { class: "areas", "aria-label": "Settings" },
                h("a", { id: "settings-close", href: "#/" }, "Back to torrents"),
                Object.entries(AREAS).map(([key, [label]]) => h("a", { href: `#/settings/${key}`, "data-area": key, "data-key": `area-${key}`,
                    "aria-current": key === area ? "page" : null }, label))),
            form);
    }

    async function save() {
        const values = {};
        let failed = false;
        for (const [key, raw] of Object.entries(draft)) {
            try {
                values[key] = FIELDS[key].parse(raw);
            } catch (err) {
                failed = true;
                showError(key, err.message);
            }
        }
        if (!failed && Object.keys(values).length && !await apply(values)) failed = true;
        if (failed) $("settings").querySelector("[aria-invalid]")?.focus();
    }

    async function apply(values) { // true if saved
        if (saving) return false; // one after another, otherwise an older value could win
        $("settings").querySelectorAll("[data-error]").forEach(e => { if (e.dataset.error) showError(e.dataset.error, ""); });
        showError("", "");
        const savedArea = area, typed = clone(draft);
        saving = true;
        updateSave();
        const failed = (name, message) => { // another area might be open now
            if (area !== savedArea) app.toast(`Not saved: ${name ? `${FIELDS[name]?.label || name}: ` : ""}${message}`, "error");
            return area !== savedArea || showError(name, name ? message : `Not saved: ${message}`);
        };
        try {
            const errors = await util.settings.set(values);
            if (!errors) {
                // it was possible to go on typing meanwhile
                for (const key of Object.keys(draft))
                    if ((key in values && key in typed && same(draft[key], typed[key])) || same(draft[key], stored(key))) delete draft[key];
                if (values.theme === null) theme.apply("system");
                app.toast("Settings saved", "success");
                saving = false;
                if (area === savedArea) render();
                return true;
            }
            const byField = {};
            for (const [name, message] of Object.entries(errors)) {
                const option = name.startsWith("i2cp-options.") && name.slice("i2cp-options.".length);
                const key = option ? "i2cp-options" : name;
                (byField[key] ||= []).push(option ? `${option}: ${message}` : message);
            }
            for (const [name, messages] of Object.entries(byField))
                if (!failed(name, messages.join("\n"))) showError("", `${name}: ${messages.join(" ")}`);
        } catch (err) {
            if (err.status !== 401) failed("", err.message);
        } finally {
            saving = false;
            for (const key of Object.keys(draft)) if (same(draft[key], stored(key))) delete draft[key];
            updateSave();
        }
        return false;
    }

    $("restore-confirm").addEventListener("click", () => {
        util.panel.close();
        apply({ trackers: null });
    });

    window.addEventListener("beforeunload", ev => {
        if (isDirty() && !util.auth.leaving) ev.preventDefault();
    });

    window.settingsView = {
        has: name => Object.hasOwn(AREAS, name),
        label: key => FIELDS[key]?.label || key,
        isDirty,
        discard() { draft = {}; },
        // sign-in is needed again: remember what was typed
        stash() { if (isDirty()) util.store.put(DRAFT_KEY, JSON.stringify({ area, draft })); },
        open(name) {
            if (name !== area) draft = {};
            area = name;
            const stashed = util.store.take(DRAFT_KEY);
            if (stashed && util.settings.data) {
                const old = JSON.parse(stashed);
                if (old.area === area)
                    for (const [key, value] of Object.entries(old.draft))
                        if (FIELDS[key] && !same(value, stored(key))) draft[key] = value;
            }
            render();
        },
        close() { area = ""; draft = {}; $("settings").replaceChildren(); }
    };
})();
