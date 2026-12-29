import { test } from "node:test";
import assert from "node:assert/strict";
import { ui, names } from "./helper.mjs";
import { torrent } from "./server.mjs";

const three = () => [torrent(1, "The beta", { done: 0.4, down: 80000, peers: 12 }), torrent(2, "alpha"), torrent(3, "Gamma", { done: 0.2, status: 0 })];
const row = id => `.torrent-row[data-id="${id}"]`;
const list = (options, run) => ui({ torrents: three(), ...options }, async (page, server, context) => {
    await page.waitForSelector(".torrent-row");
    await run(page, server, context);
});

test("header and list show what is going on", async () => {
    await list({}, async page => {
        assert.match(await page.textContent("#stat-down"), /120\.0 KiB\/s/);
        assert.match(await page.textContent("#stat-up"), /40\.0 KiB\/s/);
        const text = await page.innerText(row(1));
        for (const part of ["The beta", "40.0%", "Downloading", "78.1 KiB/s", "12"]) assert.ok(text.includes(part), part);
        assert.equal(await page.getAttribute(`${row(1)} canvas`, "aria-label"), "40.0% complete");
    });
});

test("a late answer doesn't undo what was done meanwhile", async () => {
    await ui({ torrents: [torrent(1, "goes"), torrent(2, "stays")], settings: { "refresh-seconds": 2 } }, async (page, server) => {
        await page.waitForSelector(row(1));
        const poll = server.holdNext("torrent-get");
        await poll.arrived;
        await page.click(`${row(1)} .cell-check input`);
        await page.click("#btn-delete");
        await page.click("#delete-confirm");
        await page.waitForSelector(row(1), { state: "detached" });
        poll.release();
        await page.waitForTimeout(200);
        assert.deepEqual(await names(page), ["stays"]);
    });
});

