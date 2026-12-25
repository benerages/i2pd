import { test } from "node:test";
import assert from "node:assert/strict";
import { ui, signIn } from "./helper.mjs";
import { torrent } from "./server.mjs";

const area = (name, options, run) => ui({ path: `#/settings/${name}`, ...options }, async (page, server, context) => {
    await page.waitForSelector(`#settings [data-area=${name}][aria-current]`);
    await run(page, server, context);
});
const field = name => `#settings [data-field="${name}"]`;
const save = async page => { await page.click("#settings-save"); await page.waitForSelector(".toast.success"); };
const goto = (page, name) => page.click(`#settings [data-area=${name}]`);

test("opens from the main page and goes back", async () => {
    await ui({ torrents: [torrent(1, "a")] }, async page => {
        await page.click("#btn-settings");
        await page.waitForSelector("#settings:not([hidden])");
        assert.equal(await page.isVisible("#torrent-view"), false);
        assert.deepEqual(await page.$$eval("#settings [data-area]", a => a.map(x => x.textContent)), ["Files", "Bandwidth", "Trackers", "Tunnels", "Display", "Access"]);
        await page.click("#settings-close");
        await page.waitForSelector(".torrent-row");
    });
    await area("files", { path: "#/settings/files" }, async page => {
        await page.evaluate(() => { location.hash = "#/settings/no-such-area"; });
        await page.waitForSelector("#torrent-view:not([hidden])");
    });
});

test("only changed values are sent", async () => {
    await area("tunnels", {}, async (page, server) => {
        assert.equal(await page.inputValue(field("inbound-quantity")), "5");
        assert.equal(await page.isDisabled("#settings-save"), true);
        await page.fill(field("inbound-quantity"), "3");
        await page.fill(field("outbound-length"), "2");
        await page.fill(field("outbound-length"), "3"); // back again
        await save(page);
        assert.deepEqual(server.sent("i2pd-settings-set"), [{ "inbound-quantity": 3 }]);
        assert.equal(await page.isDisabled("#settings-save"), true);
        await page.reload();
        await page.waitForSelector(field("inbound-quantity"));
        assert.equal(await page.inputValue(field("inbound-quantity")), "3");
    });
});

test("every setting of an area is saved", async () => {
    await area("display", {}, async (page, server) => {
        await page.selectOption(field("theme"), "light");
        await page.selectOption(field("refresh-seconds"), "0");
        await page.fill(field("page-size"), "25");
        await page.check(field("smart-sorting"));
        await page.uncheck(field("collapsible-panels"));
        await save(page);
        assert.deepEqual(server.sent("i2pd-settings-set"),
            [{ theme: "light", "refresh-seconds": 0, "page-size": 25, "smart-sorting": true, "collapsible-panels": false }]);
        assert.equal(await page.$eval("html", h => h.dataset.theme), "light"); // at once
    });
    await area("trackers", {}, async (page, server) => {
        await page.uncheck(field("dht-enabled"));
        await page.check(field("use-open-trackers"));
        await save(page);
        assert.deepEqual(server.sent("i2pd-settings-set"), [{ "dht-enabled": false, "use-open-trackers": true }]);
    });
    await area("files", {}, async (page, server) => {
        await page.fill(field("data-directory"), "/mnt/torrents");
        await save(page);
        assert.deepEqual(server.sent("i2pd-settings-set"), [{ "data-directory": "/mnt/torrents" }]);
        assert.match(await page.innerText("#notices"), /Restart i2pd.*Data directory/s);
        assert.match(await page.innerText("#settings"), /not moved/);
    });
});

test("files: readable by all and automatic start", async () => {
    await area("files", {}, async (page, server) => {
        await page.check(field("files-readable"));
        await page.fill(field("startup-delay"), "10");
        await page.uncheck(field("auto-start"));
        await save(page);
        assert.deepEqual(server.sent("i2pd-settings-set"), [{ "files-readable": true, "startup-delay": 10, "auto-start": false, "start-added": false }]);
        await page.click('[data-reset="auto-start"]'); // both
        await page.waitForSelector(field("auto-start") + ":checked");
        assert.deepEqual(server.sent("i2pd-settings-set").at(-1), { "auto-start": null, "start-added": null });
    });
    // a Transmission client changes one of them
    await area("files", { settings: { "start-added": false } }, async (page, server) => {
        assert.match(await page.innerText("#settings"), /new ones stay stopped/);
        assert.equal(await page.$eval(field("auto-start"), c => c.indeterminate), true);
        await page.click(field("auto-start"));
        assert.equal(await page.isChecked(field("auto-start")), true);
        assert.equal(await page.evaluate(() => document.activeElement.dataset.field), "auto-start");
        await save(page);
        assert.deepEqual(server.sent("i2pd-settings-set"), [{ "start-added": true }]);
        assert.doesNotMatch(await page.innerText("#settings"), /stay stopped/);
    });
});

