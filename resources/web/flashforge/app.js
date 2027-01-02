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
  let deleteSupported = false;
  let knownTimes = {}; // file name -> {seconds, average_s, count, last_end} from completed, fully-seen prints
  let printLog = [];
  let lastMachineKind = "";
  let localApi = false;  // serial + check code set: /printGcode with bed levelling, documented job control
  let reprintFile = "";
  let mediaState = null;
  let uploadPolling = false;
  let cameraRetryTimer = 0;

  // Every request carries the dashboard header; the server refuses commands without it.
  const api = (url, opts = {}) =>
    fetch(url, { ...opts, headers: { ...(opts.headers || {}), "X-FF-Dashboard": "1" } });
  const postJson = (url, body = {}) =>
    api(url, { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) });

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
  const fmtDur = (secs) => {
    if (secs == null || !Number.isFinite(Number(secs))) return "—";
    let s2 = Math.max(0, Math.round(Number(secs)));
    const h = Math.floor(s2 / 3600);
    const m = Math.floor((s2 % 3600) / 60);
    const sec = s2 % 60;
    if (h) return `${h}h${nbsp}${String(m).padStart(2, "0")}m`;
    if (m) return `${m}m${nbsp}${String(sec).padStart(2, "0")}s`;
    return `${sec}s`;
  };
  const fmtClockTime = (epochSecs) =>
    new Date(epochSecs * 1000).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" });
  const fmtDateTime = (epochSecs) => {
    const d = new Date(epochSecs * 1000);
    return `${d.toLocaleDateString([], { day: "2-digit", month: "short" })} ${d.toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" })}`;
  };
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
      BUILDING_COMPLETED: "Completed",
      PAUSED: "Paused",
      BUSY: "Busy",
    };
    if (mapped[s]) return mapped[s];
    return s.replace(/_/g, " ").toLowerCase().replace(/\b\w/g, (c) => c.toUpperCase());
  };

  const classifyMachine = (raw) => {
    const s = String(raw || "").trim().toUpperCase();
    // BUILDING_COMPLETED contains "BUILDING" — test it first so a finished
    // job does not get Pause/Stop actions.
    if (s.includes("COMPLETE")) return "completed";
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

  let lightOn = null; // from M119 "LED: 1|0"
  let lightPending = false;
  const setLightActionsUi = () => {
    const can = printerOnline && !commandBusy && !hostBusy;
    const box = el("toggle-light");
    box.disabled = !can;
    if (!lightPending && lightOn !== null) box.checked = lightOn;
    el("light-state").textContent = lightOn === null ? "—" : lightOn ? "On" : "Off";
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

    // setButtonBusy sets .disabled itself, so it must run before the real enable rule (it used to
    // re-enable ✓ with nothing staged, which re-sent the current value).
    setButtonBusy(applyBtn, committing);
    applyBtn.disabled = locked || committing || !ui[id].staged || !valid;
    discardBtn.disabled = locked || committing || !ui[id].staged;
    applyBtn.classList.toggle("is-primary", !!ui[id].staged && valid && !committing);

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
        label.textContent = "Camera unavailable — retrying";
        delete img.dataset.src;
        clearTimeout(cameraRetryTimer);
        cameraRetryTimer = setTimeout(() => cameraOn && setCameraUi(), 3000);
      };
      img.src = `${cameraUrl}?t=${Date.now()}`;
    } else if (img.complete && img.naturalWidth > 0) {
      wrap.classList.add("is-live");
      img.classList.add("is-on");
    }
  };

  // path -> object URL, or "" when the printer has no preview for it. Shared by the list,
  // the detail pane and the current-job card so each preview is fetched once.
  const thumbCache = new Map();
  const thumbUrl = async (path) => {
    if (thumbCache.has(path)) return thumbCache.get(path);
    let url = "";
    try {
      const res = await api(`/api/thumbnail?file=${encodeURIComponent(path)}`, { cache: "no-store" });
      if (res.ok) url = URL.createObjectURL(await res.blob());
      else if (res.status === 503) return null; // busy: try again later, do not cache
    } catch (_) {
      return null;
    }
    thumbCache.set(path, url);
    return url;
  };

  const loadThumb = async (fileName, img) => {
    if (!fileName) {
      img.classList.add("hidden");
      img.removeAttribute("src");
      return false;
    }
    const url = await thumbUrl(fileName);
    if (!url) {
      img.classList.add("hidden");
      img.removeAttribute("src");
      return false;
    }
    img.src = url;
    img.classList.remove("hidden");
    return true;
  };

  // List thumbnails load one at a time, only for rows scrolled into view.
  const thumbQueue = [];
  let thumbPumping = false;
  const pumpThumbs = async () => {
    if (thumbPumping) return;
    thumbPumping = true;
    try {
      while (thumbQueue.length) {
        if (commandBusy || hostBusy) {
          await new Promise((r) => setTimeout(r, 1000));
          continue;
        }
        const { path, img } = thumbQueue.shift();
        if (!img.isConnected) continue;
        const url = await thumbUrl(path);
        if (url === null) {
          thumbQueue.push({ path, img });
          await new Promise((r) => setTimeout(r, 1500));
          continue;
        }
        if (url) {
          img.src = url;
          img.classList.add("loaded");
        }
      }
    } finally {
      thumbPumping = false;
    }
  };
  const thumbObserver = new IntersectionObserver(
    (entries) => {
      for (const entry of entries) {
        if (!entry.isIntersecting) continue;
        thumbObserver.unobserve(entry.target);
        const img = entry.target.querySelector(".file-thumb");
        const path = entry.target.dataset.path;
        if (thumbCache.has(path)) {
          const url = thumbCache.get(path);
          if (url) {
            img.src = url;
            img.classList.add("loaded");
          }
        } else {
          thumbQueue.push({ path, img });
        }
      }
      pumpThumbs();
    },
    { root: null, rootMargin: "120px" }
  );

  // Orca names sliced files "<name>_<filament>_<time>", e.g. Part_PETG_1h2m7s.gcode.3mf.
  const KNOWN_EXT = [".gcode.3mf", ".3mf", ".gcode", ".gx", ".g"];
  const fileMeta = (name) => {
    const base = basename(name);
    let ext = "";
    let stem = base;
    for (const e of KNOWN_EXT) {
      if (base.toLowerCase().endsWith(e)) {
        ext = e.slice(1);
        stem = base.slice(0, base.length - e.length);
        break;
      }
    }
    if (!ext) ({ stem, ext } = stemExt(base));
    let time = "";
    let seconds = 0;
    const tm = stem.match(/_(?:(\d+)d)?(?:(\d+)h)?(?:(\d+)m)?(?:(\d+)s)?$/);
    if (tm && tm[0].length > 1) {
      const [d, h, m, sec] = tm.slice(1).map((v) => Number(v || 0));
      seconds = ((d * 24 + h) * 60 + m) * 60 + sec;
      time = [d && `${d}d`, h && `${h}h`, m && `${m}m`, !d && !h && sec && `${sec}s`].filter(Boolean).join(" ");
      stem = stem.slice(0, stem.length - tm[0].length);
    }
    let material = "";
    const mm = stem.match(/_((?:PLA|PETG|PET|ABS|ASA|TPU|TPE|PA\d*|PC|PVA|HIPS|PP|PEI|PPS)(?:[-+ ](?:CF|GF|HS|HF|Silk|Matte|Basic|Plus|\+))*)$/i);
    if (mm) {
      material = mm[1].toUpperCase();
      stem = stem.slice(0, stem.length - mm[0].length);
    }
    const kind = ext === "gcode.3mf" ? "Sliced 3MF" : ext === "3mf" ? "3MF" : ext === "gx" ? "GX (FlashPrint)" : ext ? ext.toUpperCase() : "File";
    return { title: stem || base, ext: ext || "file", material, time, seconds, kind };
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
      host.append(pause);
    } else if (machineKind === "paused") {
      const resume = document.createElement("button");
      resume.type = "button";
      resume.className = "btn btn-primary";
      resume.innerHTML = '<span class="btn-label">Resume</span>';
      resume.addEventListener("click", () => sendCommand("resume", {}, "Print resumed", "Failed to resume print", resume));
      host.append(resume);
    }
    renderHeaderActions();
  };

  // Cancel while a job runs; Reprint once it has ended (or the printer is idle and we know the last file).
  const renderHeaderActions = () => {
    const cancel = el("btn-cancel");
    const reprint = el("btn-reprint");
    const running = machineKind === "printing" || machineKind === "paused";
    const can = printerOnline && !hostBusy && !commandBusy;
    cancel.classList.toggle("hidden", !(printerOnline && running));
    cancel.disabled = !can;
    if (!reprintFile && printLog.length) reprintFile = printLog[0].file || "";
    const idleLike = machineKind === "completed" || machineKind === "idle" || machineKind === "unknown";
    reprint.classList.toggle("hidden", !(printerOnline && idleLike && reprintFile));
    reprint.disabled = !can;
    reprint.title = reprintFile ? `Print ${reprintFile} again` : "Print the last file again";
  };

  const syncLevelUi = () => {
    const def = el("level-default");
    def.disabled = !localApi;
    if (!localApi) def.checked = false;
    else if (mediaState && mediaState.settings) def.checked = !!mediaState.settings.level_before_print;
    el("level-note").classList.toggle("hidden", localApi);
    el("level-check-wrap").title = localApi ? "The printer levels the bed before the print starts" : el("level-note").textContent;
  };

  const updatePrintButton = () => {
    const btn = el("btn-file-start");
    const note = el("file-busy-note");
    const printing = machineKind === "printing" || machineKind === "paused" || machineKind === "busy" || hostBusy;
    const can = printerOnline && selectedFile && !commandBusy && !printing;
    btn.disabled = !can;
    btn.dataset.forceDisabled = can ? "0" : "1";
    note.classList.toggle("hidden", !(selectedFile && printing));

    renderHeaderActions();
    const del = el("btn-file-delete");
    del.classList.toggle("hidden", !deleteSupported);
    // Never delete the file that is printing.
    const isCurrent = selectedFile && lastJobFile && basename(lastJobFile) === selectedFile.name && printing;
    const canDelete = printerOnline && selectedFile && !commandBusy && !hostBusy && !isCurrent;
    del.disabled = !canDelete;
    del.dataset.forceDisabled = canDelete ? "0" : "1";
  };

  const sortedFiles = (files) => {
    const mode = el("file-sort").value;
    const byName = (a, b) => a.name.localeCompare(b.name, undefined, { sensitivity: "base", numeric: true });
    const list = files.slice();
    if (mode === "name") list.sort(byName);
    else if (mode === "name-desc") list.sort((a, b) => byName(b, a));
    else if (mode === "type") list.sort((a, b) => fileMeta(a.name).ext.localeCompare(fileMeta(b.name).ext) || byName(a, b));
    else if (mode === "material")
      list.sort((a, b) => (fileMeta(a.name).material || "~").localeCompare(fileMeta(b.name).material || "~") || byName(a, b));
    else list.sort((a, b) => a.order - b.order); // recent: the printer lists newest first
    return list;
  };

  const renderFilesList = () => {
    const q = (el("file-search").value || "").trim().toLowerCase();
    const filtered = sortedFiles(!q
      ? allFiles
      : allFiles.filter((f) => f.name.toLowerCase().includes(q) || (f.path || "").toLowerCase().includes(q)));
    el("files-count").textContent = q
      ? `${filtered.length} of ${allFiles.length}`
      : `${allFiles.length} file${allFiles.length === 1 ? "" : "s"}`;

    const list = el("file-list");
    list.innerHTML = "";
    for (const file of filtered) {
      const meta = fileMeta(file.name);
      const li = document.createElement("li");
      li.role = "option";
      li.tabIndex = 0;
      li.dataset.path = file.path;
      li.classList.toggle("selected", selectedFile && selectedFile.path === file.path);
      li.innerHTML = '<img class="file-thumb" alt="" /><span class="file-stem t2"></span>';
      li.querySelector(".file-stem").textContent = meta.title;
      const addChip = (text, cls) => {
        if (!text) return;
        const chip = document.createElement("span");
        chip.className = `file-chip ${cls}`;
        chip.textContent = text;
        li.appendChild(chip);
      };
      addChip(meta.material, "mat");
      const known = knownTimes[file.name];
      if (known) addChip(`real ${fmtDur(known.average_s)}`, "real");
      else addChip(meta.time, "time");
      const ext = document.createElement("span");
      ext.className = "file-ext";
      ext.textContent = meta.ext;
      li.appendChild(ext);
      li.title = file.name;
      thumbObserver.observe(li);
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
    const info = el("file-info");
    info.innerHTML = "";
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
    const meta = fileMeta(file.name);
    el("file-name").textContent = file.name;
    el("file-name").title = file.name;
    el("file-path").textContent = file.path || file.name;
    el("file-path").title = file.path || file.name;
    const addInfo = (label, value) => {
      if (!value) return;
      const dt = document.createElement("dt");
      dt.textContent = label;
      const dd = document.createElement("dd");
      dd.textContent = value;
      info.append(dt, dd);
    };
    addInfo("Type", meta.kind);
    addInfo("Material", meta.material);
    addInfo("Slicer estimate", meta.time);
    const known = knownTimes[file.name];
    if (known) {
      addInfo("Real print time", `${fmtDur(known.average_s)}${known.count > 1 ? ` (avg of ${known.count})` : ""}`);
      addInfo("Last printed", fmtDateTime(known.last_end));
    }
    updatePrintButton();
    await loadThumb(file.path || file.name, el("file-preview"));
  };

  // Setpoint limits per model. The defaults (240 / 100 °C) are the Adventurer 3's. For the 5M series
  // these are the highest values in Flashforge's own AD5M filament profiles (Orca-Flashforge 1.5.1:
  // nozzle range up to 270 °C, bed up to 105 °C).
  const applyModelLimits = (type) => {
    if (!/adventurer\s*5m|ad5m/i.test(type || "")) return;
    specs.nozzle.max = 270;
    specs.bed.max = 105;
    ["nozzle", "bed"].forEach((id) => el(`gauge-${id}`).setAttribute("aria-valuemax", String(specs[id].max)));
  };

  const applyInfo = (info, snap) => {
    if (info) cachedInfo = info;
    if (cachedInfo) applyModelLimits(cachedInfo.Type);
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

    if (status.LED !== undefined && status.LED !== null && String(status.LED).trim() !== "")
      lightOn = String(status.LED).trim() !== "0";
    setLightActionsUi();

    // Completed jobs keep the last-job card (file, layers, 100 %) but get no actions.
    const active = machineKind === "printing" || machineKind === "paused" || machineKind === "completed";
    el("job-active").classList.toggle("hidden", !active);
    el("job-idle").classList.toggle("hidden", active);
    if (active) {
      const layer = Number(progress.Layer || 0);
      const layerTotal = Number(progress.LayerTotal || 0);
      // MoveMode (M119) says what the machine is actually doing: HOMING, MOVING, READY, PAUSED...
      const move = String(status.MoveMode || "").trim();
      const moveText = move && !/^(MOVING|READY)$/i.test(move) && move.toUpperCase() !== String(rawStatus).toUpperCase()
        ? titleCaseStatus(move) : "";
      const parts = [label];
      if (moveText) parts.push(moveText);
      if (layerTotal > 0) parts.push(`Layer ${layer}/${layerTotal}`);
      // A job that has made no progress and is not heating is stuck (e.g. a message waiting on the printer screen).
      const job = snap.job || null;
      const noHeat = !(Number(temp.TargetTemperature) > 0) && !(Number(temp.BedTargetTemperature) > 0);
      const stalled = machineKind === "printing" && Number(progress.PercentageCompleted || 0) === 0 && layer === 0 && noHeat &&
        job && Number(job.elapsed_s || 0) > 300;
      if (stalled) {
        parts.push(`no progress for ${fmtDur(job.elapsed_s)} — check the printer screen`);
        setBadge("warn", moveText ? `Stuck: ${moveText}` : "No progress");
      }
      el("job-status").textContent = parts.join(" · ");
      el("job-status").classList.toggle("is-warn", !!stalled);
      const pct =Math.max(0, Math.min(100, Number(progress.PercentageCompleted || 0)));
      el("progress-value").textContent = fmtPct(pct);
      const fill = el("progress-bar");
      // Keep a visible stub at 0–2 % so the bar never looks empty mid-job.
      fill.style.width = pct < 2 ? "4px" : `${pct}%`;

      const fileRaw = (status.CurrentFile || "").trim();
      const fileName = basename(fileRaw) || fileRaw || "Print job";
      if (fileRaw) reprintFile = basename(fileRaw);
      renderJobTimes(snap.job || null, pct, fileName, machineKind);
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
    if (snap.alerts !== undefined) {
      renderPrinterDetail(snap.alerts);
      const alert = renderAlert(snap.alerts);
      if (alert) {
        setBadge(alert.kind === "error" ? "bad" : "warn", alert.title);
        el("job-status").classList.add("is-warn");
      }
    }
    if (lastMachineKind && lastMachineKind !== machineKind &&
        (lastMachineKind === "printing" || lastMachineKind === "paused" || machineKind === "printing"))
      loadLog();
    lastMachineKind = machineKind;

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

    // One shared camera connection through this server (also used for recording/timelapse).
    if (!cameraUrl) cameraUrl = "/api/camera/stream";
    setCameraUi();
    updatePrintButton();
  };

  // Remaining time, best source first: this file's known real time, then elapsed vs progress,
  // then the slicer estimate in the file name.
  const renderJobTimes = (job, pct, fileName, kind) => {
    const box = el("job-times");
    box.innerHTML = "";
    const add = (label, value, title = "") => {
      const dt = document.createElement("dt");
      dt.textContent = label;
      const dd = document.createElement("dd");
      dd.textContent = value;
      if (title) dd.title = title;
      box.append(dt, dd);
    };
    const known = knownTimes[fileName];
    const meta = fileMeta(fileName);

    if (kind === "completed") {
      const last = printLog.find((j) => j.file === fileName);
      if (last) add("Real print time", fmtDur(last.seconds), last.start_known ? "" : "Start not seen: partial time");
      if (meta.seconds) add("Slicer estimate", fmtDur(meta.seconds));
      if (known) add(`Known real (${known.count}×)`, fmtDur(known.average_s));
      return;
    }
    if (!job) return;
    const elapsed = Number(job.elapsed_s || 0);
    const startPct = job.start_known ? 0 : Number(job.start_pct || 0);
    const done = pct - startPct;
    const frac = Math.max(0, Math.min(1, pct / 100));
    let remaining = null;
    let basis = "";
    const fromProgress = () => (done >= 5 && elapsed > 30 ? (elapsed * (100 - pct)) / done : null);
    if (known && known.average_s > 0) {
      remaining = job.start_known ? known.average_s - elapsed : known.average_s * (1 - frac);
      basis = `known real time (${known.count} print${known.count === 1 ? "" : "s"})`;
    } else if (job.start_known && pct >= 15 && fromProgress() !== null) {
      remaining = fromProgress();
      basis = "progress so far";
    } else if (meta.seconds > 0) {
      remaining = job.start_known ? meta.seconds - elapsed : meta.seconds * (1 - frac);
      basis = "slicer estimate";
    } else if (fromProgress() !== null) {
      remaining = fromProgress();
      basis = "progress so far";
    }
    // Running over the estimate: fall back to the measured rate.
    if (remaining !== null && remaining <= 0 && pct < 100) {
      const p = fromProgress();
      remaining = p !== null ? p : 0;
      basis = "progress so far";
    }
    add(
      job.start_known ? "Print time" : "Seen for",
      fmtDur(elapsed),
      job.start_known ? "Measured by OrcaSlicer, pauses excluded" : `OrcaSlicer first saw this print at ${job.start_pct}%`
    );
    add("Remaining", remaining === null ? "—" : `~${fmtDur(remaining)}`, basis ? `Based on ${basis}` : "");
    // Paused or held by an alert (runout, error, no progress): no finish time until it moves again.
    const held = Number(job.paused_since || 0) > 0;
    add("Finishes", held ? "On hold" : remaining === null ? "—" : fmtClockTime(Date.now() / 1000 + remaining),
      held ? "The print is paused or stopped on the printer" : basis ? `Based on ${basis}` : "");
    if (known) add("Known real", fmtDur(known.average_s), `Average of ${known.count} complete print(s)`);
    else if (meta.seconds) add("Slicer estimate", fmtDur(meta.seconds));
  };

  const RESULT_TEXT = { completed: "Completed", stopped: "Stopped", unobserved: "End not seen", replaced: "Interrupted" };

  // ---- printer alerts (error code from the local API, pause, or no progress) ----
  const HOLD_TEXT = { E0018: "No filament", stall: "No progress", paused: "Paused" };
  const holdReason = (r) => HOLD_TEXT[r] || (/^E\d+$/.test(r || "") ? `Printer error ${r}` : r || "Paused");
  const holdsText = (job) => {
    const holds = job.holds || [];
    if (!holds.length) return "";
    const reasons = [...new Set(holds.map((h) => holdReason(h.reason)))].join(", ");
    return ` · ${reasons}${job.paused_s ? ` ${fmtDur(job.paused_s)}` : ""}`;
  };
  const renderAlert = (alerts) => {
    const a = alerts && alerts.alert;
    const box = el("alert-banner");
    box.classList.toggle("hidden", !a);
    if (!a) return null;
    box.classList.toggle("is-error", a.kind === "error");
    el("alert-title").textContent = a.title || "Printer needs attention";
    el("alert-message").textContent = a.message || "";
    const ctx = [];
    if (a.file) ctx.push(a.file);
    if (a.layer_total > 0) ctx.push(`Layer ${Math.max(0, a.layer)}/${a.layer_total}`);
    if (a.pct >= 0) ctx.push(fmtPct(a.pct));
    if (a.since) ctx.push(`since ${fmtClockTime(a.since)} (${fmtDur(a.duration_s || 0)})`);
    if (a.move_mode && !/^(MOVING|READY)$/i.test(a.move_mode)) ctx.push(`Move mode: ${titleCaseStatus(a.move_mode)}`);
    el("alert-context").textContent = ctx.join(" · ");
    const inJob = machineKind === "printing" || machineKind === "paused";
    // Resume only through the documented local API (jobCtl_cmd continue).
    el("alert-resume").classList.toggle("hidden", !(inJob && alerts.local_api && (a.kind === "error" || a.kind === "paused")));
    el("alert-cancel").classList.toggle("hidden", !inJob);
    return a;
  };

  // ---- printer details, totals and air filtration (local API /detail, 5M Pro) ----
  let filtrationPending = false;
  const STATS_NOTE = el("printer-stats-note").textContent.replace(/\s+/g, " ").trim();
  const FILTRATION_TEXT = { off: "Off", internal: "Internal", external: "External", both: "Internal + external" };
  const filtrationMode = (d) => {
    const internal = String(d.internalFanStatus || "").toLowerCase() === "open";
    const external = String(d.externalFanStatus || "").toLowerCase() === "open";
    return internal && external ? "both" : internal ? "internal" : external ? "external" : "off";
  };
  const renderPrinterDetail = (alerts) => {
    const d = alerts && alerts.local_api && alerts.detail ? alerts.detail : null;
    const have = !!(d && d.seen);

    const sel = el("filtration-mode");
    sel.disabled = !have || !printerOnline || filtrationPending;
    sel.title = have ? "Air filtration fans (5M Pro)" : "Needs the printer's check code: Printer settings > Connection > API Key / Password";
    if (have && d.internalFanStatus !== undefined) {
      const mode = filtrationMode(d);
      if (!filtrationPending && mode !== "both") sel.value = mode;
      el("filtration-state").textContent = FILTRATION_TEXT[mode];
    } else {
      el("filtration-state").textContent = "—";
    }

    const box = el("printer-stats");
    box.innerHTML = "";
    const add = (label, value, title = "") => {
      if (value === undefined || value === null || value === "") return;
      const dt = document.createElement("dt");
      dt.textContent = label;
      const dd = document.createElement("dd");
      dd.textContent = value;
      if (title) dd.title = title;
      box.append(dt, dd);
    };
    add("Model", cachedInfo && cachedInfo.Type);
    add("Firmware", (have && d.firmwareVersion) || (cachedInfo && cachedInfo.Firmware));
    add("Serial number", cachedInfo && cachedInfo.SN);
    if (have) {
      add("Nozzle", d.nozzleModel);
      add("Build volume", d.measure ? `${d.measure} mm` : "");
      // Units are not in the API docs: minutes and metres, matched to Flashforge's own Device page on a
      // 5M Pro (49284 -> 821.40 hours, 8695.915 -> 8695.92 m, 2026-12-16).
      if (typeof d.cumulativePrintTime === "number")
        add("Total print time", `${(d.cumulativePrintTime / 60).toFixed(2)} h`, "Printer lifetime total");
      if (typeof d.cumulativeFilament === "number")
        add("Filament used", `${d.cumulativeFilament.toFixed(2)} m`, "Printer lifetime total");
      if (d.coolingFanSpeed != null) add("Part cooling fan", `${d.coolingFanSpeed}${nbsp}%`);
      if (d.chamberFanSpeed != null) add("Chamber fan", `${d.chamberFanSpeed}${nbsp}%`);
      add("IP address", d.ipAddr);
    } else {
      add("IP address", cachedHost);
    }
    const note = el("printer-stats-note");
    const failed = d && !have && d.error;
    note.classList.toggle("hidden", have);
    note.textContent = failed ? `Could not read the printer's details: ${d.error}` : STATS_NOTE;
    el("printer-stats-when").textContent = have
      ? d.error ? `Last read failed: ${d.error}` : `Read ${fmtClockTime(d.seen)}`
      : "";
  };
  el("filtration-mode").addEventListener("change", async (ev) => {
    filtrationPending = true;
    ev.target.disabled = true;
    try {
      await sendCommand("filtration", { mode: ev.target.value }, "Filtration set");
    } finally {
      filtrationPending = false;
    }
  });
  const renderLog = () => {
    const body = el("log-body");
    body.innerHTML = "";
    el("log-count").textContent = `${printLog.length} print${printLog.length === 1 ? "" : "s"}`;
    for (const job of printLog) {
      const tr = document.createElement("tr");
      tr.className = `res-${job.result}`;
      const meta = fileMeta(job.file || "");
      const cells = [
        [fmtDateTime(job.end), ""],
        [job.file || "—", "file"],
        [`${RESULT_TEXT[job.result] || job.result}${holdsText(job)}`, "res"],
        [`${job.start_known ? "" : "≥ "}${fmtDur(job.seconds)}`, "r"],
        [meta.seconds ? fmtDur(meta.seconds) : "—", "r"],
        [job.layer_total ? `${job.layer || 0}/${job.layer_total}` : "—", "r"],
      ];
      for (const [text, cls] of cells) {
        const td = document.createElement("td");
        td.textContent = text;
        if (cls) td.className = cls;
        tr.appendChild(td);
      }
      if (!job.start_known) tr.title = `OrcaSlicer first saw this print at ${job.start_pct}% — not a full print time`;
      if (job.paused_s) tr.title = `${tr.title ? `${tr.title}. ` : ""}Paused ${fmtDur(job.paused_s)} (not counted)`;
      for (const h of job.holds || [])
        tr.title += `\n${holdReason(h.reason)}: ${fmtDateTime(h.from)} – ${h.to ? fmtDateTime(h.to) : "now"}`;
      body.appendChild(tr);
    }
  };

  const loadLog = async () => {
    try {
      const data = await readJson(await api("/api/printlog", { cache: "no-store" }));
      printLog = data.jobs || [];
      knownTimes = data.known || {};
      renderLog();
      renderFilesList();
      if (selectedFile) selectFile(selectedFile);
    } catch (_) {}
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
      const res = await api("/api/command", {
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

  const confirmStart = (fileName = selectedFile && selectedFile.path, verb = "Start printing", btn = el("btn-file-start")) => {
    if (!fileName) return;
    const dlg = el("dlg-start");
    el("dlg-start-title").textContent = `${verb} ‘${basename(fileName)}’?`;
    const level = el("start-level");
    level.disabled = !localApi;
    level.checked = localApi && el("level-default").checked;
    el("start-level-note").classList.toggle("hidden", localApi);
    dlg.showModal();
    dlg.addEventListener(
      "close",
      () => {
        if (dlg.returnValue === "start") {
          const lv = localApi && level.checked;
          sendCommand(
            "start",
            { file: fileName, level: lv },
            lv ? "Print started — levelling the bed first" : "Print started",
            "",
            btn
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
      const res = await api("/api/files", { cache: "no-store" });
      const data = await readJson(res);
      if (data.busy || res.status === 503) {
        showBusy();
        el("files-count").textContent = "Busy";
        toast("Printer is busy", true);
        return;
      }
      clearBusy();
      allFiles = (data.files || []).map((f, i) => ({ ...f, order: i }));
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
      const res = await api("/api/refresh", { cache: "no-store" });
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
      const res = await api("/api/snapshot", { cache: "no-store" });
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
  // ---- slider lock: locked sliders only show values; unlocked ones can be dragged (or arrow keys)
  // to stage a new target, which is sent only with ✓ like a typed value. ----
  const LOCK_CLOSED = '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><rect x="5" y="11" width="14" height="10"/><path d="M8 11V7a4 4 0 0 1 8 0v4"/></svg>';
  const LOCK_OPEN = '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><rect x="5" y="11" width="14" height="10"/><path d="M8 11V7a4 4 0 0 1 7.8-1.3"/></svg>';
  const sliderUnlocked = { nozzle: false, bed: false, speed: false };
  const sliderDragging = { nozzle: false, bed: false, speed: false };
  const SLIDER_NAME = { nozzle: "nozzle", bed: "bed", speed: "speed" };
  const sliderBlocked = (id) => !printerOnline || commandBusy || hostBusy || !!ui[id].committing;

  const setSliderLockUi = (id) => {
    const open = sliderUnlocked[id];
    const btn = el(`btn-${id}-lock`);
    btn.innerHTML = open ? LOCK_OPEN : LOCK_CLOSED;
    btn.classList.toggle("is-unlocked", open);
    btn.setAttribute("aria-pressed", open ? "true" : "false");
    btn.title = open ? `Lock the ${SLIDER_NAME[id]} slider` : `Unlock the ${SLIDER_NAME[id]} slider to drag a new target (sent with ✓)`;
    btn.setAttribute("aria-label", btn.title);
    const gauge = el(`gauge-${id}`);
    gauge.classList.toggle("is-unlocked", open);
    gauge.tabIndex = open ? 0 : -1;
    gauge.setAttribute("aria-disabled", open ? "false" : "true");
  };

  const stageSliderValue = (id, value, fine) => {
    const step = fine ? 1 : specs[id].step;
    const v = clamp(id, Math.round(value / step) * step);
    el(`${id}-input`).value = String(v);
    ui[id].draft = v;
    ui[id].staged = v !== Number(specs[id].active);
    syncSetpointUi(id);
    el(`gauge-${id}`).setAttribute("aria-valuenow", String(v));
  };

  const sliderValueAt = (id, clientX) => {
    const r = el(`gauge-${id}`).querySelector(".sp-gauge-track").getBoundingClientRect();
    const frac = r.width > 0 ? Math.max(0, Math.min(1, (clientX - r.left) / r.width)) : 0;
    return specs[id].min + frac * (specs[id].max - specs[id].min);
  };

  ["nozzle", "bed", "speed"].forEach((id) => {
    const head = document.querySelector(`.setpoint[data-sp="${id}"] .sp-head`);
    const btn = document.createElement("button");
    btn.type = "button";
    btn.id = `btn-${id}-lock`;
    btn.className = "btn btn-icon sp-lock";
    const left = document.createElement("span");
    left.className = "sp-head-left";
    head.insertBefore(left, head.firstChild);
    left.append(head.querySelector(".sp-label"), btn);
    btn.addEventListener("click", () => {
      sliderUnlocked[id] = !sliderUnlocked[id];
      setSliderLockUi(id);
    });

    const gauge = el(`gauge-${id}`);
    gauge.setAttribute("role", "slider");
    gauge.setAttribute("aria-label", `${SLIDER_NAME[id]} target`);
    gauge.setAttribute("aria-valuemin", String(specs[id].min));
    gauge.setAttribute("aria-valuemax", String(specs[id].max));
    gauge.addEventListener("pointerdown", (ev) => {
      if (!sliderUnlocked[id] || sliderBlocked(id) || ev.button !== 0) return;
      ev.preventDefault();
      sliderDragging[id] = true;
      gauge.setPointerCapture(ev.pointerId);
      gauge.focus();
      stageSliderValue(id, sliderValueAt(id, ev.clientX), ev.shiftKey);
    });
    gauge.addEventListener("pointermove", (ev) => {
      if (sliderDragging[id]) stageSliderValue(id, sliderValueAt(id, ev.clientX), ev.shiftKey);
    });
    const endDrag = (ev) => {
      sliderDragging[id] = false;
      try { gauge.releasePointerCapture(ev.pointerId); } catch (_) {}
    };
    gauge.addEventListener("pointerup", endDrag);
    gauge.addEventListener("pointercancel", endDrag);
    gauge.addEventListener("keydown", (ev) => {
      if (!sliderUnlocked[id] || sliderBlocked(id)) return;
      const keys = { ArrowLeft: -1, ArrowDown: -1, ArrowRight: 1, ArrowUp: 1 };
      if (ev.key in keys) {
        ev.preventDefault();
        nudge(id, keys[ev.key], ev.shiftKey);
      } else if (ev.key === "Home" || ev.key === "End") {
        ev.preventDefault();
        stageSliderValue(id, ev.key === "Home" ? specs[id].min : specs[id].max, true);
      } else if (ev.key === "Enter") {
        ev.preventDefault();
        commitSetpoint(id);
      } else if (ev.key === "Escape") {
        ev.preventDefault();
        discardSetpoint(id);
      }
    });
    setSliderLockUi(id);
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
    try { localStorage.setItem("ff-camera", cameraOn ? "1" : "0"); } catch (_) {}
    if (!cameraOn) el("camera-wrap").classList.remove("fullscreen");
    setCameraUi();
  });

  // ---- save folder, snapshot, recording, timelapse ----
  const fmtClock = (secs) => {
    const s2 = Math.max(0, Math.floor(secs));
    const h = Math.floor(s2 / 3600);
    const m = Math.floor((s2 % 3600) / 60);
    const ss = String(s2 % 60).padStart(2, "0");
    return h ? `${h}:${String(m).padStart(2, "0")}:${ss}` : `${m}:${ss}`;
  };
  const fileOnly = (p) => basename(p);

  const renderMedia = () => {
    const m = mediaState;
    if (!m) return;
    syncLevelUi();
    const dir = el("save-dir");
    // The box is right-to-left so long paths keep their end visible; the LRM marks stop it from
    // flipping the path's own characters ("H:\" was shown as "\:H").
    dir.textContent = m.save_dir ? `\u200E${m.save_dir}\u200E` : "Not set — choose a folder";
    dir.title = m.save_dir || "";
    dir.classList.toggle("unset", !m.save_dir);
    el("btn-open-folder").disabled = !m.save_dir;

    const rec = m.recording || {};
    const recBtn = el("btn-record");
    recBtn.classList.toggle("is-recording", !!rec.active);
    el("rec-label").textContent = rec.active ? `${rec.held ? "Paused" : "Stop"} ${fmtClock(rec.seconds || 0)}` : "Record";
    recBtn.title = rec.active ? `Recording to ${rec.file} — click to stop` : "Record camera video";

    el("toggle-timelapse").checked = !!m.timelapse_enabled;
    const tl = m.timelapse || {};
    const cam = m.camera || {};
    const parts = [];
    let isError = false;
    // Held: the printer stopped (runout, error, pause, no progress); both carry on by themselves when it moves again.
    if (rec.active)
      parts.push(rec.held
        ? `Recording paused (${rec.hold_reason || "printer stopped"}) · continues in ${fileOnly(rec.file)} when the print resumes`
        : `Recording ${fileOnly(rec.file)} · ${rec.frames || 0} frames`);
    if (m.timelapse_enabled) {
      if (tl.active && tl.held) parts.push(`Timelapse paused (${tl.hold_reason || "printer stopped"}) · ${tl.frames || 0} frames so far`);
      else if (tl.active) parts.push(`Timelapse: ${tl.frames || 0} frames${tl.layer > 0 ? ` · layer ${tl.layer}` : ""}`);
      else parts.push("Timelapse on · starts with the next print");
      if (tl.error) { parts.push(tl.error); isError = true; }
    }
    if (cameraOn && cam.error && !cam.connected) { parts.push(`Camera: ${cam.error}`); isError = true; }
    else if (cam.connected && cam.fps) parts.push(`${cam.fps} fps`);
    if (!m.save_dir && (m.timelapse_enabled || rec.active)) { parts.push("Choose a save folder"); isError = true; }
    const conv = m.conversion || {};
    if (conv.running) parts.push("Converting to MP4…");
    else if (conv.last_error) { parts.push(`MP4: ${conv.last_error}`); isError = true; }
    if (m.save_dir && m.free_gb >= 0 && m.settings && m.free_gb < m.settings.min_free_gb) {
      // The timelapse/record error already says the same thing; say it once.
      if (!parts.some((x) => /GB free|nearly full/.test(x))) parts.push(`Only ${m.free_gb} GB free on the save drive`);
      isError = true;
    }
    const st = el("media-status");
    st.textContent = [...new Set(parts)].join(" · ");
    st.classList.toggle("is-error", isError);
  };

  const refreshMedia = async () => {
    try {
      const res = await api("/api/media/status", { cache: "no-store" });
      mediaState = await readJson(res);
      renderMedia();
    } catch (_) {}
  };

  const browseFolder = async (field = "save_dir") => {
    const btn = el("btn-browse");
    setButtonBusy(btn, true);
    try {
      const res = await postJson("/api/settings/browse", { field });
      mediaState = await readJson(res);
      renderMedia();
      return !!(mediaState && mediaState.save_dir);
    } catch (_) {
      toast("Could not open the folder dialog", true);
      return false;
    } finally {
      setButtonBusy(btn, false);
    }
  };

  // Run fn; if the server says no folder is set, ask for one and try once more.
  const withFolder = async (fn) => {
    let data = await fn();
    if (data && data.need_folder) {
      if (!(await browseFolder())) return data;
      data = await fn();
    }
    return data;
  };

  el("btn-browse").addEventListener("click", () => browseFolder("save_dir"));

  // ---- recording settings dialog ----
  const fillSettings = (st, ffmpeg) => {
    el("set-save-dir").value = st.save_dir || "";
    el("set-timelapse-dir").value = st.timelapse_dir || "";
    el("set-name").value = st.name_template || "";
    el("set-min-free").value = st.min_free_gb;
    el("set-record-fps").value = String(st.record_fps || 0);
    el("set-auto-record").checked = !!st.auto_record;
    el("set-tl-mode").value = st.timelapse_mode || "layer";
    el("set-tl-interval").value = st.timelapse_interval_s;
    el("set-tl-fps").value = st.timelapse_fps;
    el("set-tl-hold").value = st.timelapse_hold_s;
    el("set-mp4").checked = !!st.convert_mp4;
    el("set-codec").value = st.mp4_codec || "h264";
    el("set-crf").value = st.mp4_crf;
    el("set-keep-mkv").checked = !!st.keep_mkv;
    el("set-ffmpeg").value = st.ffmpeg_path || "";
    el("set-alert-popup").checked = st.alert_popup !== false;
    el("set-stall-min").value = st.alert_stall_min == null ? 15 : st.alert_stall_min;
    el("set-alert-source").textContent = localApi
      ? "Printer error codes (E0018 = no filament) are read from the printer."
      : "Without the check code Orca only sees that the print stopped making progress, not why. " +
        "Set it in Printer settings > Connection > API Key / Password.";
    if (ffmpeg) {
      el("set-ffmpeg-status").textContent = ffmpeg.found ? `Using ${ffmpeg.path}` : ffmpeg.error || "ffmpeg not found";
      el("set-ffmpeg-status").style.color = ffmpeg.found ? "" : "var(--bad)";
    }
    const free = mediaState && mediaState.free_gb;
    el("set-free-now").textContent = free >= 0 ? `(${free} GB free now)` : "";
    syncSettingsUi();
  };
  const syncSettingsUi = () => {
    el("set-tl-interval").disabled = el("set-tl-mode").value !== "interval";
    const mp4 = el("set-mp4").checked;
    ["set-codec", "set-crf", "set-keep-mkv", "set-ffmpeg"].forEach((id) => (el(id).disabled = !mp4));
  };
  const readSettings = () => ({
    timelapse_dir: el("set-timelapse-dir").value.trim(),
    name_template: el("set-name").value.trim(),
    min_free_gb: Number(el("set-min-free").value),
    record_fps: Number(el("set-record-fps").value),
    auto_record: el("set-auto-record").checked,
    timelapse_mode: el("set-tl-mode").value,
    timelapse_interval_s: Number(el("set-tl-interval").value),
    timelapse_fps: Number(el("set-tl-fps").value),
    timelapse_hold_s: Number(el("set-tl-hold").value),
    convert_mp4: el("set-mp4").checked,
    mp4_codec: el("set-codec").value,
    mp4_crf: Number(el("set-crf").value),
    keep_mkv: el("set-keep-mkv").checked,
    ffmpeg_path: el("set-ffmpeg").value.trim(),
    alert_popup: el("set-alert-popup").checked,
    alert_stall_min: Number(el("set-stall-min").value),
  });
  const loadSettingsDialog = async () => {
    const data = await readJson(await api("/api/settings", { cache: "no-store" }));
    fillSettings(data.settings || {}, data.ffmpeg);
  };
  ["set-tl-mode", "set-mp4"].forEach((id) => el(id).addEventListener("change", syncSettingsUi));
  document.querySelectorAll("[data-browse]").forEach((btn) => {
    btn.addEventListener("click", async () => {
      // Browse saves the picked path at once; keep the rest of the unsaved form.
      const draft = readSettings();
      await browseFolder(btn.dataset.browse);
      const data = await readJson(await api("/api/settings", { cache: "no-store" }));
      const st = data.settings || {};
      fillSettings({ ...st, ...draft, save_dir: st.save_dir, [btn.dataset.browse]: st[btn.dataset.browse] }, data.ffmpeg);
    });
  });
  el("btn-media-settings").addEventListener("click", async () => {
    try {
      await loadSettingsDialog();
    } catch (_) {
      toast("Could not read the recording settings", true);
      return;
    }
    const dlg = el("dlg-media-settings");
    dlg.showModal();
    dlg.addEventListener(
      "close",
      async () => {
        if (dlg.returnValue !== "save") return;
        try {
          mediaState = await readJson(await postJson("/api/settings", readSettings()));
          renderMedia();
          toast("Recording settings saved");
        } catch (_) {
          toast("Could not save the recording settings", true);
        }
      },
      { once: true }
    );
  });
  el("btn-open-folder").addEventListener("click", async () => {
    try {
      const data = await readJson(await postJson("/api/open-folder"));
      if (!data.ok) toast(data.error || "Could not open the folder", true);
    } catch (_) {
      toast("Could not open the folder", true);
    }
  });

  el("btn-snapshot").addEventListener("click", async () => {
    const btn = el("btn-snapshot");
    setButtonBusy(btn, true);
    try {
      const data = await withFolder(async () => readJson(await postJson("/api/camera/snapshot")));
      if (data.ok) toast(`Snapshot saved: ${fileOnly(data.file)}`);
      else toast(data.error || "Snapshot failed", true);
    } catch (err) {
      toast(String(err), true);
    } finally {
      setButtonBusy(btn, false);
    }
  });

  el("btn-record").addEventListener("click", async () => {
    const recording = mediaState && mediaState.recording && mediaState.recording.active;
    try {
      if (recording) {
        const data = await readJson(await postJson("/api/record/stop"));
        if (data.ok) toast(`Recording saved: ${fileOnly(data.file)}`);
        else toast(data.error || "Recording failed", true);
      } else {
        if (!cameraOn) {
          cameraOn = true;
          setCameraUi();
        }
        const data = await withFolder(async () => readJson(await postJson("/api/record/start")));
        if (data.ok) toast(`Recording to ${fileOnly(data.file)}`);
        else toast(data.error || "Could not start recording", true);
      }
    } catch (err) {
      toast(String(err), true);
    }
    refreshMedia();
  });

  el("toggle-timelapse").addEventListener("change", async (ev) => {
    const want = !!ev.target.checked;
    if (want && !(mediaState && mediaState.save_dir) && !(await browseFolder())) {
      ev.target.checked = false;
      toast("Timelapse needs a save folder", true);
      return;
    }
    try {
      mediaState = await readJson(await postJson("/api/settings", { timelapse: want }));
      renderMedia();
      toast(want ? "Timelapse on: one frame per layer, saved when the print ends" : "Timelapse off");
    } catch (_) {
      toast("Could not change the timelapse setting", true);
    }
  });

  const toggleFullscreen = (force) => {
    const wrap = el("camera-wrap");
    const on = force === undefined ? !wrap.classList.contains("fullscreen") : force;
    if (on && !cameraOn) {
      cameraOn = true;
      setCameraUi();
    }
    wrap.classList.toggle("fullscreen", on);
  };
  el("btn-fullscreen").addEventListener("click", () => toggleFullscreen());
  el("camera").addEventListener("click", () => toggleFullscreen());
  document.addEventListener("keydown", (ev) => {
    if (ev.key === "Escape") toggleFullscreen(false);
  });

  // ---- upload ----
  const showUpload = (u) => {
    const box = el("upload-progress");
    if (!u || (!u.active && !u.done)) {
      box.classList.add("hidden");
      return;
    }
    box.classList.remove("hidden");
    const pct = u.total ? Math.round((u.sent / u.total) * 100) : 0;
    el("upload-bar").style.width = u.active ? `${Math.max(2, pct)}%` : "100%";
    const mb = (n) => (n / 1048576).toFixed(1);
    el("upload-text").textContent = u.active
      ? `Uploading ${u.name} · ${u.total ? `${mb(u.sent)} / ${mb(u.total)} MB` : "starting…"}`
      : u.success ? `Uploaded ${u.name}` : `Upload failed: ${u.error}`;
  };

  const pollUpload = async () => {
    if (uploadPolling) return;
    uploadPolling = true;
    el("btn-upload").disabled = true;
    try {
      for (;;) {
        const u = await readJson(await api("/api/upload/status", { cache: "no-store" }));
        showUpload(u);
        if (!u.active) {
          if (u.done) {
            if (u.success) toast(`Uploaded ${u.name}`);
            else toast(`Upload failed: ${u.error}`, true);
            hostBusy = false;
            setTimeout(() => el("upload-progress").classList.add("hidden"), 6000);
            await loadFiles();
          }
          break;
        }
        await new Promise((r) => setTimeout(r, 500));
      }
    } catch (_) {
      toast("Lost track of the upload", true);
    } finally {
      uploadPolling = false;
      el("btn-upload").disabled = false;
    }
  };

  el("btn-upload").addEventListener("click", async () => {
    try {
      const start = el("upload-start").checked;
      const data = await readJson(await postJson("/api/upload/pick", { start, level: start && localApi && el("level-default").checked }));
      if (data.cancelled) return;
      if (!data.ok) {
        toast(data.error || "Upload failed", true);
        return;
      }
      showUpload(data);
      pollUpload();
    } catch (err) {
      toast(String(err), true);
    }
  });

  // Drop files from Explorer/Finder onto the Files panel.
  const filesCard = document.querySelector(".card-files");
  filesCard.addEventListener("dragover", (ev) => {
    if (!ev.dataTransfer || !Array.from(ev.dataTransfer.types || []).includes("Files")) return;
    ev.preventDefault();
    filesCard.classList.add("drop-target");
  });
  filesCard.addEventListener("dragleave", () => filesCard.classList.remove("drop-target"));
  filesCard.addEventListener("drop", async (ev) => {
    ev.preventDefault();
    filesCard.classList.remove("drop-target");
    const file = ev.dataTransfer && ev.dataTransfer.files && ev.dataTransfer.files[0];
    if (!file) return;
    if (!/\.(gcode|3mf|gx|g)$/i.test(file.name)) {
      toast("Only .gcode, .3mf and .gx files can be uploaded", true);
      return;
    }
    try {
      const start = el("upload-start").checked ? "1" : "0";
      const level = start === "1" && localApi && el("level-default").checked ? "1" : "0";
      const res = await api(`/api/upload/data?name=${encodeURIComponent(file.name)}&start=${start}&level=${level}`, {
        method: "POST",
        headers: { "Content-Type": "application/octet-stream" },
        body: file,
      });
      const data = await readJson(res);
      if (!data.ok) {
        toast(data.error || "Upload failed", true);
        return;
      }
      showUpload(data);
      pollUpload();
    } catch (err) {
      toast(String(err), true);
    }
  });

  // ---- delete ----
  el("btn-file-delete").addEventListener("click", () => {
    if (!selectedFile) return;
    const file = selectedFile;
    const dlg = el("dlg-delete");
    el("dlg-delete-title").textContent = `Delete ‘${file.name}’?`;
    dlg.showModal();
    dlg.addEventListener(
      "close",
      async () => {
        if (dlg.returnValue !== "delete") return;
        const ok = await sendCommand("delete", { file: file.path }, "", "Failed to delete file", el("btn-file-delete"));
        if (!ok) return;
        await loadFiles();
        if (allFiles.some((f) => f.path === file.path)) toast("The printer kept the file (delete not supported by this firmware)", true);
        else toast(`Deleted ${file.name}`);
      },
      { once: true }
    );
  });

  el("file-sort").addEventListener("change", () => {
    try { localStorage.setItem("ff-sort", el("file-sort").value); } catch (_) {}
    renderFilesList();
  });

  el("toggle-light").addEventListener("change", async (ev) => {
    const want = !!ev.target.checked;
    lightPending = true;
    const ok = await sendCommand(want ? "led_on" : "led_off", {}, "", want ? "Failed to turn light on" : "Failed to turn light off");
    lightPending = false;
    if (ok) lightOn = want;
    else ev.target.checked = !!lightOn;
    setLightActionsUi();
  });

  el("btn-refresh").addEventListener("click", () => fullRefresh());
  el("btn-log").addEventListener("click", () => loadLog());
  el("btn-files").addEventListener("click", () => loadFiles());
  el("file-search").addEventListener("input", renderFilesList);
  el("btn-file-start").addEventListener("click", () => confirmStart());
  el("btn-reprint").addEventListener("click", () => confirmStart(reprintFile, "Reprint", el("btn-reprint")));
  el("btn-cancel").addEventListener("click", () => confirmStop(el("btn-cancel")));
  el("alert-cancel").addEventListener("click", () => confirmStop(el("alert-cancel")));
  el("alert-resume").addEventListener("click", () =>
    sendCommand("resume", {}, "Print resumed", "Failed to resume print", el("alert-resume")));
  el("level-default").addEventListener("change", async (ev) => {
    try {
      mediaState = await readJson(await postJson("/api/settings", { level_before_print: !!ev.target.checked }));
      renderMedia();
    } catch (_) {
      toast("Could not save the levelling setting", true);
    }
  });

  // Defaults before first poll
  el("nozzle-input").value = "0";
  el("bed-input").value = "0";
  el("speed-input").value = "100";
  syncSetpointUi("nozzle");
  syncSetpointUi("bed");
  syncSetpointUi("speed");
  setCameraUi();

  setLightActionsUi();
  try {
    cameraOn = localStorage.getItem("ff-camera") !== "0";
    const sort = localStorage.getItem("ff-sort");
    if (sort) el("file-sort").value = sort;
  } catch (_) {
    cameraOn = true;
  }
  cameraUrl = "/api/camera/stream";
  setCameraUi();
  api("/api/config", { cache: "no-store" })
    .then(readJson)
    .then((cfg) => {
      deleteSupported = !!cfg.delete_supported;
      localApi = !!cfg.local_api;
      syncLevelUi();
      updatePrintButton();
    })
    .catch(() => {});
  refreshMedia();
  setInterval(() => {
    if (!document.hidden) refreshMedia();
  }, 2000);
  api("/api/upload/status", { cache: "no-store" })
    .then(readJson)
    .then((u) => {
      if (u.active) {
        showUpload(u);
        pollUpload();
      }
    })
    .catch(() => {});
  loadLog().then(() => fullRefresh()).then(() => loadFiles());

  const pollMs = 4000;
  setInterval(() => {
    if (document.hidden) return;
    tick();
  }, pollMs);
  document.addEventListener("visibilitychange", () => {
    if (!document.hidden) tick();
  });
})();
