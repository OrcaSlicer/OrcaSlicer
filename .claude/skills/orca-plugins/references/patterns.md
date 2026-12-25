# Working patterns

Idioms taken from `sandboxes/*.py` and `tools/mcp/tests/plugins/*`. Read those files for complete
versions.

## Config with defaults applied on read

```python
_DEFAULTS = {"inset_mm": 1.0, "keep_types": True}


class Cfg(orca.script.ScriptPluginCapabilityBase):
    def get_name(self):
        return "Cfg"

    def get_default_config(self):
        return _DEFAULTS

    def _config(self):
        try:
            stored = json.loads(self.get_config())
        except (AttributeError, TypeError, ValueError):
            stored = {}
        if not isinstance(stored, dict):
            stored = {}
        return {**_DEFAULTS, **stored}
```

`get_config()` always returns a JSON string (`"{}"` before the first save), so `json.loads`
succeeds on a fresh plugin; unknown or badly typed values are replaced by defaults.

## Window plus worker queue (Script)

`on_message` runs on the UI thread; `execute` runs on the worker. Use a `queue.Queue` to hand work
across, and unblock it from `on_cancelled`.

```python
class Editor(orca.script.ScriptPluginCapabilityBase):
    window = None
    _commands = None
    _cancelled = False

    def get_name(self):
        return "Editor"

    def execute(self):
        if self.window is not None and self.window.is_open():
            return orca.ExecutionResult.success("Editor is already open")
        commands = queue.Queue()
        self._commands = commands
        self._cancelled = False
        try:
            self.window = orca.host.ui.create_window(
                PAGE, "Editor",
                on_message=lambda msg: commands.put(msg),
                on_close=lambda: commands.put(None))
            while not self._cancelled:
                command = commands.get()
                if command is None:
                    break
                self._handle(command)
        finally:
            self.window = None
            self._commands = None
        return orca.ExecutionResult.success()

    def on_cancelled(self):
        # Runs on another thread: only touch thread-safe state.
        self._cancelled = True
        if self._commands is not None:
            self._commands.put(None)
```

Never do heavy work in `on_message`: it blocks the UI thread. Enqueue and let the worker do it.

## Slicing edit in place

```python
def execute(self, ctx):
    if ctx.step != orca.slicing.Step.posSlice or ctx.object is None:
        return orca.ExecutionResult.success()

    inset_mm = self._config()["inset_mm"]
    if inset_mm <= 0.0:
        return orca.ExecutionResult.success()          # nothing to do: no work, no message

    inset = int(round(inset_mm / orca.slicing.unscale(1)))   # mm -> scaled units, live scale

    for layer in ctx.object.layers():
        if ctx.cancelled():
            break
        for region in layer.regions():
            edited = []
            for surface in region.slices.surfaces:
                for shrunk in surface.expolygon.offset(-inset):
                    edited.append(orca.host.Surface(surface.surface_type, shrunk))
            region.slices.set(edited)                  # types preserved per surface
        layer.make_slices()                            # re-derive lslices after editing
    return orca.ExecutionResult.success()
```

- `Surface` objects read from a collection are invalidated by `set`/`append`/`clear`; build new
  ones and write them back.
- `layer.make_slices()` keeps islands, skirt, brim and support coherent with the edit.
- Edits only reach later stages if the step runs before the stage that consumes them.

## Lifecycle event handler

```python
def on_lifecycle_event(self, event, ctx):
    if event != orca.LifecycleEvent.ProjectAfterSave:
        return
    path = os.path.join(orca.host.plugin.storage(), "saves.txt")
    with open(path, "a", encoding="utf-8") as f:
        f.write(ctx.name + "\n")
```

It runs on the thread that raised the event; keep it short and do not call UI APIs from a slicing
event.

## Offering an operation to agents

```python
def measure(args):
    return {"twice": args.get("a", 0) * 2}


@orca.plugin
class Package(orca.base):
    def register_capabilities(self):
        orca.register_operation(
            "measure", "Doubles a number.",
            {"type": "object", "properties": {"a": {"type": "number"}}},
            measure, changes=False)
```

- The name must be letters, digits and underscores; the schema must be an object schema or None.
- The handler receives the arguments as a dict and returns a JSON value.
- `changes=False` marks a read-only operation; the default is `changes=True`.
- It is called as `plugin.<plugin_key>.measure` through `tool_call` or `orca.host.tools.call`.

## Pages echo

```python
class Echo(orca.pages.PagesPluginCapabilityBase):
    def get_name(self):
        return "Echo"

    def get_ui(self):
        return """<html><body>
<button onclick="orca.postMessage({ping: 1})">Ping</button>
<pre id="out"></pre>
<script>orca.onMessage(d => document.getElementById("out").textContent = JSON.stringify(d));</script>
</body></html>"""

    def on_message(self, data):
        self.post_message({"echo": data})
```

## Custom config UI

```python
def has_config_ui(self):
    return True

def get_config_ui(self):
    return """<html><body>
<label>Inset (mm) <input id="v" type="number" step="0.1"></label>
<button id="save">Save</button>
<script>
  var current = orca.getConfig();
  document.getElementById("v").value = current.inset_mm || 1.0;
  document.getElementById("save").onclick = function () {
    orca.saveConfig({ inset_mm: parseFloat(document.getElementById("v").value) });
  };
  orca.onConfig(function (cfg) { current = cfg; });
</script>
</body></html>"""
```

The page is sandboxed: use only the `window.orca` bridge and the injected `--orca-*` theme
variables.

## Multi-capability plugin

```python
@orca.plugin
class Package(orca.base):
    def register_capabilities(self):
        orca.register_capability(InsetEverySlice)
        orca.register_capability(GCodeStamp)
```

One plugin can mix types (for example a slicing capability that also stamps the G-code, and a
page that configures both). Each capability gets its own config entry and enable switch.