test("bandwidth", async () => {
    const check = v => v["up-limit"] === 3 ? { "up-limit": "Must be 0 or a number from 5 to 1000000." } : {};
    await area("bandwidth", { check }, async (page, server) => {
        await page.fill(field("up-limit"), "3");
        await page.click("#settings-save");
        await page.waitForSelector('[data-error="up-limit"]:not([hidden])');
        await page.fill(field("up-limit"), "50");
        await page.fill(field("down-limit"), "200");
        await page.fill(field("uploader-limit"), "8");
        await save(page);
        assert.deepEqual(server.sent("i2pd-settings-set").at(-1), { "up-limit": 50, "down-limit": 200, "uploader-limit": 8 });
        await page.click('[data-reset="up-limit"]');
        await page.waitForSelector('[data-reset="up-limit"]', { state: "detached" });
        const top = name => page.$eval(field(name), f => f.getBoundingClientRect().top);
        assert.equal(await top("up-limit"), await top("down-limit")); // a way back below one of them moves nothing
    });
});

test("nothing can be reset while a save is on its way", async () => {
    await area("trackers", { settings: { "use-open-trackers": true } }, async (page, server) => {
        const saving = server.holdNext("i2pd-settings-set");
        await page.uncheck(field("dht-enabled"));
        await page.click("#settings-save");
        await saving.arrived;
        assert.equal(await page.isDisabled('[data-reset="use-open-trackers"]'), true);
        assert.equal(await page.isDisabled("#tracker-restore"), true);
        await page.click("#tracker-new"); // draws everything again
        assert.equal(await page.isDisabled('[data-reset="use-open-trackers"]'), true);
        assert.equal(await page.isDisabled("#tracker-restore"), true);
        saving.release();
        await page.waitForSelector("#tracker-restore:enabled");
        assert.equal(await page.isEnabled('[data-reset="use-open-trackers"]'), true);
    });
});

test("I2CP options are lines with name=value", async () => {
    await area("tunnels", { settings: { "i2cp-options": { "i2p.streaming.profile": "2" } } }, async (page, server) => {
        assert.equal(await page.inputValue(field("i2cp-options")), "i2p.streaming.profile=2");
        await page.fill(field("i2cp-options"), "i2p.streaming.profile=1\n\n explicitPeers = a=,b= ");
        await save(page);
        assert.deepEqual(server.sent("i2pd-settings-set"), [{ "i2cp-options": { "i2p.streaming.profile": "1", explicitPeers: "a=,b=" } }]);
        await page.fill(field("i2cp-options"), "no value");
        await page.click("#settings-save");
        assert.match(await page.textContent('[data-error="i2cp-options"]'), /name=value/);
        assert.equal(server.sent("i2pd-settings-set").length, 1);
    });
});

