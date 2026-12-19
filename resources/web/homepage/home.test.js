const assert = require("assert");
const fs = require("fs");
const path = require("path");
const vm = require("vm");

const pageDir = __dirname;
const repoDir = path.join(pageDir, "..", "..", "..");

function readPage(relative) {
  return fs.readFileSync(path.join(pageDir, relative), "utf8");
}

// jQuery stand-in: one chainable node per selector, and .html() keeps what the page rendered
// so the test can inspect the generated markup.
function loadHomePage() {
  const sent = [];
  const rendered = {};
  let translates = 0;
  const nodes = new Map();

  function nodeFor(key) {
    if (!nodes.has(key)) {
      const node = { length: 0, html(value) { rendered[key] = value; return node; } };
      for (const method of ["hide", "show", "attr", "is", "offset", "width", "height", "trigger",
                            "off", "on", "mousedown", "mousemove", "bind", "prop", "text",
                            "css", "addClass", "removeClass", "toggleClass", "closest", "data", "find",
                            "click"])
        node[method] = () => node;
      nodes.set(key, node);
    }
    return nodes.get(key);
  }

  const ctx = {
    console, JSON, Date, Math, decodeURI, encodeURI, isNaN, parseInt, parseFloat,
    $: selector => nodeFor(typeof selector === "string" ? selector : "document"),
    T: (key, fallback) => (fallback === undefined ? key : fallback),
    TranslatePage: () => { translates++; },
    navigator: { userAgent: "BBL-Slicer" }
  };
  ctx.window = ctx;
  ctx.document = { querySelectorAll: () => [], location: { href: "" } };
  // SendWXMessage() in globalapi.js forwards here; keep the real function in the loop.
  ctx.wx = { postMessage: message => sent.push(JSON.parse(message)) };
  vm.createContext(ctx);

  // Same order and set as the <script> tags in index.html.
  for (const file of ["../include/globalapi.js", "js/home.js", "js/home-calibration-button.js"])
    vm.runInContext(readPage(file), ctx, { filename: file });

  return { ctx, sent, rendered, get translates() { return translates; } };
}

const page = loadHomePage();

// The two tiles that open a project must still reach the app. A page script that fails to
// parse leaves these undefined, and the tiles then do nothing at all.
page.ctx.OnClickNewProject();
page.ctx.OnClickOpenProject();
assert.deepStrictEqual(
  page.sent.map(message => message.command),
  ["homepage_newproject", "homepage_openproject"],
  "New Project and Open Project each send their own command"
);
assert.deepStrictEqual(
  page.sent.map(message => typeof message.sequence_id),
  ["number", "number"],
  "the app matches replies by sequence_id, so every command carries one"
);

// Every handler the markup names must exist, so a renamed or deleted function cannot leave a
// tile pointing at nothing. Commented-out markup is ignored.
const markup = readPage("index.html").replace(/<!--[\s\S]*?-->/g, "");
const handlers = [...markup.matchAll(/\son[a-z]+="([A-Za-z_$][\w$]*)\(/gi)].map(match => match[1]);
assert.ok(handlers.length >= 6, "the page still wires its tiles inline");
for (const handler of new Set(handlers))
  assert.strictEqual(typeof page.ctx[handler], "function",
    `index.html calls ${handler}(), so a page script must define it`);

// global.css already renamed these tokens once. A stale name fails silently - the state keeps a
// transparent background and nothing points at home.css - so check every one resolves.
const homeCss = readPage("css/home.css");
const globalCss = fs.readFileSync(path.join(repoDir, "resources", "web", "include", "global.css"), "utf8");
const definedTokens = new Set([...homeCss.matchAll(/(--[\w-]+)\s*:/g)].map(match => match[1]));
for (const match of globalCss.matchAll(/(--[\w-]+)\s*:/g))
  definedTokens.add(match[1]);
for (const token of new Set([...homeCss.matchAll(/var\((--[\w-]+)/g)].map(match => match[1])))
  assert.ok(definedTokens.has(token),
    `home.css uses var(${token}), so home.css or global.css must define it`);

// One card per recent project, and a card without a usable timestamp must not offer the file
// action: ButtonStyleRegular plus [disabled] is what dims it in global.css.
page.ctx.ShowRecentFileList([
  { path: "C:\\models\\vase.3mf", time: "2026/12/1 10:00:00", project_name: "vase" },
  { path: "C:\\models\\gone.3mf", time: "--", project_name: "gone" }
]);
const list = page.rendered["#FileList"];
assert.ok(list, "the cards are rendered into #FileList");
assert.strictEqual(page.translates, 1, "the freshly inserted cards are translated once");

const cards = list.split('<div class="FileItem"').slice(1);
assert.strictEqual(cards.length, 2, "one card per recent project");

const [existing, missing] = cards;
assert.ok(existing.includes('fpath="C:\\models\\vase.3mf"'), "a card keeps its path");
assert.ok(existing.includes("ButtonStyleConfirm") && !existing.includes(" disabled"),
  "a card whose file is still there offers Show in folder");
assert.ok(missing.includes("ButtonStyleRegular") && missing.includes(" disabled"),
  "a card whose file is gone dims Show in folder instead of offering it");
assert.ok(missing.includes('data-i18n="show_in_folder"'), "the action keeps its string key");
assert.ok(missing.includes("FileActionsRemove"),
  "a card whose file is gone can still be removed from the list");

// The strings the cards ask for must exist in the table WebViewDialog.cpp hands the page,
// otherwise the action falls back to English in every language.
const dialogCpp = fs.readFileSync(path.join(repoDir, "src", "slic3r", "GUI", "WebViewDialog.cpp"), "utf8");
const tableStart = dialogCpp.indexOf("static json home_page_strings()");
assert.ok(tableStart >= 0, "WebViewDialog.cpp still holds the homepage string table");
const tableEnd = dialogCpp.indexOf("static json", tableStart + 10);
const table = dialogCpp.slice(tableStart, tableEnd < 0 ? dialogCpp.length : tableEnd);
const knownKeys = new Set([...table.matchAll(/\{"([a-z0-9_]+)",/g)].map(match => match[1]));

const usedKeys = [
  ...[...markup.matchAll(/data-i18n="([^"]+)"/g)].map(match => match[1]),
  ...[...list.matchAll(/data-i18n="([^"]+)"/g)].map(match => match[1])
];
for (const key of new Set(usedKeys))
  assert.ok(knownKeys.has(key),
    `the homepage uses data-i18n="${key}", so home_page_strings() must define it`);

console.log("home: ok");
