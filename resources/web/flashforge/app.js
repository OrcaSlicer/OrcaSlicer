(() => {
  const el = (id) => document.getElementById(id);
  const nbsp = "\u00A0";

  let selectedFile = null;
  let allFiles = [];
  let commandBusy = false;
  let hostBusy = false;
  let pausePollUntil = 0;
  let tickInFlight = false;
  let cameraOn = false;
  let cameraUrl = "";
  let printerOnline = false;
  let machineKind = "unknown";
  let lastJobFile = "";
  let cachedInfo = null;
  let cachedHost = "";

  const specs = {
    nozzle: { min: 0, max: 240, step: 5, unit: "°C", cmd: "set_nozzle", key: "temp", actual: null, active: null },
    bed: { min: 0, max: 100, step: 5, unit: "°C", cmd: "set_bed", key: "temp", actual: null, active: null },
    speed: { min: 10, max: 200, step: 10, unit: "%", cmd: "set_speed", key: "percent", actual: 100, active: 100 },
  };

  const ui = {
    nozzle: { focused: false, staged: false, draft: null, committing: false },
    bed: { focused: false, staged: false, draft: null, committing: false },
    speed: { focused: false, staged: false, draft: null, committing: false },
  };

  const setBadge = (kind, text) => {
    const badge = el("status-badge");
    const map = { ok: "badge-ok", warn: "badge-warn", bad: "badge-bad" };
    badge.className = `badge ${map[kind] || "badge-warn"}`;
    el("status-badge-text").textContent = text;
  };

  const toast = (message, isError = false) => {
    const host = el("toast-host");
    const node = document.createElement("div");
    node.className = `toast${isError ? " toast-error" : ""}`;
    node.textContent = message;
    host.appendChild(node);
    setTimeout(() => node.remove(), 3000);
  };

  const fmtTemp = (v) => (v == null || Number.isNaN(Number(v)) ? "—" : `${Math.round(Number(v))}${nbsp}°C`);
  const fmtPct = (v) => `${Math.round(Number(v) || 0)}${nbsp}%`;
  const basename = (path) => {
    const s = String(path || "").trim();
    if (!s) return "";
    const parts = s.split(/[/\\]/);
    return parts[parts.length - 1] || s;
  };

  const stemExt = (name) => {
    const base = basename(name);
    const dot = base.lastIndexOf(".");
    if (dot <= 0) return { stem: base, ext: "" };
    return { stem: base.slice(0, dot), ext: base.slice(dot + 1) };
  };

  const titleCaseStatus = (raw) => {
    const s = String(raw || "").trim();
    if (!s) return "Unknown";
    const mapped = {
      READY: "Idle",
      BUILDING_FROM_SD: "Printing",
      PAUSED: "Paused",
      BUSY: "Busy",
    };
    if (mapped[s]) return mapped[s];
    return s.replace(/_/g, " ").toLowerCase().replace(/\b\w/g, (c) => c.toUpperCase());
  };

  const classifyMachine = (raw) => {
    const s = String(raw || "").trim().toUpperCase();
    if (s.includes("BUILDING")) return "printing";
    if (s.includes("PAUSE")) return "paused";
    if (s === "READY" || s === "IDLE") return "idle";
    if (s === "BUSY") return "busy";
    return "unknown";
  };

  const readJson = async (res) => {
    const text = await res.text();
    try {
      return JSON.parse(text);
    } catch (_) {
      throw new Error(`Expected JSON from ${res.url}, got HTTP ${res.status}`);
    }
  };

  const setButtonBusy = (btn, busy) => {
    if (!btn) return;
    btn.classList.toggle("busy", busy);
    btn.disabled = busy || btn.dataset.forceDisabled === "1";
    if (!btn.querySelector(".btn-label") && btn.childNodes.length) {
      const label = document.createElement("span");
      label.className = "btn-label";
      while (btn.firstChild) label.appendChild(btn.firstChild);
      btn.appendChild(label);
    }
  };

  const setLightActionsUi = () => {
    const can = printerOnline && !commandBusy && !hostBusy;
    el("btn-light-on").disabled = !can;
    el("btn-light-off").disabled = !can;
  };

  const setOffline = (offline) => {
    document.body.classList.toggle("offline", offline);
    printerOnline = !offline;
    setLightActionsUi();
  };

  const clamp = (id, n) => {
    const spec = specs[id];
    return Math.min(spec.max, Math.max(spec.min, n));
  };

  const parseDraft = (id) => {
    const raw = String(el(`${id}-input`).value || "").trim();
    if (raw === "" || /^off$/i.test(raw)) return id === "speed" ? null : 0;
    const n = Number(raw);
    return Number.isFinite(n) ? n : NaN;
  };

  const isValidDraft = (id, n) => Number.isFinite(n) && n >= specs[id].min && n <= specs[id].max;

  const pctOnScale = (id, value) => {
    const { min, max } = specs[id];
    const v = Number(value);
    if (!Number.isFinite(v)) return 0;
    return Math.max(0, Math.min(100, ((v - min) / (max - min)) * 100));
  };

  const stateText = (id) => {
    const actual = specs[id].actual;
    const active = specs[id].active;
    if (ui[id].staged && isValidDraft(id, ui[id].draft)) {
      const unit = specs[id].unit === "%" ? `${nbsp}%` : `${nbsp}°C`;
      return { text: `Unsaved: ${Math.round(ui[id].draft)}${unit}`, staged: true };
    }
    if (id === "speed") {
      return { text: Number(active) === 100 ? "Default" : "Modified", staged: false };
    }
    if (!Number.isFinite(active) || Number(active) === 0) return { text: "Off", staged: false };
    if (!Number.isFinite(actual)) return { text: "At target", staged: false };
    const delta = actual - active;
    if (delta < -3) return { text: "Heating", staged: false };
    if (delta > 3) return { text: "Cooling", staged: false };
    return { text: "At target", staged: false };
  };

  const updateGauge = (id) => {
    const fill = el(`gauge-${id}-fill`);
    const marker = el(`gauge-${id}-marker`);
    const preview = el(`gauge-${id}-preview`);
    const actual = specs[id].actual;
    const active = specs[id].active;
    const draft = ui[id].staged ? ui[id].draft : null;

    const fillPct = id === "speed"
      ? pctOnScale(id, Number.isFinite(actual) ? actual : active)
      : pctOnScale(id, actual);
    fill.style.width = `${fillPct}%`;
    marker.style.left = `${pctOnScale(id, active)}%`;

    if (draft != null && isValidDraft(id, draft) && draft !== Number(active)) {
      preview.classList.add("is-on");
      preview.style.left = `${pctOnScale(id, draft)}%`;
    } else {
      preview.classList.remove("is-on");
    }

    if (id !== "speed" && Number.isFinite(actual) && Number.isFinite(active) && actual < active - 3) {
      fill.classList.add("heating");
    } else {
      fill.classList.remove("heating");
    }
  };

  const syncSetpointUi = (id) => {
    const input = el(`${id}-input`);
    const field = el(`${id}-field`);
    const suffix = el(`${id}-suffix`);
    const applyBtn = el(`btn-${id}-apply`);
    const discardBtn = el(`btn-${id}-discard`);
    const secondaryBtn = id === "speed" ? el("btn-speed-reset") : el(`btn-${id}-off`);
    const active = specs[id].active;
    const locked = !printerOnline || commandBusy || hostBusy;
    const committing = !!ui[id].committing;

    if (ui[id].focused) {
      const draft = parseDraft(id);
      ui[id].draft = Number.isFinite(draft) ? draft : ui[id].draft;
      ui[id].staged = Number.isFinite(draft) && draft !== Number(active);
    } else if (!ui[id].staged) {
      if (id !== "speed" && Number(active) === 0) {
        input.value = "Off";
      } else {
        input.value = Number.isFinite(active) ? String(Math.round(active)) : "";
      }
    } else if (ui[id].draft != null && !ui[id].focused) {
      input.value = String(Math.round(ui[id].draft));
    }

    if (suffix) {
      suffix.textContent = specs[id].unit;
      suffix.style.visibility = (!ui[id].focused && !ui[id].staged && id !== "speed" && Number(active) === 0)
        ? "hidden"
        : "visible";
    }

    const draftVal = ui[id].staged ? ui[id].draft : parseDraft(id);
    const valid = !ui[id].staged || isValidDraft(id, draftVal);
    field.classList.toggle("staged", !!ui[id].staged && valid);
    field.classList.toggle("invalid", !!ui[id].staged && !valid);
    input.readOnly = committing;

    const st = stateText(id);
    const stateEl = el(`${id}-state`);
    stateEl.textContent = st.text;
    stateEl.classList.toggle("is-staged", !!st.staged);

    if (id === "speed") el("speed-actual").textContent = fmtPct(specs.speed.actual ?? specs.speed.active);
    else el(`${id}-temp`).textContent = fmtTemp(specs[id].actual);

    applyBtn.disabled = locked || committing || !ui[id].staged || !valid;
    discardBtn.disabled = locked || committing || !ui[id].staged;
    applyBtn.classList.toggle("is-primary", !!ui[id].staged && valid && !committing);
    setButtonBusy(applyBtn, committing);

    if (id === "speed") {
      secondaryBtn.disabled = locked || committing || Number(active) === 100;
    } else {
      secondaryBtn.disabled = locked || committing || Number(active) === 0;
    }

    updateGauge(id);
  };

  const discardSetpoint = (id) => {
    ui[id].focused = false;
    ui[id].staged = false;
    ui[id].draft = null;
    el(`${id}-input`).blur();
    syncSetpointUi(id);
  };

  const commitSetpoint = async (id) => {
    let value = ui[id].staged ? ui[id].draft : parseDraft(id);
    if (!isValidDraft(id, value)) {
      syncSetpointUi(id);
      return;
    }
    value = clamp(id, Math.round(value));
    const spec = specs[id];
    const extra = { [spec.key]: value };
    const okMsg = id === "speed"
      ? "Print speed applied"
      : id === "nozzle"
        ? (value === 0 ? "Nozzle turned off" : "Nozzle temperature set")
        : (value === 0 ? "Bed turned off" : "Bed temperature set");
    const errMsg = id === "speed"
      ? "Failed to set print speed"
      : id === "nozzle"
        ? "Failed to set nozzle temperature"
        : "Failed to set bed temperature";

    ui[id].committing = true;
    syncSetpointUi(id);
    const ok = await sendCommand(spec.cmd, extra, okMsg, errMsg, el(`btn-${id}-apply`));
    ui[id].committing = false;
    if (ok) {
      specs[id].active = value;
      if (id === "speed") specs[id].actual = value;
      ui[id].focused = false;
      ui[id].staged = false;
      ui[id].draft = null;
    }
    syncSetpointUi(id);
  };

  const nudge = (id, dir, fine) => {
    const step = fine ? 1 : specs[id].step;
    let cur = parseDraft(id);
    if (!Number.isFinite(cur)) cur = Number(specs[id].active) || 0;
    if (/^off$/i.test(String(el(`${id}-input`).value).trim())) cur = 0;
    cur = clamp(id, cur + dir * step);
    el(`${id}-input`).value = String(cur);
    ui[id].staged = cur !== Number(specs[id].active);
    ui[id].draft = cur;
    syncSetpointUi(id);
  };

  const setCameraUi = () => {
    const img = el("camera");
    const wrap = el("camera-wrap");
    const label = el("camera-placeholder-text");
    el("toggle-camera").checked = cameraOn;
    wrap.title = cameraOn && cameraUrl ? cameraUrl : "";

    if (!cameraOn) {
      wrap.classList.remove("is-live");
      img.classList.remove("is-on");
      img.removeAttribute("src");
      delete img.dataset.src;
      label.textContent = "Camera off";
      return;
    }

    if (!cameraUrl) {
      wrap.classList.remove("is-live");
      img.classList.remove("is-on");
      label.textContent = "Camera unavailable";
      return;
    }

    if (img.dataset.src !== cameraUrl) {
      img.dataset.src = cameraUrl;
      img.onload = () => {
        wrap.classList.add("is-live");
        img.classList.add("is-on");
        label.textContent = "Camera off";
      };
      img.onerror = () => {
        wrap.classList.remove("is-live");
        img.classList.remove("is-on");
        label.textContent = "Camera unavailable";
      };
      img.src = cameraUrl;
    } else if (img.complete && img.naturalWidth > 0) {
      wrap.classList.add("is-live");
      img.classList.add("is-on");
    }
  };

  const loadThumb = async (fileName, img) => {
    if (!fileName) {
      img.classList.add("hidden");
      img.removeAttribute("src");
      if (img.dataset.objectUrl) {
        URL.revokeObjectURL(img.dataset.objectUrl);
        delete img.dataset.objectUrl;
      }
      return false;
    }
    try {
      const res = await fetch(`/api/thumbnail?file=${encodeURIComponent(fileName)}`, { cache: "no-store" });
      if (!res.ok) {
        img.classList.add("hidden");
        img.removeAttribute("src");
        return false;
      }
      const blob = await res.blob();
      const url = URL.createObjectURL(blob);
      if (img.dataset.objectUrl) URL.revokeObjectURL(img.dataset.objectUrl);
      img.dataset.objectUrl = url;
      img.src = url;
      img.classList.remove("hidden");
      return true;
    } catch (_) {
      return false;
    }
  };

  const renderJobActions = () => {
    const host = el("job-actions");
    host.innerHTML = "";
    if (!printerOnline || hostBusy) return;
    if (machineKind === "printing") {
      const pause = document.createElement("button");
      pause.type = "button";
      pause.className = "btn btn-secondary";
      pause.innerHTML = '<span class="btn-label">Pause</span>';
      pause.addEventListener("click", () => sendCommand("pause", {}, "Print paused", "Failed to pause print", pause));
      const stop = document.createElement("button");
      stop.type = "button";
      stop.className = "btn btn-danger";
      stop.innerHTML = '<span class="btn-label">Stop</span>';
      stop.addEventListener("click", () => confirmStop(stop));
      host.append(pause, stop);
    } else if (machineKind === "paused") {
      const resume = document.createElement("button");
      resume.type = "button";
      resume.className = "btn btn-primary";
      resume.innerHTML = '<span class="btn-label">Resume</span>';
      resume.addEventListener("click", () => sendCommand("resume", {}, "Print resumed", "Failed to resume print", resume));
      const stop = document.createElement("button");
      stop.type = "button";
      stop.className = "btn btn-danger";
      stop.innerHTML = '<span class="btn-label">Stop</span>';
      stop.addEventListener("click", () => confirmStop(stop));
      host.append(resume, stop);
    }
  };

  const updatePrintButton = () => {
    const btn = el("btn-file-start");
    const note = el("file-busy-note");
    const printing = machineKind === "printing" || machineKind === "paused" || machineKind === "busy" || hostBusy;
    const can = printerOnline && selectedFile && !commandBusy && !printing;
    btn.disabled = !can;
    btn.dataset.forceDisabled = can ? "0" : "1";
    note.classList.toggle("hidden", !(selectedFile && printing));
  };

  const renderFilesList = () => {
    const q = (el("file-search").value || "").trim().toLowerCase();
    const filtered = !q
      ? allFiles
      : allFiles.filter((f) => f.name.toLowerCase().includes(q) || (f.path || "").toLowerCase().includes(q));
    el("files-count").textContent = q
      ? `${filtered.length} of ${allFiles.length}`
      : `${allFiles.length} file${allFiles.length === 1 ? "" : "s"}`;

    const list = el("file-list");
    list.innerHTML = "";
    for (const file of filtered) {
      const { stem, ext } = stemExt(file.name);
      const li = document.createElement("li");
      li.role = "option";
      li.tabIndex = 0;
      li.dataset.path = file.path;
      li.classList.toggle("selected", selectedFile && selectedFile.path === file.path);
      li.innerHTML = '<span class="file-stem t2"></span><span class="file-ext"></span>';
      li.querySelector(".file-stem").textContent = stem || file.name;
      li.querySelector(".file-ext").textContent = ext || "file";
      li.title = file.name;
      const pick = () => selectFile(file);
      li.addEventListener("click", pick);
      li.addEventListener("keydown", (ev) => {
        if (ev.key === "Enter" || ev.key === " ") {
          ev.preventDefault();
          pick();
        }
      });
      list.appendChild(li);
    }
  };

  const selectFile = async (file) => {
    selectedFile = file;
    renderFilesList();
    if (!file) {
      el("file-name").textContent = "Select a file to preview";
      el("file-name").title = "";
      el("file-path").textContent = "";
      el("file-path").title = "";
      el("file-preview").classList.add("hidden");
      el("file-preview").removeAttribute("src");
      updatePrintButton();
      return;
    }
    const { stem, ext } = stemExt(file.name);
    el("file-name").textContent = ext ? `${stem}.${ext}` : stem;
    el("file-name").title = file.name;
    el("file-path").textContent = file.path || file.name;
    el("file-path").title = file.path || file.name;
    await loadThumb(file.path || file.name, el("file-preview"));
    updatePrintButton();
  };

  const applyInfo = (info, snap) => {
    if (info) cachedInfo = info;
    if (snap && snap.host) cachedHost = snap.host;
    const name = (cachedInfo && (cachedInfo.Name || cachedInfo.Type)) || "Flashforge";
    el("printer-name").textContent = name;
    el("printer-meta").textContent = [
      cachedInfo && cachedInfo.Type ? cachedInfo.Type : null,
      cachedInfo && cachedInfo.Firmware ? `FW ${cachedInfo.Firmware}` : null,
      cachedInfo && cachedInfo.SN ? `SN ${cachedInfo.SN}` : null,
      cachedHost || null,
    ].filter(Boolean).join(" · ");
  };

  const render = async (snap) => {
    const status = snap.status || {};
    const temp = snap.temp || {};
    const progress = snap.progress || {};
    applyInfo(snap.info || null, snap);

    const rawStatus = status.MachineStatus || status.Status || "";
    machineKind = snap.ok ? classifyMachine(rawStatus) : "offline";
    const label = snap.ok ? titleCaseStatus(rawStatus || "Unknown") : "Offline";
    setBadge(
      snap.ok
        ? machineKind === "busy"
          ? "warn"
          : "ok"
        : "bad",
      label
    );
    setOffline(!snap.ok);

    setLightActionsUi();

    const active = machineKind === "printing" || machineKind === "paused";
    el("job-active").classList.toggle("hidden", !active);
    el("job-idle").classList.toggle("hidden", active);
    if (active) {
      const layer = Number(progress.Layer || 0);
      const layerTotal = Number(progress.LayerTotal || 0);
      el("job-status").textContent = layerTotal > 0 ? `${label} · Layer ${layer}/${layerTotal}` : label;
      const pct =Math.max(0, Math.min(100, Number(progress.PercentageCompleted || 0)));
      el("progress-value").textContent = fmtPct(pct);
      const fill = el("progress-bar");
      // Keep a visible stub at 0–2 % so the bar never looks empty mid-job.
      fill.style.width = pct < 2 ? "4px" : `${pct}%`;

      const fileRaw = (status.CurrentFile || "").trim();
      const fileName = basename(fileRaw) || fileRaw || "Print job";
      el("job-filename").textContent = fileName;
      el("job-filename").title = fileName;
      if (fileRaw && fileRaw !== lastJobFile) {
        lastJobFile = fileRaw;
        await loadThumb(fileRaw, el("job-thumb"));
      } else if (!fileRaw) {
        lastJobFile = "";
        el("job-thumb").removeAttribute("src");
      }
    } else {
      lastJobFile = "";
    }

    renderJobActions();

    specs.nozzle.actual = temp.Temperature == null ? null : Number(temp.Temperature);
    specs.bed.actual = temp.BedTemperature == null ? null : Number(temp.BedTemperature);
    if (!ui.nozzle.focused && !ui.nozzle.staged && temp.TargetTemperature != null)
      specs.nozzle.active = Number(temp.TargetTemperature);
    if (!ui.bed.focused && !ui.bed.staged && temp.BedTargetTemperature != null)
      specs.bed.active = Number(temp.BedTargetTemperature);

    // Speed has no feedback from firmware — keep applied value as actual.
    specs.speed.actual = specs.speed.active;

    syncSetpointUi("nozzle");
    syncSetpointUi("bed");
    syncSetpointUi("speed");

    const now = new Date();
    el("updated").textContent = `Updated ${now.toLocaleTimeString([], { hour: "2-digit", minute: "2-digit", second: "2-digit" })}`;

    if (snap.camera && snap.camera.url) cameraUrl = snap.camera.url;
    else if (snap.host) cameraUrl = `http://${snap.host}:8080/?action=stream`;
    setCameraUi();
    updatePrintButton();
  };

  const showBusy = () => {
    hostBusy = true;
    setBadge("warn", "Busy");
    machineKind = "busy";
    renderJobActions();
    updatePrintButton();
    ["nozzle", "bed", "speed"].forEach(syncSetpointUi);
    setLightActionsUi();
  };

  const clearBusy = () => {
    if (!hostBusy) return;
    hostBusy = false;
  };

  const sendCommand = async (cmd, extra = {}, okMsg = "", errMsg = "", btn = null) => {
    if (commandBusy) return false;
    commandBusy = true;
    if (btn) setButtonBusy(btn, true);
    ["nozzle", "bed", "speed"].forEach(syncSetpointUi);
    updatePrintButton();
    setLightActionsUi();
    try {
      const res = await fetch("/api/command", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ cmd, ...extra }),
      });
      const data = await readJson(res);
      if (data.busy || res.status === 503) {
        showBusy();
        toast("Printer is busy", true);
        return false;
      }
      clearBusy();
      if (data.ok) {
        if (okMsg) toast(okMsg);
        return true;
      }
      toast(errMsg || data.error || "Command failed", true);
      return false;
    } catch (err) {
      toast(errMsg || String(err), true);
      return false;
    } finally {
      pausePollUntil = Date.now() + 2000;
      commandBusy = false;
      if (btn) setButtonBusy(btn, false);
      ["nozzle", "bed", "speed"].forEach(syncSetpointUi);
      updatePrintButton();
      setLightActionsUi();
    }
  };

  const confirmStop = (btn) => {
    const dlg = el("dlg-stop");
    dlg.showModal();
    dlg.addEventListener(
      "close",
      () => {
        if (dlg.returnValue === "stop")
          sendCommand("stop", {}, "Print stopped", "Failed to stop print", btn);
      },
      { once: true }
    );
  };

  const confirmStart = () => {
    if (!selectedFile) return;
    const dlg = el("dlg-start");
    el("dlg-start-title").textContent = `Start printing ‘${selectedFile.name}’?`;
    dlg.showModal();
    dlg.addEventListener(
      "close",
      () => {
        if (dlg.returnValue === "start") {
          sendCommand(
            "start",
            { file: selectedFile.path },
            "Print started",
            "Failed to start print",
            el("btn-file-start")
          );
        }
      },
      { once: true }
    );
  };

  const loadFiles = async () => {
    const btn = el("btn-files");
    setButtonBusy(btn, true);
    el("files-count").textContent = "Loading…";
    try {
      const res = await fetch("/api/files", { cache: "no-store" });
      const data = await readJson(res);
      if (data.busy || res.status === 503) {
        showBusy();
        el("files-count").textContent = "Busy";
        toast("Printer is busy", true);
        return;
      }
      clearBusy();
      allFiles = (data.files || []).slice().sort((a, b) => a.name.localeCompare(b.name));
      selectedFile = null;
      renderFilesList();
      await selectFile(null);
    } catch (_) {
      el("files-count").textContent = "Error";
      toast("Failed to load files", true);
    } finally {
      pausePollUntil = Date.now() + 2000;
      setButtonBusy(btn, false);
    }
  };

  const fullRefresh = async () => {
    if (commandBusy || tickInFlight) return;
    tickInFlight = true;
    const btn = el("btn-refresh");
    setButtonBusy(btn, true);
    try {
      const res = await fetch("/api/refresh", { cache: "no-store" });
      const snap = await readJson(res);
      if (snap.busy || res.status === 503) {
        showBusy();
        return;
      }
      if (!res.ok && snap.error) {
        setOffline(true);
        setBadge("bad", "Offline");
        return;
      }
      clearBusy();
      await render(snap);
    } catch (_) {
      setOffline(true);
      setBadge("bad", "Offline");
    } finally {
      pausePollUntil = Date.now() + 1500;
      tickInFlight = false;
      setButtonBusy(btn, false);
    }
  };

  const tick = async () => {
    if (commandBusy || tickInFlight || Date.now() < pausePollUntil) return;
    tickInFlight = true;
    try {
      const res = await fetch("/api/snapshot", { cache: "no-store" });
      const snap = await res.json();
      if (snap.busy || res.status === 503) {
        showBusy();
        return;
      }
      if (!res.ok && snap.error) {
        setOffline(true);
        setBadge("bad", "Offline");
        return;
      }
      clearBusy();
      await render(snap);
    } catch (_) {
      setOffline(true);
      setBadge("bad", "Offline");
    } finally {
      tickInFlight = false;
    }
  };

  const bindSetpoint = (id) => {
    const input = el(`${id}-input`);
    input.addEventListener("focus", () => {
      ui[id].focused = true;
      if (/^off$/i.test(input.value.trim())) input.value = "0";
      syncSetpointUi(id);
      input.select();
    });
    input.addEventListener("blur", () => {
      // Keep staged after blur so ✓ / ✕ remain available.
      ui[id].focused = false;
      const draft = parseDraft(id);
      if (Number.isFinite(draft) && draft !== Number(specs[id].active)) {
        ui[id].staged = true;
        ui[id].draft = draft;
      } else {
        ui[id].staged = false;
        ui[id].draft = null;
      }
      syncSetpointUi(id);
    });
    input.addEventListener("input", () => {
      const draft = parseDraft(id);
      ui[id].draft = Number.isFinite(draft) ? draft : ui[id].draft;
      ui[id].staged = Number.isFinite(draft) && draft !== Number(specs[id].active);
      syncSetpointUi(id);
    });
    input.addEventListener("keydown", (ev) => {
      if (ev.key === "Enter") {
        ev.preventDefault();
        commitSetpoint(id);
      } else if (ev.key === "Escape") {
        ev.preventDefault();
        discardSetpoint(id);
      }
    });
  };

  ["nozzle", "bed", "speed"].forEach(bindSetpoint);

  document.querySelectorAll("[data-sp-dec]").forEach((btn) => {
    btn.addEventListener("click", (ev) => nudge(btn.getAttribute("data-sp-dec"), -1, ev.shiftKey));
  });
  document.querySelectorAll("[data-sp-inc]").forEach((btn) => {
    btn.addEventListener("click", (ev) => nudge(btn.getAttribute("data-sp-inc"), 1, ev.shiftKey));
  });

  ["nozzle", "bed", "speed"].forEach((id) => {
    el(`btn-${id}-apply`).addEventListener("click", () => commitSetpoint(id));
    el(`btn-${id}-discard`).addEventListener("click", () => discardSetpoint(id));
  });
  el("btn-nozzle-off").addEventListener("click", () => {
    el("nozzle-input").value = "0";
    ui.nozzle.staged = true;
    ui.nozzle.draft = 0;
    syncSetpointUi("nozzle");
    commitSetpoint("nozzle");
  });
  el("btn-bed-off").addEventListener("click", () => {
    el("bed-input").value = "0";
    ui.bed.staged = true;
    ui.bed.draft = 0;
    syncSetpointUi("bed");
    commitSetpoint("bed");
  });
  el("btn-speed-reset").addEventListener("click", () => {
    el("speed-input").value = "100";
    ui.speed.staged = true;
    ui.speed.draft = 100;
    syncSetpointUi("speed");
    commitSetpoint("speed");
  });

  el("toggle-camera").addEventListener("change", (ev) => {
    cameraOn = !!ev.target.checked;
    setCameraUi();
  });

  el("btn-light-on").addEventListener("click", () => {
    sendCommand("led_on", {}, "Light turned on", "Failed to turn light on", el("btn-light-on"));
  });
  el("btn-light-off").addEventListener("click", () => {
    sendCommand("led_off", {}, "Light turned off", "Failed to turn light off", el("btn-light-off"));
  });

  el("btn-refresh").addEventListener("click", () => fullRefresh());
  el("btn-files").addEventListener("click", () => loadFiles());
  el("file-search").addEventListener("input", renderFilesList);
  el("btn-file-start").addEventListener("click", confirmStart);

  // Defaults before first poll
  el("nozzle-input").value = "0";
  el("bed-input").value = "0";
  el("speed-input").value = "100";
  syncSetpointUi("nozzle");
  syncSetpointUi("bed");
  syncSetpointUi("speed");
  setCameraUi();

  setLightActionsUi();
  fullRefresh().then(() => loadFiles());

  const pollMs = 4000;
  setInterval(() => {
    if (document.hidden) return;
    tick();
  }, pollMs);
  document.addEventListener("visibilitychange", () => {
    if (!document.hidden) tick();
  });
})();