test("errors are shown at their field", async () => {
    const check = v => ({
        ..."data-directory" in v && { "data-directory": "The folder doesn't exist." },
        ...v["i2cp-options"] && { "i2cp-options.foo": "Unknown option." },
        ...v.trackers && { "trackers.1.announce": "Must be an http:// or udp:// address of an .i2p host." }
    });
    await area("files", { check }, async page => {
        await page.fill(field("data-directory"), "/nope");
        await page.click("#settings-save");
        await page.waitForSelector('[data-error="data-directory"]:not([hidden])');
        assert.equal(await page.textContent('[data-error="data-directory"]'), "The folder doesn't exist.");
        assert.equal(await page.inputValue(field("data-directory")), "/nope");
        assert.equal(await page.getAttribute(field("data-directory"), "aria-invalid"), "true");
    });
    await area("tunnels", { check }, async page => {
        await page.fill(field("i2cp-options"), "foo=1");
        await page.click("#settings-save");
        await page.waitForSelector('[data-error="i2cp-options"]:not([hidden])');
        assert.match(await page.textContent('[data-error="i2cp-options"]'), /foo: Unknown option/);
    });
    await area("trackers", { check }, async page => {
        await page.fill(field("trackers.1.announce"), "x");
        await page.click("#settings-save");
        await page.waitForSelector('[data-error="trackers.1.announce"]:not([hidden])');
    });
    await area("tunnels", {}, async (page, server) => {
        await page.fill(field("inbound-quantity"), "");
        await page.click("#settings-save");
        await page.waitForSelector('[data-error="inbound-quantity"]:not([hidden])');
        assert.deepEqual(server.sent("i2pd-settings-set"), []);
    });
});

test("unsaved changes are reported before leaving", async () => {
    await area("tunnels", {}, async (page, server) => {
        await page.fill(field("inbound-quantity"), "3");
        await goto(page, "display");
        await page.waitForSelector("#unsaved-panel:not([hidden])");
        assert.ok(page.url().endsWith("#/settings/tunnels"));
        await page.click("#unsaved-keep");
        assert.equal(await page.inputValue(field("inbound-quantity")), "3");
        await page.goBack(); // asks as well
        await page.waitForSelector("#unsaved-panel:not([hidden])");
        assert.ok(page.url().endsWith("#/settings/tunnels"));
        await page.keyboard.press("Escape");
        await page.click("#settings-close");
        await page.click("#unsaved-discard");
        await page.waitForSelector("#torrent-view:not([hidden])");
        assert.deepEqual(server.sent("i2pd-settings-set"), []);
        await page.click("#btn-settings");
        await goto(page, "tunnels");
        assert.equal(await page.inputValue(field("inbound-quantity")), "5");
        await page.fill(field("inbound-quantity"), "2");
        let asked = false;
        page.on("dialog", d => { asked = d.type() === "beforeunload"; d.accept(); });
        await page.reload();
        assert.equal(asked, true);
    });
});

test("what is typed stays while the page refreshes", async () => {
    await area("files", { settings: { "refresh-seconds": 2 } }, async page => {
        await page.fill(field("data-directory"), "/mnt/typ");
        await page.waitForTimeout(2600);
        assert.equal(await page.inputValue(field("data-directory")), "/mnt/typ");
        assert.equal(await page.evaluate(() => document.activeElement.dataset.field), "data-directory");
    });
});

test("session expires while editing: same area and same text after sign-in", async () => {
    await area("files", { auth: true, signIn: true }, async (page, server) => {
        await page.fill(field("data-directory"), "/mnt/typed");
        server.sessions.clear();
        await page.click("#settings-save");
        await signIn(page);
        await page.waitForSelector(field("data-directory"));
        assert.ok(page.url().endsWith("#/settings/files"));
        assert.equal(await page.inputValue(field("data-directory")), "/mnt/typed");
        assert.equal(await page.isDisabled("#settings-save"), false);
    });
});

test("tracker list", async () => {
    await area("trackers", {}, async (page, server) => {
        assert.equal(await page.$$eval(".tracker-row", r => r.length), 2);
        await page.click("#tracker-new");
        await page.fill(field("trackers.2.name"), "New");
        await page.fill(field("trackers.2.announce"), "udp://new.i2p:6969/");
        await page.selectOption(field("trackers.2.type"), "open");
        await page.click('[data-remove="0"]');
        await page.fill(field("trackers.0.name"), "Dg");
        await save(page);
        assert.deepEqual(server.sent("i2pd-settings-set")[0].trackers.map(t => [t.name, t.website, t.announce, t.type]), [
            ["Dg", "http://opentracker.dg2.i2p/", "http://w7tpbzncbcocrqtwwm3nezhnnsw4ozadvi2hmvzdhrqzfxfum7wa.b32.i2p/a", "standard"],
            ["New", "", "udp://new.i2p:6969/", "open"]]);
        await page.click("#tracker-restore");
        await page.click("#restore-confirm");
        await page.waitForFunction(() => document.querySelector('[data-field="trackers.0.name"]').value === "Postman");
        assert.deepEqual(server.sent("i2pd-settings-set").at(-1), { trackers: null });
        assert.deepEqual(await page.$$eval(field("trackers.0.type") + " option", o => o.map(x => x.value)), ["standard", "open", "private"]);
        await page.selectOption(field("trackers.0.type"), "private");
        await save(page);
        assert.equal(server.sent("i2pd-settings-set").at(-1).trackers[0].type, "private");
        assert.match(await page.innerText("#settings"), /private trackers.*without DHT/is);
    });
});

