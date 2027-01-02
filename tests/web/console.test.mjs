// Web console of a real i2pd. I2PD is the path of the binary, without it these tests are skipped
import { after, before, test } from "node:test";
import assert from "node:assert/strict";
import { spawn, execFileSync } from "node:child_process";
import fs from "node:fs";
import net from "node:net";
import os from "node:os";
import path from "node:path";
import { chromium } from "playwright";

const I2PD = process.env.I2PD;
const PASS = "pässword & \"more\"+%";
const options = { skip: I2PD ? false : "I2PD is not set" };
let browser;
before(async () => { if (I2PD) browser = await chromium.launch(); });
after(async () => { await browser?.close(); });

const freePort = () => new Promise(resolve => {
    const s = net.createServer().listen(0, "127.0.0.1", () => { const { port } = s.address(); s.close(() => resolve(port)); });
});

async function startConsole(args = []) {
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), "i2pd-console-")), port = await freePort();
    const log = path.join(dir, "log");
    fs.writeFileSync(path.join(dir, "i2pd.conf"), `[http]\nauth = true\nuser = admin\npass = ${PASS}\n[reseed]\nurls =\n`);
    const child = spawn(I2PD, [`--datadir=${dir}`, `--conf=${dir}/i2pd.conf`, `--http.port=${port}`, "--log=file", `--logfile=${log}`,
        "--address4=127.0.0.1", "--ntcp2.published=false", "--ssu2.enabled=false", "--httpproxy.enabled=false", "--socksproxy.enabled=false",
        "--sam.enabled=false", ...args], { stdio: ["ignore", "ignore", "inherit"] });
    const ended = new Promise(resolve => child.on("exit", resolve));
    const url = `http://127.0.0.1:${port}/`;
    for (let i = 0; ; i++) {
        try { await fetch(url); break; } catch (e) { if (i > 100 || child.exitCode !== null) throw e; await new Promise(r => setTimeout(r, 100)); }
    }
    return { url, port, log, child, ended, close: async () => { child.kill("SIGKILL"); await ended; fs.rmSync(dir, { recursive: true }); } };
}

async function run(t, args, f, contextOptions = {}) {
    const server = await startConsole(args);
    const context = await browser.newContext(contextOptions);
    const page = await context.newPage();
    page.setDefaultTimeout(8000);
    const errors = [];
    page.on("pageerror", e => errors.push(e.message));
    page.on("console", m => { if (/Content Security Policy/i.test(m.text())) errors.push(m.text()); });
    try {
        await f(page, server, context);
        assert.deepEqual(errors, []);
    } finally {
        await context.close();
        await server.close();
    }
}

async function signIn(page, password = PASS) {
    await page.fill("#login-username", "admin");
    await page.fill("#login-password", password);
    await page.click("#login-submit");
}
const basic = (password = PASS) => ({ Authorization: "Basic " + Buffer.from(`admin:${password}`).toString("base64") });
const html = { Accept: "text/html,application/xhtml+xml" };
const get = (url, headers = {}, init = {}) => fetch(url, { headers, redirect: "manual", ...init });

test("the sign-in page is a plain form for password managers", options, t => run(t, [], async (page, { url }) => {
    await page.goto(url);
    assert.equal(new URL(page.url()).search, "?page=login");
    assert.equal(await page.$$eval("form", f => f.length), 1);
    assert.deepEqual(await page.$$eval("input:not([type=hidden])", i => i.map(x => [x.type, x.name, x.autocomplete])),
        [["text", "username", "username"], ["password", "password", "current-password"], ["checkbox", "remember", ""]]);
    assert.ok(!(await page.content()).includes("brand-badge")); // no version, no status for strangers
    await page.focus("#login-password");
    await page.keyboard.press("Tab"); await page.keyboard.press("Tab");
    assert.equal(await page.evaluate(() => document.activeElement.id), "login-submit");
}));

for (const javaScriptEnabled of [true, false])
    test(`wrong password, right password, asked page, sign out (JavaScript: ${javaScriptEnabled})`, options, t => run(t, [], async (page, { url }, context) => {
        await page.goto(url + "?page=addressbook&view=subs");
        await signIn(page, "wrong");
        assert.equal((await page.textContent("#login-error")).trim(), "Wrong username or password.");
        assert.equal(await page.inputValue("#login-username"), "admin");
        assert.equal(await page.inputValue("#login-password"), "");
        await signIn(page);
        await page.waitForSelector(".topbar");
        assert.equal(new URL(page.url()).search, "?page=addressbook&view=subs");
        const [cookie] = await context.cookies();
        assert.equal(cookie.name, "i2pd_console");
        assert.ok(cookie.httpOnly && cookie.sameSite === "Strict" && cookie.path === "/" && cookie.expires === -1);
        assert.match(cookie.value, /^[0-9a-f]{64}$/);
        // commands still work with the session
        await page.goto(url + "?page=commands");
        await page.click("button:text('Run peer test')");
        await page.waitForSelector(".notice-ok");
        // the sign-in page isn't needed any more
        await page.goto(url + "?page=login");
        assert.equal(new URL(page.url()).search, "");
        await page.click("#sign-out");
        await page.waitForSelector("#login-form");
        assert.match(await page.textContent(".notice"), /signed out/);
        assert.deepEqual(await context.cookies(), []);
        assert.equal((await get(url, { ...html, Cookie: `i2pd_console=${cookie.value}` })).status, 303); // not valid any more
    }, { javaScriptEnabled }));

