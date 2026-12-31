# Permissions and the audit hook

OrcaSlicer installs a CPython audit hook and checks every recognized event a plugin raises
against that plugin's grants. It is a Python audit policy, not an OS sandbox: the plugin runs in
the app process with the user's rights, and native code, subprocesses and events outside the map
are not restricted. The full policy is `docs/HLSD/plugin-permissions.md`.

## Declaring

```python
@orca.plugin
class MyPackage(orca.base):
    def register_capabilities(self):
        orca.request_permissions(
            fs_read=["/home/me/models"],
            fs_readwrite=["/home/me/models/export"],
            network=["https://example.com"],
            tools=True,
        )
        orca.register_capability(MyScript)
```

Do not call `orca.host.plugin.storage()` from `register_capabilities()`: the plugin is not yet
registered with the manager at that point. Use it from capability calls, where it returns your
private folder.

`request_permissions` arguments:

| Argument | Kind | Covers |
| --- | --- | --- |
| `fs_read` | target list | read-shaped filesystem events |
| `fs_readwrite` | target list | write-mode `open`, rename, chmod, copy, move, archive extraction |
| `fs_create` | folder list | `os.mkdir`, `os.symlink`, ... A literal folder grants direct children only; `<folder>/*` grants the tree; a sole `*` grants everything |
| `fs_delete` | folder list | `os.remove`, `shutil.rmtree`, ... Same folder and tree forms as `fs_create` |
| `network_http` | target list | HTTP and socket events (URLs) |
| `network_socket` | target list | socket addresses |
| `network` | URL list | http(s) URLs, normalized to `scheme://host`; covers every path and port on that host, and raw sockets to it |
| `process` | target list | `subprocess.Popen`, `os.spawn*`, `os.exec*`, ... by tool name |
| `threading` | bool | starting threads with `_thread.start_new_thread` |
| `tools` | bool | calling `orca.host.tools` |

- Call it from `register_capabilities()`; outside plugin loading it raises `ValueError`.
- Targets must be the strings the audit event reports: canonical absolute paths, URLs, executable
  names. A relative tree root is resolved when the request is made, and a relative tree entry
  never matches afterwards.
- The app shows one combined prompt for the targets not already granted, after
  `register_capabilities()` returns and before capability instances are created. Denying aborts
  the load. With full access already on, declarations are accepted without a prompt.
- Already-granted targets are not asked for again.

## Implicit access (no grant needed)

- `data_dir()` is read-write: the plugin folders, storage, profile cache and package files.
- `resources_dir()` is read-only.
- Standard-library files are readable (site-packages are not exempt).
- The folder of the exported G-code file during `psGCodePostProcess`.
- Entries inside a granted writable root, and nested events of a granted root operation.

## Denied paths (no grant or full access can reach them)

Base names that start with the app configuration names, the cloud user-secret file, or
`.install_state.json`; and any path component equal to `secret`, `secrets`, `cert`, `certs`,
`certificate`, `certificates`, `conf` or `config`. Below `data_dir()` only components below
`data_dir()` are checked.

## At runtime

For a recognized event raised inside a plugin call the decision order is:

1. unconditional denied path -> deny;
2. covered by a granted running operation -> allow (nested deletes still checked);
3. implicit allowed root or standard-library read -> allow;
4. `full_access` -> allow;
5. matching saved grant -> allow;
6. otherwise prompt.

A granted prompt saves the target for a persistent category. A denied or unanswered prompt raises
`PermissionError` in the plugin.

**Off the main thread the current event is denied and the prompt is queued.** The Script worker,
the plugin-load worker, the printer-agent file worker and the slicing worker are not the UI thread,
so the first attempt fails with `PermissionError` even when the user later says Yes; retry after
approval and the saved grant applies. Recursive delete consent is one-time and bound to a matching
retry within one minute. Printer-agent `files_*` hooks run on that file worker, so network or
filesystem work started inside a hook follows the same first-attempt-denied/retry rule;
`supports_feature()` runs on the caller/UI thread and must not do network or blocking I/O.

## Scripts are not plugins

Code run from the Run Script panel, `--run`, or an agent's `script_run` has an identity of its own
(`(script)` or `(mcp)`) and no sidecar, so it has no grants: only denied paths and implicit roots
apply, and anything else is denied. The setting **Run Python scripts unrestricted**
(`--unrestricted-scripts` for one run) lifts this. Use it when iterating on host API code with
`--run`.

## Full access

`full_access` is a per-plugin switch in the Plugins dialog's Permissions tab. It turns off the
permission decision for recognized events (after the denied-path check), accepts declarations
without prompting, and allows tool calls. It is a user decision, not something a plugin sets.

## Debugging a PermissionError

1. Read the message: it names the event target or the setting.
2. Check whether the target is implicit (is it under `data_dir()`?) or denied by name.
3. Declare the exact target the event reports, or call from a context where the operation is
   already granted.
4. Remember the off-main-thread rule: one denial, then retry.
5. Inspect the stored grants in the plugin's `.install_state.json` (do not edit it by hand) or the
   Permissions tab of the Plugins dialog.
