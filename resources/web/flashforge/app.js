(() => {
  const el = (id) => document.getElementById(id);
  let lastPreviewFile = "";

  const setBadge = (ok, text) => {
    const badge = el("conn-badge");
    badge.textContent = text;
    badge.className = `badge ${ok ? "badge-ok" : "badge-bad"}`;
  };

  const fmtTemp = (v) => (v == null || Number.isNaN(v) ? "—" : `${Number(v).toFixed(0)}°C`);

  const refreshPreview = async (fileName) => {
    const wrap = el("preview-wrap");
    const img = el("preview");
    const note = el("preview-note");
    if (!fileName) {
      note.textContent = "No active job";
      wrap.classList.add("hidden");
      img.removeAttribute("src");
      lastPreviewFile = "";
      return;
    }
    if (fileName === lastPreviewFile && img.getAttribute("src")) {
      note.textContent = fileName;
      return;
    }
    try {
      const res = await fetch(`/api/thumbnail?file=${encodeURIComponent(fileName)}`, { cache: "no-store" });
      if (!res.ok) {
        note.textContent = `${fileName} · no preview`;
        wrap.classList.add("hidden");
        img.removeAttribute("src");
        lastPreviewFile = "";
        return;
      }
      const blob = await res.blob();
      const url = URL.createObjectURL(blob);
      if (img.dataset.objectUrl) URL.revokeObjectURL(img.dataset.objectUrl);
      img.dataset.objectUrl = url;
      img.src = url;
      note.textContent = fileName;
      wrap.classList.remove("hidden");
      lastPreviewFile = fileName;
    } catch (err) {
      note.textContent = String(err);
    }
  };

  const sendCommand = async (cmd) => {
    const note = el("cmd-note");
    note.textContent = `${cmd}…`;
    try {
      const res = await fetch("/api/command", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ cmd }),
      });
      const data = await res.json();
      note.textContent = data.ok ? `${cmd} ok` : (data.error || `${cmd} failed`);
    } catch (err) {
      note.textContent = String(err);
    }
  };

  const render = (snap) => {
    const info = snap.info || {};
    const status = snap.status || {};
    const temp = snap.temp || {};
    const progress = snap.progress || {};
    const camera = snap.camera || {};

    el("printer-name").textContent = info.Name || info.Type || snap.host || "Flashforge";
    el("printer-meta").textContent = [
      info.Type,
      info.Firmware ? `FW ${info.Firmware}` : null,
      info.SN ? `SN ${info.SN}` : null,
    ].filter(Boolean).join(" · ");

    el("machine-status").textContent = status.MachineStatus || status.Status || "—";
    el("move-mode").textContent = status.MoveMode ? `Move mode: ${status.MoveMode}` : "—";

    const pct = Number(progress.PercentageCompleted || 0);
    el("progress-value").textContent = `${pct}%`;
    el("progress-bar").style.width = `${Math.max(0, Math.min(100, pct))}%`;
    const file = status.CurrentFile ? `File: ${status.CurrentFile}` : null;
    const bytes = progress.BytesTotal
      ? `${progress.BytesPrinted} / ${progress.BytesTotal}`
      : null;
    el("progress-bytes").textContent = [file, bytes].filter(Boolean).join(" · ") || "Idle or unknown";

    el("nozzle-temp").textContent = fmtTemp(temp.Temperature);
    el("nozzle-target").textContent = `target ${fmtTemp(temp.TargetTemperature)}`;
    el("bed-temp").textContent = fmtTemp(temp.BedTemperature);
    el("bed-target").textContent = `target ${fmtTemp(temp.BedTargetTemperature)}`;

    el("host-line").textContent = `${snap.host}:${snap.port}`;
    el("updated").textContent = `Updated ${new Date().toLocaleTimeString()}`;

    if (snap.ok) {
      setBadge(true, status.MachineStatus || "Online");
    } else {
      setBadge(false, "Offline");
    }

    refreshPreview((status.CurrentFile || "").trim());

    const wrap = el("camera-wrap");
    const img = el("camera");
    const note = el("camera-note");
    if (camera.available && camera.url) {
      note.textContent = camera.url;
      wrap.classList.remove("hidden");
      if (img.dataset.src !== camera.url) {
        img.dataset.src = camera.url;
        img.src = camera.url;
      }
    } else {
      note.textContent = "No camera stream on :8080 (normal for Adventurer 3).";
      wrap.classList.add("hidden");
      img.removeAttribute("src");
      delete img.dataset.src;
    }
  };

  const tick = async () => {
    try {
      const res = await fetch("/api/snapshot", { cache: "no-store" });
      const snap = await res.json();
      if (!res.ok && snap.error) {
        setBadge(false, "Error");
        el("printer-name").textContent = "Printer unreachable";
        el("printer-meta").textContent = snap.error;
        return;
      }
      render(snap);
    } catch (err) {
      setBadge(false, "Bridge error");
      el("printer-meta").textContent = String(err);
    }
  };

  el("btn-pause").addEventListener("click", () => sendCommand("pause"));
  el("btn-resume").addEventListener("click", () => sendCommand("resume"));
  el("btn-stop").addEventListener("click", () => {
    if (window.confirm("Stop the current print?")) sendCommand("stop");
  });

  tick();
  setInterval(tick, 2500);
})();