test("keep me signed in", options, t => run(t, [], async (page, { url }, context) => {
    await page.goto(url);
    await page.check("#login-remember");
    await signIn(page);
    await page.waitForSelector(".topbar");
    const days = ((await context.cookies())[0].expires - Date.now() / 1000) / 86400;
    assert.ok(days > 29.9 && days < 30.1);
}));

test("an open page goes to the sign-in page when the session ended", options, t => run(t, [], async (page, { url }, context) => {
    await page.goto(url + "?page=commands");
    await signIn(page);
    await page.selectOption("[name=refresh]", "5");
    await page.click("form button.btn-primary");
    await page.goto(url);
    await context.clearCookies();
    await page.waitForSelector("#login-form", { timeout: 9000 }); // without the dialog of the browser
    assert.match(await page.textContent(".notice"), /expired/);
}));

test("scripts use the Authorization header as before", options, t => run(t, [], async (page, { url }) => {
    let r = await get(url);
    assert.equal(r.status, 401);
    assert.match(r.headers.get("www-authenticate"), /^Basic /);
    r = await get(url, basic());
    assert.equal(r.status, 200);
    assert.equal(r.headers.get("set-cookie"), null);
    assert.ok(!(await r.text()).includes("sign-out")); // nothing to sign out of
    r = await get(url, { ...basic("wrong"), ...html });
    assert.equal(r.status, 401);
    r = await get(url + "?page=api_stats", { "X-Requested-With": "i2pd-web" });
    assert.equal(r.status, 401);
    assert.equal(r.headers.get("www-authenticate"), null);
    assert.equal((await get(url + "?asset=console.css")).status, 200);
    assert.equal((await get(url + "?asset=other")).status, 404);
}));

test("the session is found in any Cookie header", options, t => run(t, [], async (page, { url, port }, context) => {
    await page.goto(url);
    await signIn(page);
    await page.waitForSelector(".topbar");
    const [{ value }] = await context.cookies();
    const status = (...cookies) => new Promise((resolve, reject) => {
        let data = "";
        const s = net.connect(port, "127.0.0.1", () => s.write("GET / HTTP/1.1\r\nHost: localhost\r\n" + cookies.map(c => `Cookie: ${c}\r\n`).join("") + "\r\n"));
        s.on("data", d => data += d).on("end", () => resolve(data.slice(9, 12))).on("error", reject);
    });
    assert.equal(await status("a=b", `i2pd_console=${value}`), "200");
    assert.equal(await status(`a=b;\ti2pd_console=${value} ; c=d`), "200");
    assert.equal(await status(`xi2pd_console=${value}`, `i2pd_console=${value}0`, "i2pd_console="), "401");
}));

test("redirects stay inside of the console", options, t => run(t, [], async (page, { url }) => {
    const login = next => get(url + "?page=login", { ...html, "Content-Type": "application/x-www-form-urlencoded" },
        { method: "POST", body: new URLSearchParams({ username: "admin", password: PASS, next }) });
    for (const bad of ["//evil.example", "https://evil.example/", "/\\evil.example", "page=x\r\nSet-Cookie: a=b", "page=\"><script>", "page=login", "page=logout", "cmd=x"]) {
        const r = await login(bad);
        assert.equal(r.status, 303, bad);
        assert.equal(r.headers.get("location"), "/", bad);
    }
    assert.equal((await login("page=logs&level=warn")).headers.get("location"), "/?page=logs&level=warn");
    const r = await get(url + "?page=login&next=%22%3E%3Cscript%3Ealert(1)%3C/script%3E", html);
    assert.ok(!(await r.text()).includes("<script>alert"));
}));

test("lockout: shared by form and header, not for who is signed in", options, t => run(t, [], async (page, { url }) => {
    await page.goto(url);
    await signIn(page);
    await page.waitForSelector(".topbar");
    const other = await (await page.context().browser().newContext()).newPage();
    await other.goto(url);
    for (let i = 0; i < 5; i++) { await signIn(other, "wrong"); await other.waitForSelector("#login-error"); }
    for (let i = 0; i < 5; i++) await get(url, basic("wrong"));
    await signIn(other);
    assert.match(await other.textContent("#login-error"), /few minutes/);
    const r = await get(url, basic());
    assert.equal(r.status, 429);
    assert.ok(Number(r.headers.get("retry-after")) > 200);
    await page.reload();
    await page.waitForSelector(".topbar");
    await other.context().close();
}));

