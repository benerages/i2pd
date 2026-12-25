// Bitwarden moves its menu above every <dialog> and popover it finds and reports the page if that happens too often.
// Without any of them our page can't cause that.
import { test } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { ui } from "./helper.mjs";
import { WEB, torrent } from "./server.mjs";

test("no source file uses the top layer", () => {
    for (const file of fs.readdirSync(WEB))
        assert.doesNotMatch(fs.readFileSync(path.join(WEB, file), "utf8"), /<dialog|createElement\(["']dialog|\bpopover\b|showModal|showPopover|requestFullscreen/i, file);
});

test("no dialog and no popover in any view", async () => {
    const check = async (page, where) => assert.equal(await page.$$eval("dialog, [popover], :modal, :popover-open", e => e.length), 0, where);
    await ui({ auth: true, path: "login.html" }, page => check(page, "login"));
    await ui({ torrents: [torrent(1, "a"), torrent(2, "b")] }, async page => {
        await page.waitForSelector(".torrent-row");
        await check(page, "list");
        await page.click("#btn-add"); await check(page, "add");
        await page.keyboard.press("Escape");
        await page.click(".torrent-row .torrent-name");
        for (const tab of ["files", "peers", "trackers", "overview"]) { await page.click(`[data-tab=${tab}]`); await check(page, tab); }
        await page.click(".torrent-row", { button: "right" }); await check(page, "menu");
        await page.click("#rcm [data-action=delete]"); await check(page, "delete");
        await page.keyboard.press("Escape");
        await page.click("#btn-dht"); await check(page, "dht");
        await page.keyboard.press("Escape");
        for (const area of ["files", "bandwidth", "trackers", "tunnels", "display", "access"]) {
            await page.goto(`${page.url().split("#")[0]}#/settings/${area}`);
            await page.waitForSelector(`#settings [data-area=${area}][aria-current]`);
            await check(page, area);
        }
    });
});
