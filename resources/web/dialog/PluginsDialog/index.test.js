// Regression tests for the Plugins dialog update control.
// Run: node resources/web/dialog/PluginsDialog/index.test.js
"use strict";

const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");
const { test } = require("node:test");
const assert = require("node:assert/strict");

// index.js is a browser script, not a module. Load it the way the page does, with just enough of
// the host globals present for its top-level declarations. Only pure render helpers are exercised.
function loadPluginDialog() {
  const context = {
    console,
    T: (_key, fallback) => (fallback === undefined ? _key : fallback)
  };
  context.window = context;
  vm.createContext(context);
  vm.runInContext(fs.readFileSync(path.join(__dirname, "index.js"), "utf8"), context);
  return context;
}

test("update control stays disabled while the plugin is loading", () => {
  const dialog = loadPluginDialog();
  const button = { hidden: true, disabled: false };

  dialog.ApplyDetailUpdateButton(button, { status: "Loading", update_status: "update_available" });

  assert.equal(button.hidden, false, "an available update is shown while loading");
  assert.equal(button.disabled, true, "the update must not be startable during a load");
});

test("update control is enabled once loading finishes", () => {
  const dialog = loadPluginDialog();
  const button = { hidden: true, disabled: true };

  dialog.ApplyDetailUpdateButton(button, { status: "Activated", update_status: "update_available" });

  assert.equal(button.hidden, false);
  assert.equal(button.disabled, false);
});

test("update control stays hidden when no update is available, even while loading", () => {
  const dialog = loadPluginDialog();
  const button = { hidden: false, disabled: true };

  dialog.ApplyDetailUpdateButton(button, { status: "Loading", update_status: "normal" });

  assert.equal(button.hidden, true);
});

test("update all control counts the plugins with an update and hides when there are none", () => {
  const dialog = loadPluginDialog();
  const button = { hidden: true, textContent: "" };
  dialog.document = { getElementById: (id) => (id === "update_all_btn" ? button : null) };

  vm.runInContext(`
    pluginsById.set("a", { plugin_key: "a", update_status: "update_available" });
    pluginsById.set("b", { plugin_key: "b", update_status: "normal" });
    pluginsById.set("c", { plugin_key: "c", update_status: "update_available" });
    pluginsById.set("d", { plugin_key: "d", update_status: "unauthorized" });
  `, dialog);
  dialog.RenderUpdateAllButton();
  assert.equal(button.hidden, false);
  assert.equal(button.textContent, "Update all (2)");

  vm.runInContext(`pluginsById.clear(); pluginsById.set("b", { plugin_key: "b", update_status: "normal" });`, dialog);
  dialog.RenderUpdateAllButton();
  assert.equal(button.hidden, true);
});

test("update all control stays disabled while a plugin it would update is loading", () => {
  const dialog = loadPluginDialog();
  const button = { hidden: true, disabled: false, textContent: "" };
  dialog.document = { getElementById: (id) => (id === "update_all_btn" ? button : null) };

  vm.runInContext(`
    pluginsById.set("a", { plugin_key: "a", status: "Activated", update_status: "update_available" });
    pluginsById.set("b", { plugin_key: "b", status: "Loading", update_status: "update_available" });
  `, dialog);
  dialog.RenderUpdateAllButton();
  assert.equal(button.hidden, false);
  assert.equal(button.disabled, true, "the native update refuses a plugin whose load is in progress");

  vm.runInContext(`pluginsById.get("b").status = "Activated"; pluginsById.set("c", { plugin_key: "c", status: "Loading", update_status: "normal" });`, dialog);
  dialog.RenderUpdateAllButton();
  assert.equal(button.disabled, false, "a loading plugin without an update does not block the others");
});

test("update all sends one request per click until the plugin list is sent again", () => {
  const dialog = loadPluginDialog();
  const sent = [];
  const button = { hidden: true, disabled: false, textContent: "" };
  dialog.document = { getElementById: (id) => (id === "update_all_btn" ? button : null) };
  dialog.SendWXMessage = (text) => sent.push(JSON.parse(text).command);

  vm.runInContext(`pluginsById.set("a", { plugin_key: "a", status: "Activated", update_status: "update_available" });`, dialog);
  dialog.RenderUpdateAllButton();
  dialog.UpdateAllPlugins();
  dialog.UpdateAllPlugins();
  assert.deepEqual(sent, ["update_all_plugins"], "a double click must not start a second batch");
  assert.equal(button.disabled, true);

  // The native side sends the list after the batch, or after Cancel, which enables the button again.
  dialog.RenderUpdateAllButton();
  assert.equal(button.disabled, false);
  dialog.UpdateAllPlugins();
  assert.deepEqual(sent, ["update_all_plugins", "update_all_plugins"]);
});

test("a permission source's boolean switches reach the draft with their values", () => {
  const dialog = loadPluginDialog();
  const draft = { values: {}, edits: {}, additions: {} };

  dialog.MergePermissionSource(draft, { threading: true, tools: false, full_access: false, fs_read: ["/a"] });

  assert.equal(draft.values.threading, true);
  assert.equal(draft.values.tools, false, "the OrcaSlicer tools switch shows its stored value");
  assert.deepEqual(Array.from(draft.values.fs_read), ["/a"]);
  assert.equal(draft.values.full_access, undefined, "full access is its own control, not a permission row");

  dialog.MergePermissionSource(draft, { threading: true, tools: true, fs_read: [] });
  assert.equal(draft.values.tools, true);
});