test("websites of trackers are text to copy, never links", async () => { // a browser would look up the name outside of I2P
    const trackers = ["javascript:alert(1)", "http://a.i2p/", ""].map((website, i) => ({ name: `T${i}`, website, announce: `http://t${i}.i2p/`, type: "open" }));
    await area("trackers", { settings: { trackers } }, async page => {
        assert.deepEqual(await page.$$eval("a[href]", a => a.map(x => x.getAttribute("href")).filter(x => !x.startsWith("#"))), []);
        assert.doesNotMatch(await page.innerText("#settings"), /Open website/);
        assert.deepEqual(await page.$$eval("[data-copy]:not([hidden])", b => b.map(x => x.dataset.copy)), ["1"]);
        await page.evaluate(() => { util.copy.text = async text => { window.copied = text; return true; }; });
        await page.click('[data-copy="1"]');
        await page.waitForSelector(".toast.success");
        assert.equal(await page.evaluate(() => window.copied), "http://a.i2p/");
        await page.fill(field("trackers.2.website"), "http://c.i2p/"); // shown as soon as there is something to copy
        assert.equal(await page.isVisible('[data-copy="2"]'), true);
        await page.fill(field("trackers.2.website"), "");
        assert.equal(await page.isVisible('[data-copy="2"]'), false);
        await page.fill(field("trackers.1.website"), "http://b.i2p/"); // what is typed counts
        await page.click('[data-copy="1"]');
        await page.waitForFunction(() => window.copied === "http://b.i2p/");
    });
});

test("trackers can't be changed without a password", async () => {
    await area("trackers", { readOnly: { trackers: "Set rpcauth = true." } }, async page => {
        assert.equal(await page.$$eval(".tracker-row input:enabled, .tracker-row select:enabled, .tracker-row [data-remove]:enabled", e => e.length), 0);
        assert.equal(await page.isDisabled("#tracker-new"), true);
        assert.equal(await page.isDisabled("#tracker-restore"), true);
        assert.equal(await page.isEnabled('[data-copy="0"]'), true);
        assert.match(await page.innerText("#settings"), /Set rpcauth = true\./);
        assert.equal(await page.isEnabled(field("dht-enabled")), true);
        await page.uncheck(field("dht-enabled")); // updates the buttons
        assert.equal(await page.isDisabled("#tracker-restore"), true);
    });
});

test("no hop from tunnels.conf is reported by the server, not as one hop", async () => {
    await area("tunnels", { settings: { "inbound-length": 0, "outbound-length": 1 }, readOnly: { "outbound-length": "Set rpcauth = true." } }, async page => {
        assert.equal(await page.isVisible("#warning-inbound-length"), false);
        assert.equal(await page.isVisible("#warning-outbound-length"), true);
    });
});

test("one hop has a warning, no hop can't be chosen", async () => {
    await area("tunnels", {}, async (page, server) => {
        const warning = name => page.locator(`#warning-${name}`);
        assert.equal(await page.getAttribute(field("inbound-length"), "min"), "1");
        assert.equal(await page.getAttribute(field("outbound-length"), "min"), "1");
        assert.match(await page.innerText("#settings"), /1 to 4 hops/);
        assert.equal(await warning("inbound-length").isVisible(), false);
        await page.fill(field("inbound-length"), "1");
        assert.equal(await warning("inbound-length").isVisible(), true);
        assert.match(await warning("inbound-length").innerText(), /IP address/);
        assert.equal(await warning("outbound-length").isVisible(), false);
        await page.fill(field("inbound-length"), "3");
        assert.equal(await warning("inbound-length").isVisible(), false);
        // some of the tunnels are shorter
        await page.fill(field("i2cp-options"), "outbound.lengthVariance=-2");
        assert.equal(await warning("outbound-length").isVisible(), true);
        assert.equal(await warning("inbound-length").isVisible(), false);
        await page.fill(field("i2cp-options"), "outbound.lengthVariance=-2\noutbound.lengthVariance=1"); // the last one counts
        assert.equal(await warning("outbound-length").isVisible(), false);
        await page.fill(field("outbound-length"), "1");
        await save(page);
        assert.equal(await warning("outbound-length").isVisible(), true); // also what is saved
    });
});

