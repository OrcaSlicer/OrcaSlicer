# Threads, async, UI marshalling and cancellation

Background: `docs/HLSD/python-plugin-async-bridge.md`.

## Which thread runs what

| Code | Thread |
| --- | --- |
| Module import, `register_capabilities()` | the plugin-load worker |
| Script `execute()` (sync or async) | one worker thread per invocation, with its own asyncio loop for `async def` |
| `PrinterAgentBase.files_*` file hooks | the dedicated serial `PrinterAgentFileRuntime` worker (synchronous Python, no asyncio loop) |
| `PrinterAgentBase.supports_feature()` | the caller/UI thread; keep it fast and free of locks or I/O |
| SlicingPipeline `execute(ctx)` | the slicing worker |
| Pages `on_message`, window `on_message`/`on_submit`/`on_close` | the UI thread |
| `on_lifecycle_event` | the thread that raised the event (UI or slicing thread) |
| `on_load`, `on_unload`, `on_cancelled` | the loading/unloading thread |

## Script: sync and async

```python
class Fetch(orca.script.ScriptPluginCapabilityBase):
    def get_name(self):
        return "Fetch"

    async def execute(self):
        data = await asyncio.to_thread(requests.get, "https://example.com")
        orca.host.ui.message(f"got {len(data.content)} bytes")
        return orca.ExecutionResult.success()
```

- Both forms run on the worker. The loop is created for the invocation and closed after it.
- A host call such as `begin_update()` does not suspend the loop: it blocks the worker until the
  UI settles, then returns.
- Blocking the worker is safe; blocking the UI thread is not.

## Marshalling to the UI

`orca.host.ui.*` marshals to the UI thread and waits for the result. From the Script worker this
is correct. From the UI thread it would deadlock the marshalling path, and from a slicing hook it
can deadlock because the UI thread may be parked on the slicing worker.

Rule of thumb: call `orca.host.ui` only from a Script worker (or a thread it started).

## Threads

- Starting a thread needs the `threading` grant (`request_permissions(threading=True)`).
- Threads a plugin starts inherit the plugin's audit attribution.
- Use `threading.Thread`, `concurrent.futures`, or asyncio tasks on the invocation loop.
- Do not pass host objects (windows, presets, slicing pointers) to another thread; their
  lifetimes are bound to the call or the UI.

## Cancellation and unload

- `on_cancelled()` is called before the run is cancelled. Use it to set a flag and unblock any
  queue the worker waits on.
- A synchronous `execute` cannot be interrupted; the cancellation flag is checked before the run
  starts and at whatever points your code checks.
- An `async def` task is cancelled with `task.cancel()`, observed at the next suspension point.
  A blocking host call is not interrupted.
- A plugin's own `asyncio.CancelledError` counts as a cancellation only when the host requested
  it; otherwise it is a genuine error.
- Unload drains runs: do not start new work in `on_unload()`, and release references so the drain
  can finish.
- Windows owned by a plugin are closed on unload; `on_close` is not fired on a forced teardown.

## Printer file hooks

- `PrinterAgentBase.files_list`, `files_thumbnail`, `files_read`, `files_delete`, `files_metadata`,
  `files_read_project`, `files_move`, `files_mkdir` and `files_rmdir` are synchronous Python methods
  on one FIFO file worker with at most 32 accepted jobs. They are not invoked by
  `ScriptAsyncRuntime`; do not make them `async def` or return a coroutine.
- One long hook blocks every other filesystem call until it returns. Do not block the file worker on
  the UI thread (for example with a blocking UI-marshalling call): unload drains active Python work,
  so that can deadlock. Use Python `threading` events only if the hook truly needs to wait, and keep
  waits short; release them from `on_cancelled()`.
- Non-read completions are delivered on the captured main-thread dispatcher; `files_read` chunk and
  `done` callbacks run on the file worker. Keep callbacks short and do not touch wx objects from the
  worker; host GUI callbacks already marshal to the main thread.
- Unload cancels queued jobs by removing them from the execution queue and finishing their native
  cancellation on the worker; active hooks observe cancellation before and after each Python call.
  Disabled capabilities with active file work still receive `on_cancelled()` and cancellation.
  Dispatcher clear/replace/reset claims pending main completions as cancelled.
- File hooks run off the UI thread, so an undeclared filesystem or network event is denied on the
  first attempt and queued for the user; retry after approval (see [permissions.md](permissions.md)).

## Slicing hooks

- Synchronous only. An `async def execute` is rejected: the coroutine cannot be cast to
  `ExecutionResult` and surfaces as a slicing error.
- Long loops should check `ctx.cancelled()` and return early.
- No UI calls, no blocking on other threads, no keeping graph pointers after return.
