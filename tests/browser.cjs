// Optional end-to-end check: node tests/browser.cjs path/to/server
const assert = require("node:assert/strict");
const { spawn } = require("node:child_process");
const { once } = require("node:events");
const fs = require("node:fs/promises");
const net = require("node:net");
const path = require("node:path");
const { chromium } = require("playwright");

async function main() {
  const executable = path.resolve(process.argv[2]);
  const directory = await fs.mkdtemp(path.join(path.dirname(executable), "archive-browser-"));
  const socket = net.createServer();
  socket.listen(0, "127.0.0.1");
  await once(socket, "listening");
  const port = socket.address().port;
  await new Promise((resolve) => socket.close(resolve));
  const rootPassword = "BrowserTest739";
  const server = spawn(executable, [], {
    env: { ...process.env, ARCHIVEDB_BIND: "127.0.0.1", ARCHIVEDB_PORT: String(port),
      ARCHIVEDB_DATA_DIR: directory, ARCHIVEDB_ADMIN_PASSWORD: rootPassword },
    stdio: ["ignore", "pipe", "inherit"],
  });
  const stopped = once(server, "exit");
  let browser;
  try {
    await Promise.race([
      once(server.stdout, "data"),
      stopped.then(() => { throw new Error("Server exited before listening"); }),
    ]);
    browser = await chromium.launch();
    const alice = await browser.newPage({ timezoneId: "Asia/Shanghai" });
    const bob = await browser.newPage({ viewport: { width: 390, height: 844 }, isMobile: true, hasTouch: true });
    const errors = [];
    for (const page of [alice, bob]) {
      page.setDefaultTimeout(8000);
      page.on("pageerror", (error) => errors.push(error.message));
      page.on("dialog", (dialog) => dialog.accept());
      await page.goto(`http://127.0.0.1:${port}/`);
    }
    async function login(page, user, password) {
      await page.fill("#loginUser", user);
      await page.fill("#loginPass", password);
      await page.click("#btnLogin");
      await page.waitForSelector("#btnLogout");
    }
    async function submit(page, selector, method, route, status = 200) {
      const response = page.waitForResponse((r) =>
        new URL(r.url()).pathname === `/api/${route}` && r.request().method() === method);
      await page.click(selector);
      const r = await response;
      assert.equal(r.status(), status, await r.text());
      return r.json();
    }
    await login(alice, "root", rootPassword);
    await alice.click("#adminPanel summary");
    await alice.fill("#newUser", "lawyer");
    await alice.fill("#userPassword", "BrowserLawyer");
    await submit(alice, "#addUser", "POST", "users");
    await login(bob, "lawyer", "BrowserLawyer");
    assert.equal(await bob.locator("#adminPanel").isVisible(), false);
    for (const [id, value] of Object.entries({
      caseIdInput: "DraftA", clientInput: "委托人", thirdInput: "第三人",
    })) await alice.fill(`#${id}`, value);

    // It is Thursday the 10th locally, but still the 9th in UTC.
    await alice.clock.setFixedTime(new Date("2026-12-09T17:00:00Z"));
    const day = (page, iso) => page.locator(`#calendarDays button[data-date="${iso}"]`);
    await alice.click("#assignInput");
    assert.equal(await alice.textContent("#calendarSummary"), "12月10日，星期四");
    assert.equal(await alice.textContent("#calendarLunar"), "冬月初二");
    assert.equal(await alice.locator("#calendarDays button").first().getAttribute("data-date"), "2026-11-30");
    assert.equal(await day(alice, "2026-12-11").isDisabled(), true);
    assert.equal(await alice.isDisabled("#calendarNext"), true);
    await alice.click("#calendarToday");
    assert.equal(await alice.inputValue("#assignInput"), "2026-12-10");

    await alice.fill("#assignInput", "2024-2-29");
    await alice.locator("#assignInput").press("ArrowDown");
    assert.equal(await day(alice, "2024-02-29").getAttribute("aria-pressed"), "true");
    await alice.keyboard.press("ArrowRight");
    assert.equal(await alice.evaluate(() => document.activeElement.dataset.date), "2024-03-01");
    await alice.keyboard.press("Escape");
    assert.equal(await alice.inputValue("#assignInput"), "2024-2-29");
    await alice.getByRole("button", { name: "选择委托日期" }).click();
    await alice.fill("#calendarYear", "2021");
    await alice.locator("#calendarYear").press("Tab");
    await alice.selectOption("#calendarMonth", "1");
    await alice.click("#calendarPrev");
    assert.equal(await alice.inputValue("#calendarYear"), "2020");
    assert.equal(await alice.inputValue("#calendarMonth"), "12");
    await alice.selectOption("#calendarMonth", "1");
    await day(alice, "2020-01-01").click();
    await alice.fill("#judgeInput", "2019-12-31");
    assert.equal(await alice.locator("#assignInput").getAttribute("aria-invalid"), "true");
    await alice.fill("#judgeInput", "");
    assert.equal(await alice.locator("#assignInput").getAttribute("aria-invalid"), null);
    await alice.getByRole("button", { name: "选择结案日期" }).click();
    assert.equal(await day(alice, "2019-12-31").isDisabled(), true);
    await day(alice, "2020-01-02").click();
    let committedCreate;
    await alice.route("**/api/cases", async (route) => {
      if (route.request().method() !== "POST" || committedCreate) return route.continue();
      const response = await route.fetch();
      assert.equal(response.status(), 201);
      committedCreate = await response.json();
      await route.abort("connectionreset");
    });
    await alice.click("#btnSave");
    await alice.waitForSelector('#statusBar[data-tone="error"]');
    const original = await submit(alice, "#btnSave", "POST", "cases", 201);
    assert.deepEqual(original, committedCreate);
    assert.deepEqual([original.assign_date, original.judge_date], ["2020-01-01", "2020-01-02"]);
    await alice.unroute("**/api/cases");
    await alice.waitForSelector("#caseRows .row");
    await bob.click("#btnSearch");
    const dateCell = bob.locator('#caseRows td[data-label="委托日期"]');
    assert.equal(await dateCell.innerText(), "2020-01-01");
    assert.notEqual(await dateCell.evaluate((cell) => getComputedStyle(cell, "::before").content), "none");
    assert.equal(await bob.evaluate(() => document.documentElement.scrollWidth <= innerWidth), true);
    await bob.getByRole("button", { name: "编辑卷宗 DraftA" }).press("Enter");
    assert.equal(await bob.evaluate(() => document.activeElement.id), "editorTitle");
    await bob.tap("#assignInput");
    assert.equal(await day(bob, "2020-01-01").getAttribute("aria-pressed"), "true");
    assert.equal(await day(bob, "2020-01-03").isDisabled(), true);
    assert.equal(await bob.isDisabled("#calendarToday"), true);
    assert.equal(await bob.locator("#caseCalendar").evaluate((panel) => {
      const box = panel.getBoundingClientRect();
      return box.left >= 0 && box.right <= innerWidth && box.top >= 0 && box.bottom <= innerHeight;
    }), true);
    await bob.tap("#calendarClose");
    assert.equal(await bob.evaluate(() => document.activeElement.getAttribute("aria-label")), "选择委托日期");
    await bob.fill("#counterInput", "保留的草稿");
    await alice.fill("#caseIdInput", "DraftB");
    await alice.fill("#thirdInput", "");
    for (const name of ["选择委托日期", "选择结案日期"]) {
      await alice.getByRole("button", { name }).click();
      await alice.click("#calendarClear");
    }
    const renamed = await submit(alice, "#btnSave", "PUT", "case");
    assert.equal(renamed.uid, original.uid);
    assert.deepEqual([renamed.third_party, renamed.assign_date, renamed.judge_date], [null, null, null]);
    await submit(bob, "#btnSave", "PUT", "case", 409);
    await bob.waitForSelector("#conflictPanel");
    assert.equal(await bob.inputValue("#counterInput"), "保留的草稿");
    const renamedField = bob.locator("#latestRecord tr").filter({ has: bob.getByRole("rowheader", { name: "卷宗号" }) });
    assert.deepEqual(await renamedField.locator("td").allTextContents(), ["DraftA", "DraftB"]);
    await bob.click("#rebaseDraft");
    assert.equal(await bob.inputValue("#caseIdInput"), "DraftB");
    assert.equal(await bob.inputValue("#counterInput"), "保留的草稿");
    const merged = await submit(bob, "#btnSave", "PUT", "case");
    assert.equal(merged.uid, renamed.uid);
    assert.equal(merged.third_party, null);
    assert.equal(merged.counterpart, "保留的草稿");
    await alice.fill("#snapId", "Browser");
    await submit(alice, '[data-snapshot="create"]', "POST", "snapshot");
    await submit(alice, '[data-snapshot="restore"]', "POST", "snapshot");
    await alice.waitForSelector("#btnLogin");
    await bob.click("#btnSearch");
    await bob.waitForSelector("#btnLogin");
    assert.deepEqual(errors, []);
    console.log("Chromium: desktop/mobile calendar, lunar date, date limits, keyboard navigation, persisted selection/clear, lost reply, 409 draft comparison, rebase and restore logout passed.");
  } finally {
    await browser?.close();
    server.kill();
    await stopped;
    await fs.rm(directory, { recursive: true });
  }
}
main().catch((error) => { console.error(error); process.exitCode = 1; });
