import { after, before } from "node:test";
import assert from "node:assert/strict";
import { chromium } from "playwright";
import { startServer } from "./server.mjs";

let browser;
before(async () => { browser = await chromium.launch(); });
after(async () => { await browser?.close(); });

// opens the UI and checks at the end that there were no script errors and no CSP violations
export async function ui(options, run) {
    const server = await startServer(options);
    const context = await browser.newContext({ viewport: { width: options.width || 1280, height: 900 }, colorScheme: options.colorScheme || "dark" });
    const page = await context.newPage();
    page.setDefaultTimeout(5000);
    const errors = [];
    page.on("pageerror", e => errors.push(e.message));
    page.on("console", m => { if (/Content Security Policy/i.test(m.text())) errors.push(m.text()); });
    try {
        await page.goto(server.url + (options.path || ""));
        if (options.signIn) await signIn(page);
        if (options.path !== "login.html" && (!options.auth || options.signIn)) await page.waitForSelector("#app:not([hidden])");
        await run(page, server, context);
        assert.deepEqual(errors, []);
    } finally {
        await context.close();
        await server.close();
    }
}

export async function signIn(page, password = "secret") {
    await page.waitForURL(/login\.html$/);
    await page.fill("#login-username", "i2p");
    await page.fill("#login-password", password);
    await page.click("#login-submit");
}

export const names = page => page.$$eval(".torrent-row .torrent-name", rows => rows.map(r => r.textContent));