test("read-only settings say why", async () => {
    await area("files", { readOnly: { "data-directory": "Set rpcauth = true." } }, async page => {
        assert.equal(await page.isDisabled(field("data-directory")), true);
        assert.match(await page.innerText("#settings"), /Set rpcauth = true\./);
    });
});

test("a changed value can go back to tunnels.conf", async () => {
    await area("tunnels", { settings: { "inbound-quantity": 9 } }, async (page, server) => {
        assert.equal(await page.$$eval("[data-reset]", r => r.length), 1);
        await page.click('[data-reset="inbound-quantity"]');
        await page.waitForFunction(() => document.querySelector('[data-field="inbound-quantity"]').value === "5");
        assert.deepEqual(server.sent("i2pd-settings-set"), [{ "inbound-quantity": null }]);
    });
});

test("access: address, example and password generator", async () => {
    await area("access", {}, async (page, server) => {
        assert.equal(await page.inputValue("#rpc-url"), server.url.replace("/web/", "/rpc"));
        assert.match(await page.textContent("#rpc-example"), /transmission-remote/);
        await page.fill("#pwgen-user", "me");
        await page.click("#pwgen-random");
        await page.click("#pwgen-create");
        await page.waitForSelector("#pwgen-result:not([hidden])");
        assert.match(await page.textContent("#pwgen-result"), /rpcuser = me\nrpcpass = sha256:[0-9a-f]{16}:[0-9a-f]{64}/);
        assert.equal(await page.$("#settings-save"), null);
    });
});

test("password managers ignore every field except the sign-in", async () => {
    await area("access", { torrents: [torrent(1, "a")] }, async page => {
        const missing = () => page.$$eval("input:not([type=checkbox]):not([type=file]), textarea, select", i => i.filter(x => !x.hasAttribute("data-bwignore")).map(x => x.id || x.dataset.field));
        assert.deepEqual(await missing(), []);
        for (const name of ["files", "bandwidth", "trackers", "tunnels", "display"]) { await goto(page, name); assert.deepEqual(await missing(), []); }
        await page.click("#settings-close");
        await page.click(".torrent-name");
        await page.click("[data-tab=trackers]");
        assert.deepEqual(await missing(), []);
    });
});

test("theme: system follows the browser, an older choice of this browser survives the update", async () => {
    const theme = page => page.$eval("html", h => h.dataset.theme);
    await ui({ colorScheme: "light" }, async page => {
        assert.equal(await theme(page), "light");
        await page.emulateMedia({ colorScheme: "dark" });
        await page.waitForFunction(() => document.documentElement.dataset.theme === "dark"); // reported with the next frame
        await page.evaluate(() => localStorage.setItem("i2pd_torrents_theme", "light"));
        await page.reload();
        await page.waitForSelector("#app:not([hidden])");
        await page.waitForTimeout(100);
        assert.equal(await theme(page), "light");
    });
    await ui({ colorScheme: "light", settings: { theme: "dark" } }, async page => {
        await page.waitForFunction(() => document.documentElement.dataset.theme === "dark");
        assert.equal(await page.evaluate(() => localStorage.getItem("i2pd_torrents_theme")), "dark");
    });
});

test("refresh never and page size act at once", async () => {
    await area("display", { torrents: Array.from({ length: 15 }, (_, i) => torrent(i + 1, `t${i}`)) }, async (page, server) => {
        await page.fill(field("page-size"), "10");
        await page.selectOption(field("refresh-seconds"), "2");
        await save(page);
        await page.click("#settings-close");
        await page.waitForFunction(() => document.querySelectorAll(".torrent-row").length === 10);
        const before = server.sent("torrent-get").length;
        await page.waitForTimeout(2500);
        assert.ok(server.sent("torrent-get").length > before);

        await page.click("#btn-settings");
        await goto(page, "display");
        await page.selectOption(field("refresh-seconds"), "0");
        await save(page);
        await page.click("#settings-close");
        await page.waitForSelector(".torrent-row");
        await page.waitForTimeout(300);
        const last = server.sent("torrent-get").length;
        await page.waitForTimeout(2500);
        assert.equal(server.sent("torrent-get").length, last);
    });
});

