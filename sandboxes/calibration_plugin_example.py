# /// script
# requires-python = ">=3.12"
#
# [tool.orcaslicer.plugin]
# name = "Temperature Sweep Example"
# description = "Contributes a small temperature-tower calibration with its own HTML UI (example)."
# author = "OrcaSlicer"
# version = "0.1.0"
# ///
"""Temperature sweep: a minimal calibration capability.

The host adds this calibration to the Calibration menu. Its HTML page collects a start and end
temperature and asks the host to prepare the existing temperature-tower test through
``CalibrationHost.temperature``. The host owns the window, the project-replacement prompts, the
Calib_Params validation and the test itself, so the plugin only supplies the UI and the two values.

No plan, recipe, resume or print-time hook is involved. The plugin asks for no permissions: the
temperature test is one of the preparation operations the calibration API already offers.
"""
import math

import orca

# The temperature-tower range the desktop dialog supports. The host keeps its own bounds; this
# check gives the person an earlier, clearer message.
_MIN_TEMPERATURE = 155.0
_MAX_TEMPERATURE = 500.0
_DEFAULT_START = 230.0
_DEFAULT_END = 190.0
_DEFAULT_STEP = 5.0

_UI = """
<!doctype html>
<html lang="en">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <style>
    :root { color-scheme: light dark; }
    body {
      margin: 0;
      padding: 24px;
      font: 14px/1.45 system-ui, sans-serif;
      background: var(--orca-bg, #ffffff);
      color: var(--orca-fg, #1f2328);
    }
    h1 { margin: 0 0 8px; font-size: 20px; }
    p { margin: 0 0 18px; color: var(--orca-muted, #656d76); }
    .row { display: flex; gap: 16px; flex-wrap: wrap; margin-bottom: 18px; }
    label { display: grid; gap: 6px; font-weight: 600; }
    input {
      width: 160px;
      padding: 8px 10px;
      font: inherit;
      color: inherit;
      background: var(--orca-input-bg, #ffffff);
      border: 1px solid var(--orca-border, #d0d7de);
      border-radius: 6px;
    }
    button {
      padding: 9px 16px;
      font: inherit;
      font-weight: 600;
      color: var(--orca-button-fg, #ffffff);
      background: var(--orca-accent, #0969da);
      border: 0;
      border-radius: 6px;
      cursor: pointer;
    }
    button:disabled { opacity: 0.55; cursor: default; }
    #status { min-height: 1.4em; margin-top: 16px; }
    #status.error { color: var(--orca-error, #cf222e); }
  </style>
</head>
<body>
  <h1>Temperature sweep</h1>
  <p>The host prepares OrcaSlicer's temperature tower with these values. The start temperature
     must be above the end temperature.</p>

  <div class="row">
    <label>Start (°C)
      <input id="start" type="number" min="155" max="500" step="5">
    </label>
    <label>End (°C)
      <input id="end" type="number" min="155" max="500" step="5">
    </label>
  </div>

  <button id="prepare" type="button">Prepare temperature test</button>
  <p id="status" role="status"></p>

  <script>
    (function () {
      const defaults = (window.orcaCalibration && window.orcaCalibration.defaults) || {};
      const start = document.getElementById("start");
      const end = document.getElementById("end");
      const prepare = document.getElementById("prepare");
      const status = document.getElementById("status");

      start.value = Number.isFinite(defaults.start) ? defaults.start : 230;
      end.value = Number.isFinite(defaults.end) ? defaults.end : 190;

      function value(input) {
        const number = Number(input.value);
        return Number.isFinite(number) ? number : NaN;
      }

      function showStatus(text, error) {
        status.textContent = text;
        status.className = error ? "error" : "";
      }

      prepare.addEventListener("click", function () {
        const startValue = value(start);
        const endValue = value(end);
        if (!Number.isFinite(startValue) || !Number.isFinite(endValue)) {
          showStatus("Enter both temperatures.", true);
          return;
        }
        if (startValue <= endValue) {
          showStatus("The start temperature must be above the end temperature.", true);
          return;
        }

        prepare.disabled = true;
        showStatus("Preparing…", false);
        // The host validates these values again, overlays them on CalibParams and runs the
        // temperature test. It closes this dialog on success.
        window.orca.postMessage({
          type: "calibration.prepare",
          params: {start: startValue, end: endValue, step: 5}
        });
      });

      if (window.orca && typeof window.orca.onMessage === "function") {
        window.orca.onMessage(function (data) {
          if (data && data.type === "calibration.error") {
            prepare.disabled = false;
            showStatus(data.message || "The host refused the test.", true);
          }
        });
      }
    })();
  </script>
</body>
</html>
"""


class TemperatureSweep(orca.calibration.CalibrationCapabilityBase):
    """A calibration whose UI drives the existing temperature-tower preparation operation."""

    def get_name(self):
        # Stable local identity. Together with the plugin key it becomes the calibration's host id.
        return "temperature_sweep_example"

    def get_label(self):
        return "Temperature sweep (example)"

    def get_default_params(self):
        params = orca.calibration.CalibParams()
        params.start = _DEFAULT_START
        params.end = _DEFAULT_END
        params.step = _DEFAULT_STEP
        params.nozzle_based_resize = True
        return params

    def check_params(self, params):
        for name, value in (("Start", params.start), ("End", params.end)):
            if not math.isfinite(value):
                return f"{name} temperature must be a finite number."
            if not _MIN_TEMPERATURE <= value <= _MAX_TEMPERATURE:
                return (f"{name} temperature must be between {_MIN_TEMPERATURE:g} and "
                        f"{_MAX_TEMPERATURE:g} °C.")
        if params.start <= params.end:
            return "The start temperature must be above the end temperature."
        return ""

    def get_ui(self):
        return _UI

    def prepare(self, params, host):
        # The host owns the project replacement, its prompts and the test. A False return means the
        # host cancelled or failed; it reports that outcome through the normal calibration path.
        host.temperature(params)


@orca.plugin
class TemperatureSweepPackage(orca.base):
    def register_capabilities(self):
        orca.register_capability(TemperatureSweep)
