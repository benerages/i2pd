import { test } from "node:test";
import assert from "node:assert/strict";
import { ui, signIn } from "./helper.mjs";
import { torrent } from "./server.mjs";

const torrents = () => [torrent(1, "debian")];

test("signed out: the sign-in page comes first and nothing of the torrent view was visible", async () => {
    await ui({ auth: true, torrents: torrents() }, async (page, server) => {
        await page.waitForURL(/login\.html$/);
        assert.deepEqual(server.calls, []); // no torrent data was even asked for
        assert.equal(await page.$$eval("form", f => f.length), 1);
        assert.deepEqual(await page.$$eval("input", i => i.map(x => [x.type, x.autocomplete])),
            [["text", "username"], ["password", "current-password"], ["checkbox", ""]]);
    });
});

test("main page shows nothing while the session is unknown", async () => {
    await ui({ torrents: torrents() }, async page => {
        await page.route("**/rpc/session", () => {}); // never answers
        await page.reload();
        await page.waitForTimeout(200);
        assert.equal((await page.innerText("body")).trim(), "");
    });
});

test("wrong password is reported, the right one opens the torrents", async () => {
    await ui({ auth: true, torrents: torrents() }, async page => {
        await signIn(page, "wrong");
        await page.waitForSelector("#login-error:not([hidden])");
        assert.equal(await page.textContent("#login-error"), "Wrong username or password.");
        assert.equal(await page.inputValue("#login-username"), "i2p");
        await signIn(page);
        await page.waitForSelector(".torrent-row");
        assert.ok(!page.url().includes("login"));
    });
});

test("lockout and blocked cookies are explained", async () => {
    await ui({ auth: true, lockedOut: true }, async page => {
        await signIn(page);
        await page.waitForSelector("#login-error:not([hidden])");
        assert.match(await page.textContent("#login-error"), /few minutes/);
    });
    await ui({ auth: true, cookiesBlocked: true }, async page => {
        await signIn(page);
        await page.waitForSelector("#login-error:not([hidden])");
        assert.match(await page.textContent("#login-error"), /cookie/);
    });
});

test("after sign-in the last own view opens again", async () => {
    await ui({ auth: true, path: "#/settings/display", signIn: true }, async page => {
        await page.waitForSelector("#settings:not([hidden])");
        assert.ok(page.url().endsWith("/web/#/settings/display"));
    });
});

test("a stored foreign address is ignored", async () => {
    for (const bad of ["https://evil.example/", "//evil.example", "#/settings/display/../../x", "javascript:alert(1)"]) {
        await ui({ auth: true, path: "login.html" }, async (page, server) => {
            await page.evaluate(v => sessionStorage.setItem("i2pd_torrents_return", v), bad);
            await signIn(page);
            await page.waitForSelector("#torrent-view:not([hidden])");
            assert.ok([server.url, `${server.url}#/`].includes(page.url()));
        });
    }
});

test("without rpcauth the sign-in page never appears", async () => {
    await ui({ torrents: torrents() }, async page => {
        await page.waitForSelector(".torrent-row");
        assert.equal(await page.isVisible("#btn-logout"), false);
    });
    await ui({ path: "login.html" }, async page => { await page.waitForSelector("#torrent-view:not([hidden])"); });
});

test("an expired session leads to the sign-in page", async () => {
    await ui({ auth: true, signIn: true, torrents: torrents(), settings: { "refresh-seconds": 2 } }, async (page, server) => {
        await page.waitForSelector(".torrent-row");
        server.sessions.clear();
        await page.waitForURL(/login\.html$/, { timeout: 5000 });
        assert.match(await page.textContent("#login-notice"), /expired/);
    });
});

test("signing out", async () => {
    await ui({ auth: true, signIn: true, torrents: torrents() }, async (page, server) => {
        await page.waitForSelector(".torrent-row");
        await page.click("#btn-logout");
        await page.waitForURL(/login\.html$/);
        assert.equal(server.sessions.size, 0);
        assert.equal(await page.isVisible("#login-notice"), true);
        await page.goto(server.url);
        await page.waitForURL(/login\.html$/);
    });
});