test("what is typed while saving stays", async () => {
    await area("tunnels", {}, async (page, server) => {
        await page.fill(field("inbound-quantity"), "3");
        const saving = server.holdNext("i2pd-settings-set");
        await page.click("#settings-save");
        await saving.arrived;
        await page.fill(field("inbound-quantity"), "4");
        await page.fill(field("outbound-quantity"), "6");
        saving.release();
        await page.waitForSelector(".toast.success");
        assert.equal(await page.inputValue(field("inbound-quantity")), "4");
        assert.equal(await page.inputValue(field("outbound-quantity")), "6");
        await page.click("#settings-save");
        await page.waitForFunction(() => document.querySelector("#settings-save").disabled);
        assert.deepEqual(server.sent("i2pd-settings-set"), [{ "inbound-quantity": 3 }, { "inbound-quantity": 4, "outbound-quantity": 6 }]);
    });
});

test("changing a value back while saving", async () => {
    await area("tunnels", {}, async (page, server) => {
        await page.fill(field("inbound-quantity"), "3");
        const saving = server.holdNext("i2pd-settings-set");
        await page.click("#settings-save");
        await saving.arrived;
        await page.fill(field("inbound-quantity"), "5");
        saving.release();
        await page.waitForSelector(".toast.success");
        assert.equal(await page.inputValue(field("inbound-quantity")), "5");
        assert.equal(await page.isEnabled("#settings-save"), true);
    });
});

test("one save at a time", async () => {
    await area("tunnels", {}, async (page, server) => {
        await page.fill(field("inbound-quantity"), "3");
        const saving = server.holdNext("i2pd-settings-set");
        await page.click("#settings-save");
        await saving.arrived;
        await page.fill(field("inbound-quantity"), "4");
        assert.equal(await page.isEnabled("#settings-save"), false);
        await page.press(field("inbound-quantity"), "Enter");
        await page.waitForTimeout(100);
        assert.equal(server.sent("i2pd-settings-set").length, 1);
        saving.release();
        await page.waitForSelector("#settings-save:enabled");
        await page.press(field("inbound-quantity"), "Enter");
        await page.waitForSelector("#settings-save:disabled");
        assert.deepEqual(server.sent("i2pd-settings-set"), [{ "inbound-quantity": 3 }, { "inbound-quantity": 4 }]);
    });
});

test("typing after a click on reset", async () => {
    await area("tunnels", { settings: { "inbound-quantity": 3 } }, async (page, server) => {
        const saving = server.holdNext("i2pd-settings-set");
        await page.click('[data-reset="inbound-quantity"]');
        await saving.arrived;
        await page.fill(field("inbound-quantity"), "7");
        saving.release();
        await page.waitForSelector(".toast.success");
        assert.equal(await page.inputValue(field("inbound-quantity")), "7");
    });
});

test("another area is opened while saving", async () => {
    for (const isValid of [true, false])
        await area("tunnels", { check: () => isValid ? {} : { "inbound-quantity": "Not this one." } }, async (page, server) => {
            await page.fill(field("inbound-quantity"), "3");
            const saving = server.holdNext("i2pd-settings-set");
            await page.click("#settings-save");
            await saving.arrived;
            await goto(page, "access");
            await page.click("#unsaved-discard");
            await page.fill("#pwgen-user", "me");
            saving.release();
            await page.waitForSelector(isValid ? ".toast.success" : ".toast.error");
            assert.equal(await page.inputValue("#pwgen-user"), "me");
        });
});

test("a build without settings support still works", async () => {
    await area("files", { supported: false, torrents: [torrent(1, "a")] }, async page => {
        assert.match(await page.innerText("#settings"), /not available/);
        await goto(page, "access");
        await page.waitForSelector("#rpc-url");
        await page.click("#settings-close");
        await page.waitForSelector(".torrent-row");
    });
});