test("another host name gets no sign-in page", options, t => run(t, [], async (page, { port }) => {
    const answer = await new Promise((resolve, reject) => {
        let data = "";
        const s = net.connect(port, "127.0.0.1", () => s.write("GET / HTTP/1.1\r\nHost: evil.example\r\nAccept: text/html\r\n\r\n"));
        s.on("data", d => data += d).on("end", () => resolve(data)).on("error", reject);
    });
    assert.match(answer, /^HTTP\/1.1 403/);
}));

test("cookie behind a proxy with HTTPS and another path", options, t => run(t, ["--http.webroot=/console/"], async (page, { url }) => {
    const r = await get(url + "console/?page=login", { ...html, "X-Forwarded-Proto": "https", "Content-Type": "application/x-www-form-urlencoded" },
        { method: "POST", body: new URLSearchParams({ username: "admin", password: PASS, next: "page=logs" }) });
    assert.equal(r.headers.get("location"), "/console/?page=logs");
    assert.match(r.headers.get("set-cookie"), /; Path=\/console\/; HttpOnly; SameSite=Strict; Secure$/);
}));

test("without http.auth there is no sign-in page", options, t => run(t, ["--http.auth=false"], async (page, { url }) => {
    await page.goto(url);
    await page.waitForSelector(".topbar");
    assert.equal(await page.$("#sign-out"), null);
    await page.goto(url + "?page=login");
    assert.equal(new URL(page.url()).search, "");
}));

test("graceful shutdown leads to the main page, which says when i2pd has stopped", options, t => run(t, [], async (page, { url, child, ended }) => {
    await page.goto(url + "?page=commands");
    await signIn(page);
    page.on("dialog", d => d.accept());
    await page.click("button:text('Start graceful shutdown')");
    await page.waitForSelector("#shutdown-notice:not([hidden])", { timeout: 12000 });
    assert.equal(new URL(page.url()).search, "");
    // without transit tunnels i2pd stops at once
    await ended;
    await page.waitForFunction(() => /i2pd has stopped/.test(document.body.textContent));
}));

test("countdown of a longer shutdown, cancelled by somebody else", options, t => run(t, ["--http.auth=false"], async (page, { url }) => {
    // needs transit tunnels, so the numbers are replaced
    let left = 62;
    await page.route("**/?page=api_stats", async route => {
        const response = await route.fetch();
        await route.fulfill({ response, json: { ...await response.json(), shutdownIn: left } });
    });
    await page.route(url, async route => {
        const response = await route.fetch();
        await route.fulfill({ response, body: (await response.text()).replace('data-left="0"', `data-left="${left}"`) });
    });
    await page.goto(url);
    const shown = () => page.textContent("#st-shutdown");
    await page.waitForFunction(() => document.getElementById("st-shutdown").textContent === "1:00");
    left = 9; // i2pd knows better
    await page.waitForFunction(() => /^0:0[89]$/.test(document.getElementById("st-shutdown").textContent));
    assert.ok(await page.isVisible("#shutdown-notice"), await shown());
    left = 0;
    await page.waitForSelector("#shutdown-notice", { state: "hidden" });
    // a proxy answers when i2pd is gone
    left = 5;
    await page.reload();
    await page.waitForSelector("#shutdown-notice:not([hidden])");
    await page.route("**/?page=api_stats", route => route.fulfill({ status: 502, body: "Bad Gateway" }));
    await page.waitForFunction(() => document.getElementById("shutdown-notice").textContent === "i2pd has stopped.");
}));

test("no file descriptors: the console waits and goes on", options, t => run(t, [], async (page, { url, port, log, child }) => {
    const soft = /Max open files\s+(\d+)/.exec(fs.readFileSync(`/proc/${child.pid}/limits`, "utf8"))[1];
    const used = new Set(fs.readdirSync(`/proc/${child.pid}/fd`).map(Number));
    let free = 0;
    while (used.has(free)) free++;
    execFileSync("prlimit", ["--pid", String(child.pid), `--nofile=${free}:`]); // soft limit only
    const answer = get(url, basic());
    await new Promise(r => setTimeout(r, 2500));
    const errors = (fs.readFileSync(log, "utf8").match(/handling accept/g) || []).length;
    assert.ok(errors >= 1 && errors <= 4, `${errors} errors`);
    execFileSync("prlimit", ["--pid", String(child.pid), `--nofile=${soft}:`]);
    assert.equal((await answer).status, 200);
}));