test("a late answer doesn't touch the settings page", async () => {
    for (const result of ["ok", "fail"])
        await ui({ torrents: [torrent(1, "a")], settings: { "refresh-seconds": 2 } }, async (page, server) => {
            await page.click(`${row(1)} .cell-check input`);
            const poll = server.holdNext("torrent-get");
            await poll.arrived;
            await page.click("#btn-settings");
            await page.waitForSelector("#settings:not([hidden])");
            poll.release(result);
            await page.waitForTimeout(200);
            assert.equal(await page.$eval("body", b => b.classList.contains("has-selection")), false);
            assert.doesNotMatch(await page.innerText("body"), /Can't get data/);
        });
});

test("coming back from the settings asks again", async () => {
    await ui({ torrents: [torrent(1, "old")], settings: { "refresh-seconds": 2 } }, async (page, server) => {
        await page.waitForSelector(row(1));
        const poll = server.holdNext("torrent-get");
        await poll.arrived;
        await page.click("#btn-settings");
        await page.waitForSelector("#settings:not([hidden])");
        server.torrents = [torrent(2, "new")];
        const before = server.sent("dht-stats").length;
        await page.click("#settings-close");
        await page.waitForSelector(row(2), { timeout: 1000 });
        assert.ok(server.sent("dht-stats").length > before);
        poll.release();
        await page.waitForTimeout(100);
        assert.deepEqual(await names(page), ["new"]);
    });
});

test("late answers don't bring back an old header or DHT", async () => {
    await list({ settings: { "refresh-seconds": 0 } }, async (page, server) => {
        await page.waitForSelector("#btn-dht:not([hidden])");
        for (const [method, change, isNew] of [
            ["dht-stats", () => { server.changed["dht-enabled"] = false; }, () => document.getElementById("btn-dht").hidden],
            ["session-stats", () => { server.downloadSpeed = 1024; }, () => /1\.0 KiB\/s/.test(document.getElementById("stat-down").textContent)]]) {
            const old = server.holdNext(method);
            await page.click("#btn-refresh");
            await old.arrived;
            change();
            await page.click("#btn-refresh");
            await page.waitForFunction(isNew);
            old.release();
            await page.waitForTimeout(200);
            assert.ok(await page.evaluate(isNew), method);
        }
    });
});

test("sorting on phones starts with the biggest number", async () => {
    await ui({ width: 360, torrents: [torrent(1, "b", { up: 10 }), torrent(2, "c", { up: 30 }), torrent(3, "a", { up: 20 })] }, async page => {
        await page.waitForSelector(row(1));
        await page.selectOption("#sort-select", "rateUpload");
        assert.deepEqual(await names(page), ["c", "a", "b"]);
        await page.selectOption("#sort-select", "name");
        assert.deepEqual(await names(page), ["a", "b", "c"]);
    });
});

test("time left appears only while something is loaded", async () => {
    await ui({ width: 360, torrents: [torrent(1, "loads", { done: 0.5, down: 1e6 }), torrent(2, "waits", { done: 0.5 }), torrent(3, "done")] }, async page => {
        const eta = id => page.locator(`.torrent-row[data-id="${id}"] .cell-eta`);
        assert.equal(await eta(1).isVisible(), true);
        for (const id of [2, 3]) {
            assert.equal(await eta(id).textContent(), "–");
            assert.equal(await eta(id).isVisible(), false);
        }
    });
});

test("filter, search and sort", async () => {
    await list({}, async page => {
        assert.deepEqual(await names(page), ["The beta", "alpha", "Gamma"]);
        await page.click("[data-filter=stopped]");
        assert.deepEqual(await names(page), ["Gamma"]);
        await page.click("[data-filter=all]");
        await page.fill("#search-input", "ALP");
        assert.deepEqual(await names(page), ["alpha"]);
        await page.fill("#search-input", "nothing");
        assert.match(await page.innerText("#torrents"), /No torrent matches/);
        await page.fill("#search-input", "");
        await page.click("th[data-sort=name] button");
        assert.deepEqual(await names(page), ["alpha", "Gamma", "The beta"]);
        await page.click("th[data-sort=name] button");
        assert.deepEqual(await names(page), ["The beta", "Gamma", "alpha"]);
        assert.equal(await page.getAttribute("th[data-sort=name]", "aria-sort"), "descending");
    });
});

test("smart sorting ignores a leading article", async () => {
    await list({ settings: { "smart-sorting": true } }, async page => {
        await page.click("th[data-sort=name] button");
        assert.deepEqual(await names(page), ["alpha", "The beta", "Gamma"]);
    });
});

test("pages", async () => {
    const torrents = Array.from({ length: 25 }, (_, i) => torrent(i + 1, `t${i + 1}`));
    await list({ torrents, settings: { "page-size": 10 } }, async (page, server) => {
        assert.equal((await names(page)).length, 10);
        assert.match(await page.textContent("#pager"), /1–10 of 25/);
        assert.equal(await page.isDisabled("#page-prev"), true);
        await page.click("#page-next"); await page.click("#page-next");
        assert.deepEqual(await names(page), ["t21", "t22", "t23", "t24", "t25"]);
        assert.equal(await page.isDisabled("#page-next"), true);
        await page.keyboard.press("Control+a"); // what can be seen, nothing else
        assert.match(await page.textContent("#selection-count"), /5 selected/);
        server.torrents = server.torrents.slice(0, 12); // last page is gone
        await page.click("#btn-refresh");
        await page.waitForFunction(() => document.querySelectorAll(".torrent-row").length === 2);
        await page.fill("#search-input", "t1"); // starts at the first page again
        assert.deepEqual(await names(page), ["t1", "t10", "t11", "t12"]);
        assert.equal(await page.isVisible("#pager"), false);
    });
});

test("actions appear with a selection only", async () => {
    await list({}, async (page, server) => {
        assert.equal(await page.isVisible("#selection-bar"), false);
        await page.check(`${row(1)} input`);
        await page.check(`${row(3)} input`);
        assert.match(await page.textContent("#selection-count"), /2 selected/);
        for (const [button, method] of [["start", "torrent-start"], ["pause", "torrent-stop"], ["verify", "torrent-verify"], ["reannounce", "torrent-reannounce"]]) {
            await page.click(`#btn-${button}`);
            for (let i = 0; i < 50 && !server.sent(method).length; i++) await page.waitForTimeout(20);
            assert.deepEqual(server.sent(method).at(-1), { ids: [1, 3] });
        }
        await page.click("#btn-clear");
        assert.equal(await page.isVisible("#selection-bar"), false);
    });
});

test("shortcuts", async () => {
    await list({}, async (page, server, context) => {
        await context.grantPermissions(["clipboard-read", "clipboard-write"]);
        const press = async (key, method) => {
            const before = server.sent(method).length;
            await page.keyboard.press(key);
            for (let i = 0; i < 50 && server.sent(method).length === before; i++) await page.waitForTimeout(20);
            return server.sent(method).at(-1);
        };
        await page.keyboard.press("Control+a");
        assert.deepEqual(await press("s", "torrent-start"), { ids: [1, 2, 3] });
        assert.deepEqual(await press("p", "torrent-stop"), { ids: [1, 2, 3] });
        assert.deepEqual(await press("v", "torrent-verify"), { ids: [1, 2, 3] });
        assert.deepEqual(await press("r", "torrent-reannounce"), { ids: [1, 2, 3] });
        await page.keyboard.press("Control+c");
        await page.waitForFunction(async () => (await navigator.clipboard.readText()).split("\n").length === 3);
        await page.keyboard.press("Shift+Delete");
        assert.equal(await page.isChecked("#delete-with-files"), true);
        await page.keyboard.press("Escape");
        await page.keyboard.press("Delete");
        assert.equal(await page.isChecked("#delete-with-files"), false);
        await page.keyboard.press("Escape");
        await page.keyboard.press("Escape");
        assert.equal(await page.isVisible("#selection-bar"), false);
        const count = server.sent("torrent-start").length;
        await page.focus("#search-input");
        await page.keyboard.press("s");
        await page.waitForTimeout(100);
        assert.equal(server.sent("torrent-start").length, count);
    });
});

test("clicking with Ctrl and Shift selects", async () => {
    await list({}, async page => {
        const cell = id => `${row(id)} .cell-size`;
        await page.click(cell(1));
        await page.click(cell(3), { modifiers: ["Shift"] });
        assert.match(await page.textContent("#selection-count"), /3 selected/);
        await page.click(cell(2), { modifiers: ["Control"] });
        assert.match(await page.textContent("#selection-count"), /2 selected/);
    });
});

test("add magnet links and info hashes", async () => {
    await list({}, async (page, server) => {
        await page.click("#btn-add");
        assert.equal(await page.getAttribute("#add-panel", "role"), "dialog");
        assert.equal(await page.getAttribute("#add-panel", "aria-modal"), "true");
        assert.equal(await page.$eval("#app", a => a.inert), true);
        assert.equal(await page.evaluate(() => document.activeElement.id), "magnet-input");
        await page.fill("#magnet-input", `magnet:?xt=urn:btih:${"a".repeat(40)}\n${"b".repeat(40)}`);
        await page.click("#add-submit");
        await page.waitForFunction(() => document.querySelectorAll(".torrent-row").length === 5);
        assert.deepEqual(server.sent("torrent-add").map(a => a.filename.slice(0, 6)), ["magnet", "bbbbbb"]);
        assert.equal(await page.$eval("#app", a => a.inert), false);
        assert.equal(await page.evaluate(() => document.activeElement.id), "btn-add");
        await page.click("#btn-add");
        assert.equal(await page.inputValue("#magnet-input"), "");
    });
});

test("says if a torrent is in the list already", async () => {
    const known = "d".repeat(40), known2 = "e".repeat(40);
    await list({}, async page => {
        await page.route("**/rpc", (route, request) => {
            const { method, arguments: a } = request.postDataJSON();
            return method === "torrent-add" && ([known, known2].includes(a.filename) || a.metainfo)
                ? route.fulfill({ json: { result: "success", arguments: { "torrent-duplicate": { id: 1, name: "alpha", hashString: a.filename } } } }) : route.fallback();
        });
        const add = async (text, message) => {
            await page.click("#btn-add");
            await page.fill("#magnet-input", text);
            await page.click("#add-submit");
            await page.waitForFunction(m => [...document.querySelectorAll("#toast-stack > *")].some(t => t.textContent.includes(m)), message);
            await page.waitForSelector("#add-panel", { state: "hidden" });
        };
        await add(known, "Torrent is in the list already");
        assert.doesNotMatch(await page.textContent("#toast-stack"), /added/);
        await add(`${known}\n${known2}`, "2 torrents are in the list already");
        await add(`${known}\n${"a".repeat(40)}`, "Torrent added");
        await page.waitForFunction(() => !document.querySelector("#toast-stack > *"), null, { timeout: 15000 });
        await page.setInputFiles("#file-input", [{ name: "x.torrent", mimeType: "application/x-bittorrent", buffer: Buffer.from("d4:infoe") }]);
        await page.waitForSelector("#toast-stack > *");
        assert.match(await page.textContent("#toast-stack"), /^Torrent is in the list already$/);
        assert.equal(await page.$$eval(".torrent-row", r => r.length), 4);
    });
});

test("magnet links with spaces in the name stay in one piece", async () => {
    const xt = c => `magnet:?xt=urn:btih:${c.repeat(40)}`, tr = "&tr=http://tracker2.postman.i2p/announce.php";
    const add = async text => {
        let sent;
        await list({}, async (page, server) => {
            await page.click("#btn-add");
            await page.fill("#magnet-input", text);
            await page.click("#add-submit");
            await page.waitForSelector("#add-panel", { state: "hidden" });
            sent = server.sent("torrent-add").map(a => a.filename);
        });
        return sent;
    };
    const named = `${xt("a")}&dn=My file  name${tr}`, first = `magnet:?dn=My file&xt=urn:btih:${"b".repeat(40)}${tr}`;
    const html = `MAGNET:?xt=urn:btih:${"c".repeat(40)}&amp;dn=Other file`;
    assert.deepEqual(await add(named), [named]);
    assert.deepEqual(await add(`\n  ${named} \r\n\n${first}\n${html}\t\n`), [named, first, html]);
    const and = `${xt("a")}&dn=Tom & Jerry & Co${tr}`, amp = `${xt("a")}&amp;dn=Tom &amp; Jerry&amp;tr=http://tracker2.postman.i2p/a`;
    assert.deepEqual(await add(`${and} ${"d".repeat(40)}\n${amp}`), [and, "d".repeat(40), amp]);
    // several in one line
    assert.deepEqual(await add(`${named} ${first} ${html}`), [named, first, html]);
    assert.deepEqual(await add(`${"d".repeat(40)} ${"e".repeat(40)}\t${xt("f")}${tr} ${"1".repeat(40)}`),
        ["d".repeat(40), "e".repeat(40), xt("f") + tr, "1".repeat(40)]);
    assert.deepEqual(await add(`${named} ${"d".repeat(40)} ${xt("f")}&dn=My file ${"e".repeat(40)}`),
        [named, "d".repeat(40), `${xt("f")}&dn=My file`, "e".repeat(40)]);
});

test("text behind a magnet link doesn't get into its tracker", async () => {
    const link = `magnet:?xt=urn:btih:${"a".repeat(40)}&dn=My file&tr=http://tracker2.postman.i2p/announce.php`;
    await list({}, async (page, server) => {
        await page.click("#btn-add");
        await page.fill("#magnet-input", `${link} (1.4 GB)`);
        await page.click("#add-submit");
        await page.waitForFunction(() => document.querySelectorAll(".torrent-row").length > 3);
        await page.waitForSelector("#add-submit:not([disabled])", { state: "attached" });
        assert.deepEqual(server.sent("torrent-add").map(a => a.filename), [link, "(1.4", "GB)"]); // i2pd refuses the rest
    });
});

test("a refused magnet link with spaces can be corrected as a whole", async () => {
    const link = `magnet:?xt=urn:btih:${"a".repeat(39)}&dn=My file name`;
    await list({}, async page => {
        await page.route("**/rpc", (route, request) => request.postDataJSON().method === "torrent-add"
            ? route.fulfill({ json: { result: "invalid or corrupt torrent file", arguments: {} } }) : route.fallback());
        await page.click("#btn-add");
        await page.fill("#magnet-input", link);
        await page.click("#add-submit");
        await page.waitForSelector("#add-error:not([hidden])");
        assert.equal(await page.inputValue("#magnet-input"), link);
    });
});

test("add .torrent files, chosen or dropped", async () => {
    await list({}, async (page, server) => {
        await page.click("#btn-add");
        await page.setInputFiles("#file-input", [{ name: "x.torrent", mimeType: "application/x-bittorrent", buffer: Buffer.from("d4:infoe") }]);
        await page.waitForFunction(() => document.querySelectorAll(".torrent-row").length === 4);
        assert.equal(server.sent("torrent-add")[0].metainfo, Buffer.from("d4:infoe").toString("base64"));
        assert.equal(await page.isVisible("#add-panel"), false);
        const drop = async type => page.evaluate(t => {
            const data = new DataTransfer();
            data.items.add(new File(["d4:infoe"], "y.torrent"));
            window.dispatchEvent(new DragEvent(t, { dataTransfer: data, bubbles: true, cancelable: true }));
        }, type);
        await drop("dragenter");
        assert.equal(await page.isVisible("#drop-overlay"), true);
        await drop("drop");
        assert.equal(await page.isVisible("#drop-overlay"), false);
        await page.waitForFunction(() => document.querySelectorAll(".torrent-row").length === 5);
    });
});

test("a refused torrent keeps the reason on screen", async () => {
    await list({}, async page => {
        await page.route("**/rpc", (route, request) => request.postDataJSON().method === "torrent-add"
            ? route.fulfill({ json: { result: "data directory is not available", arguments: {} } }) : route.fallback());
        await page.click("#btn-add");
        await page.fill("#magnet-input", "c".repeat(40));
        await page.click("#add-submit");
        await page.waitForSelector("#add-error:not([hidden])");
        assert.match(await page.textContent("#add-error"), /data directory is not available/);
        assert.equal(await page.inputValue("#magnet-input"), "c".repeat(40)); // to try again
    });
});

test("remove asks first and gives the focus back", async () => {
    await list({}, async (page, server) => {
        await page.click(`${row(2)} .torrent-name`);
        await page.click("#btn-delete");
        assert.match(await page.textContent("#delete-panel"), /alpha/);
        assert.equal(await page.isChecked("#delete-with-files"), false);
        await page.keyboard.press("Escape");
        assert.equal(await page.isVisible("#delete-panel"), false);
        assert.equal(await page.evaluate(() => document.activeElement.id), "btn-delete");
        assert.deepEqual(server.sent("torrent-remove"), []);
        await page.click("#btn-delete");
        await page.check("#delete-with-files");
        await page.click("#delete-confirm");
        await page.waitForFunction(() => document.querySelectorAll(".torrent-row").length === 2);
        assert.deepEqual(server.sent("torrent-remove"), [{ ids: 2, "delete-local-data": true }]);
        assert.equal(await page.isVisible("#details"), false);
    });
});

test("Tab stays inside an open panel", async () => {
    await list({}, async page => {
        await page.click("#btn-add");
        for (let i = 0; i < 12; i++) {
            await page.keyboard.press("Tab");
            assert.equal(await page.evaluate(() => document.activeElement === document.body || Boolean(document.activeElement.closest("#add-panel"))), true);
        }
    });
});

test("details", async () => {
    await list({}, async (page, server) => {
        await page.click(`${row(1)} .torrent-name`);
        assert.match(await page.innerText("#details"), /The beta/);
        await page.waitForSelector("#details .piece-map canvas");
        await page.click("#btn-piece-view");
        assert.match(await page.textContent("#btn-piece-view"), /bar/i);
        await page.click("[data-tab=files]"); assert.match(await page.innerText("#details"), /a\.bin/);
        await page.click("[data-tab=peers]"); assert.match(await page.innerText("#details"), /I2PSnark/);
        await page.click("[data-tab=trackers]"); assert.match(await page.innerText("#details"), /postman/);
        await page.fill("#tracker-input", "http://new.i2p/ann");
        await page.click("#btn-refresh"); // a refresh keeps what was typed
        await page.waitForTimeout(200);
        assert.equal(await page.inputValue("#tracker-input"), "http://new.i2p/ann");
        assert.equal(await page.textContent("#btn-add-tracker"), "Add tracker for all torrents");
        await page.click("#btn-add-tracker");
        await page.waitForSelector(".toast");
        assert.deepEqual(server.sent("torrent-set"), [{ ids: [1], trackerAdd: ["http://new.i2p/ann"] }]);
        await page.focus("#btn-refresh");
        await page.keyboard.press("Escape");
        assert.equal(await page.isVisible("#details"), false);
    });
});

test("no tracker can be added without a password", async () => {
    await ui({ torrents: [torrent(1, "a")], readOnly: { trackers: "Set rpcauth = true." } }, async page => {
        await page.click('.torrent-row[data-id="1"]');
        await page.click("[data-tab=trackers]");
        assert.match(await page.innerText("#details"), /Set rpcauth = true\./);
        assert.match(await page.innerText("#details"), /postman/);
        assert.equal(await page.$("#btn-add-tracker"), null);
    });
});

test("private torrents say so", async () => {
    const one = torrent(1, "secret", { isPrivate: true }), two = torrent(2, "open");
    const lost = { ...torrent(3, "lost", { isPrivate: true }), trackerStats: [] };
    await ui({ torrents: [one, two, lost] }, async (page, server) => {
        await page.waitForSelector(".torrent-row");
        assert.ok(server.sent("torrent-get")[0].fields.includes("isPrivate"));
        await page.click(`${row(1)} .torrent-name`);
        assert.equal(await page.textContent("#details .badge"), "Private");
        await page.click(`${row(2)} .torrent-name`);
        assert.equal(await page.$("#details .badge"), null);
        await page.click(`${row(3)} .torrent-name`);
        await page.click("[data-tab=trackers]");
        assert.match(await page.innerText("#details"), /can't find new peers/);
    });
});

test("startup delay is visible", async () => {
    await ui({ torrents: [torrent(1, "a", { status: 0 })], secondsToStart: 700 }, async (page, server) => {
        await page.waitForSelector("#startup:not([hidden])");
        assert.match(await page.textContent("#startup"), /start in 12 min/);
        server.options.secondsToStart = 0;
        await page.click("#btn-refresh");
        await page.waitForSelector("#startup", { state: "hidden" });
    });
});

test("context menu", async () => {
    await list({}, async (page, server) => {
        await page.click(row(3), { button: "right" });
        assert.deepEqual(await page.$$eval("#rcm [data-action]", i => i.map(x => x.dataset.action)), ["start", "verify", "magnet", "delete", "delete_files"]);
        await page.click("#rcm [data-action=start]");
        await page.waitForSelector(".toast");
        assert.deepEqual(server.sent("torrent-start"), [{ ids: [3] }]);
        assert.equal(await page.isVisible("#rcm"), false);
    });
});

test("DHT hashes", async () => {
    await list({}, async page => {
        await page.waitForSelector("#btn-dht:not([hidden])");
        assert.match(await page.textContent("#btn-dht"), /143/);
        await page.click("#btn-dht");
        await page.waitForSelector("#dht-panel:not([hidden])");
        assert.match(await page.textContent("#dht-panel"), /abab/);
    });
});

test("panels collapse and remember it", async () => {
    await list({}, async page => {
        await page.click(`${row(1)} .torrent-name`);
        await page.click("#btn-toggle-filters");
        await page.click("#btn-toggle-details");
        assert.equal(await page.isVisible("#search-input"), false);
        assert.equal(await page.isVisible("#details .details-body"), false);
        assert.equal(await page.getAttribute("#btn-toggle-details", "aria-expanded"), "false");
        await page.reload();
        await page.waitForSelector(".torrent-row");
        assert.equal(await page.isVisible("#search-input"), false);
        await page.click("#btn-toggle-filters");
        assert.equal(await page.isVisible("#search-input"), true);
    });
    await list({ settings: { "collapsible-panels": false } }, async page => {
        await page.evaluate(() => localStorage.setItem("i2pd_torrents_collapsed", '["filters","details"]'));
        await page.reload();
        await page.waitForSelector(".torrent-row");
        assert.equal(await page.isVisible("#search-input"), true);
        assert.equal(await page.isVisible("#btn-toggle-filters"), false);
    });
});

test("problems of i2pd and lost connections are visible", async () => {
    await list({ problems: ["The data directory /mnt/x was not available"], settings: { "refresh-seconds": 2 } }, async (page, server) => {
        assert.match(await page.innerText("#notices"), /\/mnt\/x was not available/);
        server.failing = true;
        await page.waitForSelector("#error:not([hidden])", { timeout: 5000 });
        server.failing = false;
        await page.waitForSelector("#error", { state: "hidden", timeout: 5000 });
    });
});

test("empty list says what to do", async () => {
    await ui({}, async page => {
        await page.waitForSelector(".empty-state");
        assert.match(await page.innerText(".empty-state"), /Add/);
    });
});

test("names from the network stay text", async () => {
    const name = "<img src=x onerror=alert(1)>";
    await list({ torrents: [torrent(1, name)] }, async page => {
        assert.deepEqual(await names(page), [name]);
        assert.equal(await page.$$eval("#app img", i => i.length), 0);
    });
});

for (const width of [360, 768, 1440])
    test(`no sideways scrolling of the page at ${width} px`, async () => {
        const long = [torrent(1, "a.very.long.name.without.any.space".repeat(5), { done: 0.5, down: 5e6, peers: 9 }), ...three().slice(1)];
        await list({ torrents: long, width }, async page => {
            const fits = async where => assert.ok(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth), where);
            await fits("list");
            if (width === 360) {
                assert.equal(await page.isVisible("thead"), false);
                assert.equal(await page.isVisible("#sort-select"), true);
                await page.selectOption("#sort-select", "name");
                assert.equal((await names(page)).at(-1), "Gamma");
            }
            await page.click(`${row(1)} .torrent-name`);
            for (const tab of ["overview", "files", "peers", "trackers"]) { await page.click(`[data-tab=${tab}]`); await fits(tab); }
            await page.click("#btn-delete"); await fits("delete");
            await page.keyboard.press("Escape");
            for (const area of ["files", "bandwidth", "trackers", "tunnels", "display", "access"]) {
                await page.goto(`${page.url().split("#")[0]}#/settings/${area}`);
                await page.waitForSelector(`#settings [data-area=${area}][aria-current]`);
                await fits(area);
            }
        });
    });
