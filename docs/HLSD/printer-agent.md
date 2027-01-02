# Printer agents

Printer agents isolate printer-specific communication from the rest of OrcaSlicer. The GUI and
`DeviceManager` operate on a shared set of printer operations and device state; a selected printer
agent implements those operations for a particular printer ecosystem. The agent boundary allows
Bambu, Moonraker-based printers, built-in integrations, and Python-provided integrations to use the
same application workflow without making the GUI understand every printer protocol.

The boundary carries one representation, the Orca Printing Communication Protocol (OPCP). The device layer
builds OPCP commands and reads OPCP reports whatever the printer is, and each printer agent converts between
OPCP and the protocol its printer speaks. OPCP has no command for a few functions, such as the nozzle rack;
the device layer builds commands of its own for those, and a printer that does not know one refuses it.

`BBLPrinterAgent` converts in both directions. `to_opcp_envelopes()` turns a Bambu printer's messages into
OPCP ones before the device layer sees them. Its outgoing preparation, `translate_outgoing_document()`,
translates deterministic fields (AMS load/unload and slot edit fields, calibration table rows and the
top-level flow calibration slot, and Orca filament ids) to Bambu wire form, and resolves BBL
calibration tray ids from the addressed printer's session topology where a canonical command omits
them. It translates `print.set_airflow` to `set_airduct`; the send path rejects a filter selection that
is not boolean, is outside cooling mode, or is unsupported by the printer's manifest.
`print.set_nozzle_temp` goes out as a `gcode_line` to a printer with one tool. `print.set_fan` and
`print.set_extrusion_length` go out as one to a printer without per-tool commands (P1, A1), which does not
know them. Until the printer has reported, all three go out as they are. Explicit wire
values, including -1 sentinels, are preserved; a calibration payload whose
required context or topology is missing is rejected rather than sent partially translated. Stateless
translation still removes negative table-row `cali_idx` values and rewrites filament ids even when
tray resolution is deferred; only required tray resolution is skipped there or rejected on the send
path.

`OrcaPrinterAgent` has little to convert, because its printers speak OPCP themselves. Its outgoing
preparation keeps the payload unchanged after gating, its report path reads camera and manifest state but
forwards the original report payload, and it adapts only a few typed commands.

On the wire, `OrcaPrinterAgent` speaks the Orca Printing Communication Protocol (OPCP), the protocol
OrcaSlicer, printers and the OrcaCloud gateway use with each other. The agent speaks it with a printer
directly on the LAN, and with the OrcaCloud gateway, over the MQTT connection `OrcaCloudServiceAgent`
owns, when it reaches a printer through OrcaCloud. The protocol's specification, JSON Schema and
conformance traces are in `docs/OPCP/`, a git submodule of
[OrcaSlicer/OPCP](https://github.com/OrcaSlicer/OPCP) that follows its `main` branch. Run
`git submodule update --init docs/OPCP` to check it out, and `git submodule update --remote docs/OPCP`
to move it to the latest specification. How the Orca agent speaks OPCP, from the requests it sends on its
own and the payloads it rewrites to where it departs from the specification, is in
[The Orca printer agent](orca-printer-agent.md).

## Components

The system has four relevant layers:

```text
GUI / DeviceManager / MachineObject
              |
        NetworkAgent
          /       \
 IPrinterAgent   ICloudServiceAgent
      |                 |
 printer protocol   authentication and cloud services
```

### `DeviceManager` and `MachineObject`

`DeviceManager` owns the application-facing printer workflow. It maintains `MachineObject` instances,
updates their state, lists the devices a picker can select (`get_selectable_machine_list()`: the active
agent's with `use_printer_agents` off, those of every registered agent with it on), and initiates
operations such as homing, temperature changes, printing, subscriptions, and camera playback.

`MachineObject` remains the shared state model used by the GUI. It does not contain the implementation
of a printer protocol, and it holds canonical status and camera fields rather than vendor transport
state. When a device is discovered or returned by a cloud query, the device is tagged
with the `printer_agent_id` of the agent that found it. Selecting a device makes the agent in that tag
live, so an operation never goes through an agent that does not own the device.

When a decision needs transport facts, the caller builds a generic `PrinterTransportContext` with
`MachineObject::make_transport_context()` from the device id, trusted model id, LAN address, LAN mode,
readiness and owning agent, and passes it to the agent's endpoint, upload or probe operation. The
device layer keeps no vendor transport getters or caches: live-view and file transport selection lives
in the BBL agent, status-tunnel display asks the live agent `uses_status_tunnel()`, TPU-left support
is queried with `printer_supports_feature("firmware_support_print_tpu_left")` (the Bambu agent evaluates
the printer profile and the raw `fun2` bit 7). Storage composition takes the attached provider's
`storage_actions()` and file capabilities as its source of truth for model downloads as well as the
other storage actions.

Together they form the device layer: it builds the commands every agent receives and parses the status
every agent delivers.

### `NetworkAgent`

`NetworkAgent` is the façade used by the GUI and `DeviceManager`. It owns:

- the currently selected `IPrinterAgent`;
- the registered cloud-service instances, indexed by provider;
- callbacks shared by the active printer agent and the application;
- the forwarding methods for printer commands, the full current `IPrinterFileOperations` surface
  (file capabilities, connection lifecycle, storage-aware paged listing, identifier-aware
  thumbnail/read/delete/batch-delete, batch metadata, model-archive fetch, project-file reads and
  mutations), storage actions, optional transport hooks (`plan_endpoint`, `create_upload_session`,
  `make_internal_upload_probe`, `uses_status_tunnel`), virtual-camera ownership
  (`owns_virtual_camera_stream`) and cloud operations. Upload-storage discovery is not forwarded by
  `NetworkAgent`; it belongs to the `IPrinterUploadSession` returned by `create_upload_session`.

With `use_printer_agents` on, the live agent is the owner of the connected printer, which may differ
from the agent the printer preset names. The preset's agent says what the G-code is for; the live
agent says which printer the application is talking to. Selecting a printer makes its owning agent
live: `DeviceManager::set_selected_machine()` resolves the owner first (a printer whose agent cannot be
resolved leaves the current connection alone), disconnects the previous printer, installs the owner
with `NetworkAgent::set_printer_agent()`, which increments the machine-list generation, disconnects the
old agent and removes its callbacks, and tells the application once the new selection is stored.
A printer whose agent is not registered cannot be selected: the picker greys it with a tooltip, and the
print and send dialogs do not list it. With `use_printer_agents` on, a saved printer that names no agent
belongs to the preset's agent: the picker lists it with that agent's printers, and selecting it
connects through that agent, making it live when another agent is. The selection gives the printer that
agent in memory, so the connect result finds it; a successful connect saves it under that agent, and a
failed one takes the agent away again, so a wrong guess is not kept. Agents that never report a failed
connect, the Moonraker family, keep the guessed agent in memory only until the next selection. The print
and send dialogs list such a printer but never pick it as their default; only the user's own choice
selects it. With the setting off, a printer that names no agent is greyed in the picker, cannot be
selected and is dropped from the list at an agent install.

With the setting off, there is one active printer agent for the currently selected printer preset.
Switching the preset increments the machine-list generation, disconnects the old printer agent,
removes its callbacks, and installs the newly selected agent. The façade then forwards printer
operations to that agent.

### Preset changes and the preset's host

With `use_printer_agents` on, changing the printer preset leaves a connected printer and its agent in
place. While a printer is connected, a preset that names a `print_host` selects that host only when its
agent is registered and is not the Bambu agent, and its host target (agent, address and port, plus the
access code for Moonraker) differs from the one last applied, so editing other printer settings, saving,
or loading a plugin never replaces a printer picked on the Device page. A preset with no host resets the
target last applied, and a printer reconnected at startup counts the preset's host as applied. With
nothing connected, a preset change installs the preset's agent and selects its printer as it does with
the setting off. An agent that connects to the host the preset names (the Moonraker family) creates a
record for that host through the preset's agent, unless another agent already owns its `dev_id`, in
which case it keeps that owner; a record owned by the Orca agent, which never connects, is re-inserted
under the preset's agent. An agent that scans the LAN (the Orca agent and a Python agent that opts in)
never creates a record from `print_host`: it selects the saved or discovered printer already known at
that address and, when there is none, keeps a selected printer or restores the last selected one under
the agent, otherwise leaving the selection alone for the user to connect on the Device page. A printer
added by IP address is detected through, and recorded under, the preset's agent. If the live agent has
been unregistered (a plugin unloaded), the preset change tears the connection down and installs the
preset's agent.

### Startup reconnect

`last_connected_printers` holds the `dev_id` of the printer last selected. A selection writes it and a
deselect erases it, whether by hand, on sign-out, or after a failed or lost connection (an Orca-agent
printer stays selected on a lost connection while its agent retries); only the deselect before an agent
swap leaves it. Turning the setting off erases it, since nothing records it while the setting is off.
Once per session, at startup, that printer, when it is in the local list and belongs to another agent
than the preset's, reconnects with the owner taken from its local record, before the preset's own
selection. The preset's selection follows when it cannot be reconnected, when it leaves the device list,
when its LAN connect later reports a failure or a lost connection (for an agent that deselects on a lost
connection), or when it has neither connected nor sent its status within `DeviceManager::RESTORE_WAIT`
(30 s), checked on the device refresher's 5 s tick. The time limit covers agents that keep retrying an
unreachable printer without reporting it, as the Orca agent does, and those that report no failed
connect (the Moonraker family). The wait ends at the next selection of any kind, so a printer picked by
hand is never replaced.

### Networking restart

Before a networking restart rebuilds the agent, a connected printer of an agent other than the preset's
is disconnected through its own agent, which is still live; the rebuild then installs the preset's agent
and selects its printer. A printer of the preset's own agent is left to the rebuild, as with the setting
off.

### Printing and sending to another agent's printer

When Prepare prints or sends to a printer whose agent differs from the preset's, it warns before
anything is sent and lets the user continue; an incompatible printer model blocks. Picking another
agent's printer in the Print or Send dialog selects it, which makes its agent live and disconnects the
current printer. With nothing connected, the Print dialog lists the preset's agent's printers first,
and the Send dialog, with no remembered printer either, picks the first of them, so both default to the
preset's agent when it has a printer online.

The Device page draws a printer from what it reports and what its capability manifest offers, not from its
agent or the preset's vendor. Decisions about the preset's own layout, such as how its extruders map to the
printer's tools, still read the preset's vendor.

With `use_printer_agents` on, the Print dialog (for the plate, not a file on the printer) and the
Send to printer storage dialog decide with `print_gate()` (`DevSyncCompat.h`) from the printer's
`classify_sync()` differences. Two cases block (`print_blocked()`): a known model other than the
preset's that the app does not treat as compatible with it (`compatible_machine`, as
`DevPrinterConfigUtil::is_printer_model_compatible()` reads it; an upgrade kit already counts through
the shown model), and a printer of another agent than the preset's that reports no model or one no
installed profile knows. Every other difference is printed to after the dialog's warnings: the agent,
the extruder count, a compatible model, and no model or an unknown one through the preset's own agent,
which is the usual Klipper printer under its own Klipper preset. The sync is stricter: it still asks
about any of these.

The Print and Send buttons stay enabled and the status line states the block, so pressing them opens a
modal instead of starting a job. Where a switch can be planned, the status line names the printer's
model and the preset's and says that Send switches to its preset, as the modal will offer; the plan
behind it is kept until the printer or its inputs change, since a plan may read every vendor's models. Where `plan_switch()` in `Plater.cpp` plans a switch to, or install
of, the printer's own preset, as for a sync, the modal names the printer, its model and the preset's
model and offers Switch, Device Page and Cancel. Switch closes the dialog, then plans again and
switches or installs with no sync, and the modal has said the plate must be sliced again; Device
Page closes the dialog and opens the Device tab; Cancel returns to it. Otherwise (no model, an
unknown model no vendor offers, a failed plan) the modal says the printer cannot be printed to and
offers Device Page and OK. A blocked printer that has reported no model while it holds one to
confirm, such as a saved record before its first discovery reply, is waited for rather than called a
mismatch, for 15 seconds from the first time Print or Send asked about it (in practice from when the
dialog opened); the block is then worded as waiting for its model, and after the wait the usual rule
applies. MCP `print_start` and `printer_send` refuse a blocked printer before opening a dialog
(`printer_model_mismatch`, `printer_model_pending`). With the setting off none of this applies and the
existing model checks and their unknown-model warning stand; the print host's upload dialog is never
affected.

### Syncing from an incompatible printer

With `use_printer_agents` on, `classify_sync()` (`DevSyncCompat.h`) compares the printer with the preset:
the agent, the model and the extruder count. A printer that reports no model is unidentified and one
whose model no installed profile knows is unknown; both are differences, not mismatches. An extruder
count of 0 is unknown and never a mismatch. The automatic syncs (on picking a printer preset, on
returning to Prepare, on loading a project) do not run for an incompatible printer. A sync started by
hand (the printer sync button, the pre-slice "Sync now", the filament sync button) asks once before
anything is synced.

A printer of another known model, or of an unknown model while the preset's model is known
(`sync_may_switch()`), is offered its own preset where a vendor offers the model with a nozzle.
`plan_sync_switch()` (`DevSyncSwitch.h`) is a pure function that picks the model and nozzle, and plans
no switch to the preset's own model. `Plater::switch_preset_for_sync()` gives it the loaded vendors'
models, and reads every vendor the app ships, on the UI thread behind a busy cursor, when that plans no
switch. Installed, the question names the target preset, with Yes, No and Device Page,
which opens the Device tab; not installed, a Yes/No question offers the install, and its Yes asks about
unsaved changes, runs `Ops::install_printers()` and refreshes the model registry. Either question starts
with the agent line when the agents differ too. A Yes selects the preset, and whatever still differs
syncs as after a Yes to the best-effort question; a No syncs nothing. Where the switch cannot be done, a
message says why and nothing syncs: before the question, when the planned preset is not found or, for a
known model, the vendors' models cannot be read or offer no nozzle; after a Yes, when the install fails
or leaves no preset, the preset cannot be selected or is still for another model, or the print target
changes. A Cancel at either unsaved-changes prompt, or Device Page, syncs nothing without a message. A
printer of another known model is not synced best effort, unless its model arrives while the best-effort
question is open; the consent then covers it.

A printer of another agent than the preset's whose model cannot be found (`sync_model_unfound()` in
`DevSyncSwitch.h`): it reports no model, or one no installed profile knows and no switch could be
planned for, is not synced best effort. A message says the printer does not report its model, or names
the model it reports that no installed preset is for, so the preset cannot be matched to it, and asks the
user to select its preset and sync again, with Go to Device Page and OK; nothing syncs. This is the agent rule of `print_blocked()`, so a printer the sync
cannot match is the one Print and Send block.

Any other difference gets the best-effort question, which lists each difference and has Yes, No and
Device Page: the agent, the extruder count, and, through the preset's own agent, an unidentified model
and an unknown model that no vendor offers (or whose vendors cannot be read) or that meets a preset of
unknown model. On Yes to it each item
syncs where it can. The nozzle diameter comes from the preset's variant that has it, so the printer
preset can switch variant, and a user preset can move to the system preset of that variant. The AMS
counts sync on a two-extruder preset. A printer that reports no flow type never has it forced to
Standard, and a best-effort sync writes only a flow type the preset offers. With a different extruder
count the nozzles and AMS counts are skipped, and a multi-nozzle preset gets no nozzle sync from an
unidentified or unknown model. A change of print target during the sync stops it and says so. When the
printer sync button leaves something unsynced, a modal report lists it and offers the filaments. The
project-load preset switch runs for an incompatible printer too.

With the setting on, the filament sync does not refuse a printer of another model as another printer; it
asks the question above, and every other refusal stays. The printer sync button's Yes covers the one
filament step it offers; if the printer or its inputs changed meanwhile, that step asks again. MCP
`filament_sync_ams` with a `mode` asks nothing and keeps its refusals; with no arguments it is the
filament sync button and asks as it does.

The diameter, flow and AMS checkmarks show what matches and are recomputed from the config against the
device on every printer message. The flow mark needs the setting on and a printer that reports flow, and
with the setting on a single-extruder preset also shows the nozzle mark on its Variant box. A printer of
the preset's model shows the preset mark whatever its agent; an unidentified or unknown model loses only
that mark. A printer of another known model, or with a different extruder count, clears every mark, as
with the setting off.

### Several printers

`NetworkAgent::agent_for(agent_id)` returns the agent for any registered ID, through a resolver the
application installs, so a caller is not limited to the live agent. The application holds one printer
connection at a time. Three places enforce it: `DeviceManager::set_selected_machine()` disconnects the
previous printer before it connects the new one, `NetworkAgent::set_printer_agent()` disconnects the
outgoing agent whenever another one goes live, and `GUI_App::restart_networking()` disconnects a
selected printer of another agent before the rebuild. `DeviceManager::get_print_target()` returns the
printer Prepare prints to and syncs from, the connected printer. Three places assume the one connection:

- `DeviceManager::get_my_machine()` filters by the live agent;
- `restart_networking()` disconnects `get_selected_machine()`, not every printer in `get_connected_machines()`;
- `DeviceManager::record_user_last_machine()` and `last_connected_printers` store one `dev_id`, overwriting the last.

Discovery is not tied to the active agent. See [Discovery](#discovery).

Cloud operations are selected separately using a provider key. `NetworkAgent` forwards a cloud request
to the matching `ICloudServiceAgent`, and forwards cloud camera operations with a device ID. The
printer agent receives a cloud-agent pointer through `set_cloud_agent()` when it is created, allowing
printer communication to obtain cloud tokens without depending on a concrete cloud implementation.

### `IPrinterAgent`

`IPrinterAgent` is the printer-facing contract and extends `IPrinterFileOperations`. It covers:

- cloud-relay and direct-LAN message delivery;
- LAN connection, discovery, binding, and certificates;
- printer subscriptions and callbacks;
- per-device capability queries (`supports_command`, `supports_feature`);
- print operations;
- printer file operations: file capabilities, connection lifecycle and status, storage-aware paged
  listing in the G-code or timelapse root, path/name file identifiers for legacy timelapse entries,
  thumbnails, chunked reads, metadata, model-archive fetch, stored-file start, single and batch
  deletion, project-file reads, and move/directory mutations;
- storage actions beyond the typed file operations: the stored-print mode, print-history and
  timelapse-space offers, the model-download and all-listed-models policies, and the provider's
  internal-storage selector and placeholder asset;
- filament synchronization;
- camera capability and local camera URL reporting, the camera list and selection, camera
  orientation, and whether a live virtual-camera service belongs to a device
  (`owns_virtual_camera_stream`);
- optional transport operations (`plan_endpoint`, `create_upload_session`,
  `make_internal_upload_probe`, `uses_status_tunnel`);
- optional device-scoped web interface and administration page URL reporting;
- printer command methods.

`IPrinterFileOperations` is the typed storage contract implemented directly by agents and the plugin
bridge. `file_capabilities(dev_id)` reports `PrinterFileCapabilities` (list, thumbnail, read, remove,
metadata, read_project, move, mkdir, rmdir, directories, list_is_snapshot) and `storage_actions(dev_id)`
reports `PrinterStorageActions`; both answer from cached state without network I/O.
`PrinterStorageActions` is authoritative for the provider's stored-print mode (`NoPrint` by default),
print-history and timelapse-space offers, model-download permission (`allow_model_download`, true by
default), all-listed-models permission (`allow_all_listed_models`, false by default), internal-storage
selector and placeholder asset (both empty by default). `PrinterFileSystem` has one `Attach` consumer
for `IPrinterFileOperations`, holds only that shared reference and never casts it to `IPrinterAgent`;
the attached operations implementation supplies `storage_actions()` as well as the file operations. The connection hooks
`printer_file_connection_info`, `prepare_printer_file_connection`, `retry_printer_file_connection` and
`reset_printer_file_connection` let `PrinterFileSystem` prepare, display, retry and clear a device
connection without a connection object between them: `prepare` reports waiting-enable, waiting-support
and status through its info callback, and reports an asynchronous connection failure's status through
its failure callback. The filesystem does not start a prepare or retry while another preparation is in
flight. A preparation failure keeps its status text; an enabled failed preparation is retried once
automatically on the next device update when the device is ready, and a failure reported before the
device is ready is prepared again when the device becomes ready. Repeated device updates do not
restart an already-ready waiting, busy or resolving preparation. `retry_printer_file_connection`
returns `PrinterFileRetry`: `Handled` guarantees that the implementation completes the preparation
through the callbacks it retained from `prepare_printer_file_connection`, including a synchronous
completion, while `NotHandled` (the default) makes the filesystem start a fresh preparation. A missing,
shut-down or reset session returns `NotHandled` and never claims responsibility for callbacks. Listing
failures and the other file-operation results are grouped by the shared `classify_printer_file_error()`: connection failures,
missing files, unsupported requests, malformed replies, cancellation, update requirement
(`ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED`) and other non-connection refusals. The filesystem maps
those groups to `ERROR_PIPE`, `FILE_NO_EXIST`, `FILE_TYPE_ERR`, `ERROR_JSON`, `ERROR_CANCEL`,
`PRINTER_UPDATE_REQUIRED` and `ERROR_LIST`; only connection failures mark the connection failed and
schedule a fresh preparation and listing after reconnect, while another refusal leaves it ready. A listing advertised with
`list_is_snapshot` is one complete snapshot from a single request; its `truncated` flag means the
printer's snapshot is incomplete, not that another page can be requested. Every typed file
operation and mutation defaults to `ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED` or false, and the connection
hooks default to an immediately ready connection, so an agent implements only what its printer
supports. The interface has no backend or filesystem factory: connect wiring attaches the device
agent's implementation directly to `PrinterFileSystem`
([Printer storage hooks](#printer-storage-hooks) and
[Message and command flow](#message-and-command-flow)).

A file is addressed by path relative to its storage root; a legacy protocol may instead list a
timelapse entry by bare name with no path. `PrinterFileIdentifier` and its `PrinterFileIdentifierKind`
(`Path` or `Name`) carry that distinction, and listing entries report their kind. The thumbnail,
read, single-delete and batch-delete operations each have an identifier-preserving overload whose
default forwards the value to the path-only overload, so agents that implement only the path-only
operation keep working; the thumbnail overload also takes a picture key, letting a model archive's
thumbnail key name the picture instead of the default thumbnail. Listing has a
storage-aware paged overload `list_printer_files(dev_id, root, storage, path, offset, callback)` whose
default ignores the storage selector and calls the path-only overload; an agent that implements a
storage selector forwards the caller's opaque token, for example `internal` for its internal-storage
view. `PrinterFileMetadata` carries `estimated_time`, `filament_total`, `filament_weight`, `plates`, and
optional provider-native model presentation in `title`, `thumbnail` and `plate_thumbnails`.
`fetch_printer_model_archive(PrinterModelArchiveRequest, cancelled, callback)` takes a neutral request
(device, root, path-or-name identifier, listed size) and a cancellation predicate, and fetches the
lightweight model archive a provider needs to start a stored print (relationships, model and metadata
configs, and plate thumbnails when the provider uses them) without the G-code body; its default reports
unsupported so callers may fall back to reading the whole file. `start_stored_print(const
PrinterStoredPrintRequest&)` starts a stored file from a neutral request (device, storage-relative path,
plate, connection type); its default reports unsupported, and `IPrinterAgent` provides a compatibility
bridge that translates it to `start_sdcard_print()` for an agent advertising
`StoredPrintMode::StoredPath`.

`PrinterTransportContext` and the endpoint types (`PrinterEndpointUse`, `PrinterEndpointState`,
`PrinterEndpointResult`, `PrinterEndpointDone`, `PrinterEndpointPlan`) live in `PrinterTransport.hpp`;
there are no free global vendor adapters. `plan_endpoint(context, use)` returns a plan for `LiveView`,
`VirtualCamera` or `FileBrowser`; `create_upload_session(context)` returns an `IPrinterUploadSession`;
`make_internal_upload_probe(context)` prepares an internal-storage upload probe callable;
`uses_status_tunnel()` reports the agent's recorded status tunnel use for the selected Cloud
connection. Their defaults return an unsupported plan, no session, an empty callable and false.
`IPrinterAgent` also owns internal-storage eligibility and parameter adaptation:
`allows_internal_storage_print(dev_id, config)` defaults to false, and
`apply_internal_storage_print(params, enabled)` defaults to doing nothing. The BBL agent allows the
preference only when a non-null configuration has `disable_emmc_print` equal to the literal `"0"` or
`"false"` (any other value, including empty, missing, `"1"`, `"true"` or whitespace, disallows it), and
sets `PrintParams::try_emmc_print` through its parameter adapter. `MachineObject::make_print_target()`
builds a snapshot of the live device, owning agent instance and identity, connection generation and
`internal_print_enabled`, the last combining the manifest capability
`is_support_internal_storage_print` with the owning agent's preference;
`MachineObject::can_print_to_internal_storage()` returns that snapshot's decision. `PrintJob` captures
the snapshot on the GUI thread, revalidates it before sending and passes the captured boolean to the
captured owning agent's parameter adapter, so the preference is never reread on a worker. Eligibility is
independent of the probe result: an eligible normal LAN print asks its owning agent
`make_internal_upload_probe(context)`, which is prepared on the GUI thread without network I/O and
captures immutable endpoint data, not GUI objects; the worker invokes the returned callable at most
once. Access-code verification uploads use disabled internal storage while the real job receives the
captured decision. `owns_virtual_camera_stream(dev_id, service_url)` reports whether a live
virtual-camera service URL belongs to `dev_id`; its default is false, and the BBL agent parses its own
`bambu:///` URL and matches the exact `device` parameter so the GUI never interprets vendor URL
parameters. The transport decision and all vendor state stay inside the owning agent: `BBLPrinterAgent`
keeps its `BblMediaTransport` snapshot and endpoint planning in `BBLPrinterTransport`, its upload
session in `BBLPrinterUploadSession`, its private file-protocol session in `BBLPrinterFileSession`, and
its status-tunnel state in its connection callback ownership. The BBL file session shares its endpoint
routing with `BBLPrinterTransport`: `bbl_file_route()` applies the unsupported, busy, usable-local,
address-required, LAN-only-unavailable and remote precedence for both the file endpoint planner and
session preparation. Each session target has an epoch and each connection records its epoch; a reset
or retarget advances the epoch and cancels queued and checked-out operations from the old one, so stale
cancel commands, send failures, read failures and callbacks never touch the new target, and shutdown is
serialized and reentrant-safe. A native file frame splits at its first two-byte `\n\n` delimiter within
the sample into header and payload; a frame without one is JSON-only with an empty payload (including a
lone trailing newline), payload bytes stay bounded to the sample, and truncated payloads reject the
read. The BBL file session decodes one native listing request into a sorted, newest-first snapshot,
keeps the printer's own truncation flag and advertises `list_is_snapshot`, without a persistent
pagination cache; its model-archive operation asks metadata for plate thumbnail keys, fetches the
lightweight archive and falls back to a full read only when the archive reports unsupported, keeping a
metadata failure non-fatal and preserving cancellation and update-required errors; its model-archive
metadata lists only sliced plates with one-based indices, sorted and deduplicated, and its full-read
fallback checks contiguous offsets and the listed size. BBL file operations prepare that
private session transparently when an operation arrives outside the Storage browser, such as a
project-file read before the Storage tab is opened: the transparent preparation is non-interactive,
without an IP-address dialog, and defers the operation while an asynchronous tunnel target resolution
is in flight. A healthy prepared session is reused, duplicate preparation calls for the same session
state report its current state, and a retry or IP-address dialog does not invalidate an in-flight
preparation or reopen an active dialog.

Concrete built-in implementations include the Bambu wrapper, the native Orca/Moonraker path, and
other printer-agent implementations registered by the application. A printer agent may use either
the cloud agent, a direct LAN connection, or both.

`Http` reports an unfollowed 3xx through its error callback with the actual status, while a 304
completes with status 304.

An agent may report `tool_display_order(dev_id, tool_count)` from cached device state. Each entry
is a zero-based device tool ID in display order; for a two-tool printer the first entry is the left
tool. An empty result leaves the order unspecified. The GUI uses identity order for generic devices
and the Bambu two-tool convention when the corresponding agent is unavailable. Invalid permutations
are rejected. This order controls presentation, not the preset's `physical_extruder_map`, which
routes logical tools to physical tools.

#### Cameras

`get_camera_stream_mode()`, `get_camera_url()` and `get_camera_orientation()` describe the camera the
Device tab plays. An agent for a printer with several cameras also lists them with `get_cameras()`, a
vector of `CameraInfo`:

- `name` is shown in the camera picker; when it is empty the Device tab labels the camera with the
  translated "Camera N";
- `uid` is stable across connections and never shown; the Device tab saves it per printer to restore
  the user's choice on the next connection, falling back to `name` when it is empty;
- `mode`, `url` and `orientation` are the same values the single-camera getters return for it.

`get_selected_camera_index()` is the index in `get_cameras()` that the single-camera getters describe,
and `select_camera(index)` changes it, returning whether the selection changed. The Device tab shows the
camera picker only when the list has more than one camera, and restarts playback on the newly selected
camera when one was playing. The defaults list no cameras, so agents with one camera need not implement
them.

`CameraOrientation` describes how a camera is mounted: its picture is turned clockwise by `rotation`
degrees (0, 90, 180 or 270), then mirrored by `flip_horizontal` and `flip_vertical`, matching
Moonraker's webcam settings and the web frontends. `wxMediaCtrl3` applies it to every decoded frame of
a stream it plays and reports the turned video size, while `WebMediaController` applies the same order
with CSS. The default is the identity orientation. The minimum stream width check in `MediaPlayCtrl`
uses the width the camera sends, before rotation, so a camera turned a quarter is not rejected.

`get_camera_stream_mode()` and `get_camera_url()` report a directly playable stream when the agent has
one, including a BBL printer whose raw state carries a validated `ipcam.stream_url` or
`ipcam.streams` entry; a WebRTC mode uses the Cloud provider's device connection. An agent with no
direct stream implements `plan_endpoint()` instead, returning a `PrinterEndpointPlan` for
`PrinterEndpointUse::LiveView` or `VirtualCamera`. `MediaPlayCtrl` chooses between the direct stream
and the endpoint plan from the mode alone, so a printer does not take both paths. For an endpoint
plan it dispatches on `PrinterEndpointState`, treats the result URL as opaque, and asks the provider
with the current device snapshot on each request; it keeps no remembered endpoint and does not switch
local or remote preference after a failure. A result for another machine or a superseded endpoint
request epoch is dropped. The BBL agent's `BBLPrinterTransport` performs its
legacy local/remote endpoint planning and remote URL resolution from its private transport state.

The Device sidebar shows Web interface and Admin tabs independently when the selected printer's
agent returns the corresponding device-scoped URL. Both pages are loaded on demand and cleared
when the selected printer or agent changes. The default for either URL is empty; no built-in agent
currently supplies an Admin URL.

For the web interface, Moonraker returns the connected host and scheme, including the connection port when present.
For an active OrcaSonar LAN printer, the Orca agent returns its host on the default HTTP
port. This opens an installed printer interface such as Fluidd or Mainsail, or OrcaSonar's
interface when it is configured to listen on that port. For a cloud printer, the Orca agent returns
the OrcaCloud printer page at the cloud agent's frontend address.

### `ICloudServiceAgent`

`ICloudServiceAgent` owns authentication and services provided by a cloud backend. It covers login
state, tokens, user and printer lists, settings synchronization, model services, cloud messages, and
cloud camera operations.

Cloud camera operations are device-scoped:

- `get_camera_url(dev_id, callback)` obtains a stream URL for one device;
- `get_printer_connection(dev_id)` returns the WebRTC connection to one device, which its camera and its
  files share, where the provider supports it.

This is separate from the local camera URL exposed by `IPrinterAgent`, which is currently scoped to
the active printer agent because a normal LAN agent represents one physical printer connection.

## Agent registration and selection

`NetworkAgentFactory` maintains the printer-agent registry. Each registry entry contains an agent ID,
a display name, and a factory function. Built-in agents register during application initialization.
Python printer-agent capabilities register dynamically and contribute an agent ID and factory entry.

The selected printer preset contains the printer-agent choice. If no explicit choice is stored, the
application preserves the existing default behavior: Bambu presets select the Bambu agent and other
presets select the native Orca agent. When a preset is changed, `GUI_App` resolves the effective agent
ID, takes that agent from the registry, which created it when networking was built, and installs it in
`NetworkAgent`, unless a printer is connected and printer agents are on (see
[Preset changes and the preset's host](#preset-changes-and-the-presets-host)).

A preset counts as a Bambu preset when its `printer_model` names a model of the installed Bambu vendor
profile, so a user preset derived from a Bambu system preset keeps the Bambu agent, and a custom printer
with no vendor model gets the Orca agent. Other vendors' system profiles name their agent in
`printer_agent` explicitly, as the Creality, Qidi and Snapmaker profiles do. The user changes the choice
with the *Printer Agent* option (printer settings, *Basic information* › *Advanced*, Advanced mode),
which lists the registered agents. Picking the preset's default agent stores an empty value, so the
preset keeps following the default.

For a preset that does not use the Bambu device tab, the native *Device* page, the printer picker and
printing through an agent appear only while the preference *Use printer agents instead of print hosts*
(`use_printer_agents`, *Developer* › *Experimental Features*) is on. It is off by default, and such
presets then use the print-host upload flow.

The registry rejects conflicting agent IDs. This matters for Python plugins because an agent ID is the
stable identity used by presets and device ownership; two enabled plugin capabilities must not claim
the same ID.

## Message and command flow

There are two low-level message paths:

- `send_message()` publishes a command through the printer's cloud relay;
- `send_message_to_printer()` sends a command directly to the printer over the LAN path.

Both paths accept a JSON string, quality-of-service and flag values, and return the existing network
status code domain. The agent owns the conversion from that JSON contract to its native transport.

Device-layer requests leave through one funnel, `MachineObject::publish_json`. It uses the LAN path for
a device whose connection type is `lan` and the cloud relay otherwise; a request never falls back from
one path to the other. It refuses with `ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED` a request for a device whose
owning agent is not the active one. In the other direction the agent hands messages to the device layer
through its message callbacks, one for the LAN and one for the cloud relay, as OPCP messages, which is
all the device layer reads: `MachineObject::parse_json()` is the single entry for reports and replies.
The agent may adapt a message on the way and may keep one to itself: the Orca agent forwards the
printer's messages unchanged and keeps the Cloud relay's refusals to itself, the Bambu agent converts its
printer's messages to OPCP, and the agents of Klipper printers write OPCP messages themselves
([Klipper printers](#klipper-printers)).

### Error catalogues

An error lookup first asks the device's owning printer agent. If that agent has no matching
message, the client looks in the catalogue for the vendor of the advertised model, then in the
Orca catalogue. A missing or unrecognized model skips the vendor step. The printer's owner and
vendor are independent: an OrcaSonar agent can own a device from another vendor.

The optional `IPrinterAgent::initialize_error_lookup()` and `lookup_error()` methods provide
per-device, per-language lookup. The default methods do no initialization and return no match.
An agent can return an empty message as a match to suppress an error, which must not fall through
to another catalogue. Printer-agent plugins can override the same methods.

`IPrinterAgent::allows_diagnostic_network(dev_id)` reports whether an agent's own diagnostic
sources may use the network; it defaults to true. The lookup policy applies stealth mode first,
then the owning agent's answer, so the Bambu agent narrows it to its network plug-in preference
(`installed_networking`) and other agents keep their sources while stealth mode is off. A device
whose owning agent is not cached fails closed, because no agent can vouch for its remote sources.
A denied network only removes downloads, remote images and help links: bundled and writable
catalogues and local images remain available. The policy never lets an agent widen the global
stealth-mode stop.

Bundled catalogues live under `resources/hms/<vendor>/`; downloaded data lives in the
corresponding writable data directory. Orca's fallback is under `resources/hms/orca/`. OPCP
catalogues use separate `dialog` and `hms` entries with exact hexadecimal keys; matching does not
interpret the bits in the error code. The Bambu agent owns its serial-prefix-specific files,
download behavior and error actions.

When an agent reports a connection, the device layer sends requests of its own through the same funnel:
a full status push and the firmware versions when the local-connect callback reports a LAN connection
up. The Bambu agent requests the printer's access code itself when its cloud connection comes up. The
Orca agent reports only the LAN event, so a printer it reaches through the Cloud receives none of these.

The typed `command_*` methods are the application-facing convenience layer. The six generic defaults
currently implemented by `IPrinterAgent` build a command and route it through the same message path:

| Method | Default operation |
| --- | --- |
| `command_xyz_abs()` | Send `G90` for absolute positioning |
| `command_auto_leveling()` | Send `G29` for bed leveling |
| `command_go_home()` | Use the supported homing operation or send `G28` |
| `command_set_bed()` | Use the supported bed control or send `M140` |
| `command_set_nozzle()` | Send `M104` for nozzle temperature |
| `command_axis_control()` | Send a relative move: `G91`/`G1` for an axis, `M83`/`G0` for the extruder |

These are compatibility defaults for common printer workflows, not a guarantee that every firmware
implements every command identically. An agent can override a method when its protocol needs another
operation. For example, a Klipper configuration may use `BED_MESH_CALIBRATE` instead of `G29`.

`command_go_home()`, `command_set_bed()` and `command_axis_control()` take a flag that says whether the
printer has a command of its own for the operation. No report tells the device layer that, so it passes
false, and an agent decides from its own knowledge; the Orca agent ignores the flags and follows the
printer's capability manifest. The device page sets a nozzle temperature with `print.set_nozzle_temp`, which
names the tool, and calls `command_set_nozzle()` nowhere.

The remaining common command methods default to `ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED` because their
existing behavior is vendor-specific or has no portable implementation:

- AMS RFID refresh;
- AMS calibration;
- AMS tray selection;
- camera start;
- printer-side auto nozzle mapping;
- AMS firmware switching;
- error-dialog proceed and next-time suppression.

The methods remain on the common interface so an agent that supports them can override them explicitly.
Only the Bambu agent implements printer-side auto nozzle mapping, AMS firmware switching, and the
error-dialog proceed and next-time suppression; the other agents refuse them. The four AMS and camera
commands above are exposed to Python plugins; these four Bambu-only methods are C++-only.

An agent refuses a request it cannot carry with one of two codes in the Orca range:
`ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED` (−7010) when it has no translation for the command, and
`ORCA_NETWORK_ERR_CAP_NOT_AVAILABLE` (−7020) when a translation exists but this printer lacks the
capability. The agents of Klipper printers report the second case in the command's reply instead
([Commands](#commands)). The device layer turns either code into a dialog that tells the user which of the
two it is, so no list of unsupported commands is kept outside the agents. Before building the commands that
load, unload, read or edit a filament slot, change the AMS settings, control the AMS, or stop drying
automatically, the device layer also asks the owning agent `supports_command(dev_id, command)` and refuses
locally with the same dialog. The Device tab asks the same before it shows *Emergency stop* and *Motors off*: the
Bambu agent has no translation for either, so a Bambu printer has neither button. Which typed
commands the Orca agent overrides, which requests it refuses and how it rewrites the rest is in
[The Orca printer agent](orca-printer-agent.md).

`sequence_id` remains part of the command contract because `DeviceManager` creates and tracks it as
the command ID. Device-layer commands draw it from one process-wide atomic counter,
`PrinterSequenceIds`, inside the 20000-29999 band that marks a reply as an answer to this app. The
counter wraps inside the band, so replies still count as the app's own however many commands a session
sends. It starts at a random point in the band at each launch, so a printer that remembers recent ids
does not take a new launch's commands for repeats. The Orca agent's connect requests keep their fixed
ids in the band.

The JSON commands the device layer sends are built in one place, `Utils/OPCPCommands`, with one
builder per wire message grouped by the message's top-level namespace. `MachineObject` and the
`DeviceCore` controls call the builders and keep their own gating and state updates; the builders hold
the field names and types, which are the contract every agent translates. A test pins the exact text
each command hands its agent, so moving a builder cannot change what a printer receives.

The *Storage* page attaches the selected device's provider's `IPrinterFileOperations` implementation
directly to `PrinterFileSystem` on connect and on a change of device or agent: the filesystem has one
`Attach` consumer for that interface, holds no `IPrinterAgent` reference, never casts the implementation
to an agent, and has no backend, connection or session layer between the two. It composes
`PrinterStorageCapabilities` and keeps `PrinterStorageActions` from the provider's
`file_capabilities()` and `storage_actions()` and the printer's command offers (`offers_command`) and
gates its UI and `StoredPrintWorkflow` on them: stored-print mode, print history, timelapse space,
model download (`files.read && allow_model_download`), writable directory and move capabilities, and
derived options for directories, printable-name restriction (`!allow_all_listed_models`) and the
placeholder asset. `MediaFilePanel::SwitchStorage` chooses the external default (selector `""`) or the
provider's opaque internal-storage selector from `storage_actions().internal_storage_selector`, caches
listings per file type and selector and passes the token through the storage-aware list overload; a
provider with an empty selector has no internal view, and the BBL provider supplies `"internal"`. Files
without a picture use the provider's `placeholder_asset`, falling back to a neutral placeholder when it
is empty or unavailable. Listing requests carry a generation and keep their type, storage and
directory, so a late reply from another listing is dropped. For an agent advertising
`list_is_snapshot`, one listing request supplies the whole snapshot and its truncated flag marks the
snapshot incomplete rather than triggering another page; other agents keep paged listings up to the
read cap. Deletion captures file identities before confirmation, validates the whole set against the
current view and attach generation before dispatch, cancels an active delete on quit or detach, and
removes only confirmed successes while retaining failed or unanswered entries. A connection preparation
failure reported through `on_failure` keeps its status text; its retry follows the `PrinterFileRetry`
ownership and preparation serialization described above, and only a listing failure classified as
`ERROR_PIPE` marks the connection failed and schedules a fresh preparation and listing after
reconnect. Downloads use a local
basename derived from the printer's file name, with unsafe or overlong names replaced by a hashed
`download_<hash>` name. Each transfer writes to an exclusive unique `.part` file in the destination
directory, rejects a chunk at an unexpected offset, checks write and close results and exact listed
size, records the computed MD5 after success, and publishes by atomically replacing the destination
only after validation; a failed or cancelled transfer removes its temporary file and leaves an
existing destination in place. Local-file reuse checks size and, when one is recorded, the checksum.
Which session carries the file requests is the agent's choice: `OrcaPrinterAgent` sends the OPCP
`files` commands on its LAN or Cloud session, `BBLPrinterAgent` uses its private Bambu file session,
and Python printer agents implement the same contract through the storage hooks described under
[Python printer agents](#python-printer-agents).

A build with the `ORCA_PRINTER_COMM_LOG` option, which is on by default, records what every agent
exchanges with printers and clouds; see [Printer communication capture](printer-comm-log.md).

## Klipper printers

The Moonraker agent reaches a Klipper printer through Moonraker, over HTTP and a websocket. The Creality,
Snapmaker and Qidi agents derive from it. Creality and Qidi add their own way to read the filament and to
start a print, Snapmaker its camera.

A Klipper printer does not speak OPCP, so `MoonrakerOpcp` translates: Klipper's state into OPCP messages,
and OPCP's commands into G-code or Moonraker calls. It is a set of plain functions over one struct,
`PrinterState`, and has no network, lock, wx or `MachineObject`, so that it can be tested without a
printer. The agent fills that struct and sends what the functions return. The printer's state reaches the
device layer only in an OPCP message; discovery and the connect callbacks tell it of the printer and the
connection.

### Reports

`PrinterState` holds the Klipper objects as last reported, the printer's object list and configuration,
the slots of the last filament read, and what other requests told: storage, webcam, thumbnail, model and
Moonraker's version. The agent subscribes to the objects over the websocket, and reads the object list and
the configuration again before each subscription, since a restart of Klipper can change both.

A report is the capability manifest, when it differs from the last one sent, and then a full
`print.push_status`. The manifest comes unasked, and first because the status depends on it. A stream
update, a filament read and a heartbeat only ask for a report. It is built on the main thread at the moment
it is delivered, from the state of that moment, so an older report never follows a newer one. An agent
without a queue function for the main thread builds it on the calling thread. A connection to another
printer, a disconnect and the end of the agent invalidate the reports still queued.

- **Tools** are numbered from 0 without gaps, in the order of Klipper's extruder numbers, so `extruder4` can
  be tool 1. Commands and filament lanes are matched through Klipper's own names and numbers. OPCP's status
  holds 15 tools, so a printer with more reports tool 0 alone, and only the topology lists them all.
- **Errors** have one `print_error` code each: a cancelled print, a failed print, a Klipper that is shut down
  or has a configuration error, and one that Moonraker cannot reach. Klipper's text is the `message`; a
  cancel and a Klipper that cannot be reached have none. An error the user dismissed is reported as 0 until
  it changes.
- **While Klipper is away** the last readings stay. While it starts they are replaced by what it tells,
  except by a temperature of 0 °C, which it reports until it has measured one. `homed_axes` is empty in both
  cases, and with a configuration error. A Klipper that is shut down still tells its axes, and they are
  reported as it tells them.
- **A Klipper that goes away** is most often restarting. So a printer whose state is known is reported as
  while Klipper starts: the job as last read and no error, also when Klipper was shut down before. That
  Klipper cannot be reached is reported at the fourth subscription Moonraker refuses in one connection,
  after about 8 s, and at the first when the printer's state was never read. It then stays until Klipper
  answers, also through a new connection.
- **Fans** are recognised by name, because Klipper lets the owner name them. The manifest offers the
  auxiliary and the chamber fan only when one is found, and never a fan that Klipper runs by itself.

### Filament

The slots come from the first source that has any: the Creality CFS or the Qidi Box on those agents, then
Moonraker's lane data (AFC, Happy Hare), Happy Hare's own object, Klipper's object for a CFS, and
`print_task_config`, which tells of one spool per tool. Lane data with no filament loaded gives way to
either object after it when that reports filament, and is used when neither does. The Qidi agent asks only
for its Box. Every report carries the slots whole, as `ams` and `vir_slot` with a spool holder for each
reported tool. An empty slot has OPCP's empty form. A holder whose spool the printer does not name
has its `id` alone, which leaves its contents unknown and still lets a print be mapped to it. A box is named
after its source, and the topology in the manifest says which tools it feeds.

`FilamentSyncMode` says who starts a read:

- **Subscription**, with `use_printer_agents` on: the status stream reads the filament in the background when
  it connects and then about every 10 s. The slots are matched to presets and stored on the main thread,
  which owns the presets, and a report follows.
- **Pull**, with the setting off, and always on the Creality agent: the app calls `fetch_filament_info()`
  and reads the device right after it returns, when a report through the message callback would not have
  arrived. So before it returns, the agent hands its messages straight to `MachineObject::parse_json()`:
  the version when the device has none, the manifest and the status. An ordinary report follows, so that an
  older one still queued does not have the last word.

A pull reads the filament, then the printer's status when the agent has none yet, and then hands its
messages over. It does so whenever the printer answered any of its requests, be it with an error, or its
filament was found: stock Creality firmware takes uploads and starts prints on its own ports and may not
offer Moonraker's status, while the print and send dialogs wait for a report. When nothing answered,
nothing is handed over, because any message marks the printer connected.

The manifest is also handed over directly before a printer is reported connected, so that the dialogs a
connection opens know its model and tools.

### Commands

`MoonrakerOpcp::command()` decides what a request does, from one table that `supports_command()` answers
from as well, whatever the connected printer has. A command outside the table returns
`ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED`. One in the table that this printer cannot carry out, such as a fan it
lacks or extruding during a print, is answered with `result` −19 and a reason, and nothing is sent to the
printer.

The reply to a command that is sent waits for Moonraker's answer and carries Klipper's own text when it
refuses. A command that went out whole but got no answer counts as accepted, since the printer may have run
it. Pause, resume and stop go out one at a time, in order, to the printer they were given for, also after a
disconnect or a switch to another printer. When the agent ends, those that still wait are not sent and are
answered as when the printer cannot be reached. The emergency stop does not wait for them.

A name the printer's owner chose goes into G-code only when it consists of letters, digits, `_`, `-` and `.`.

## Discovery

With the `use_printer_agents` app setting on, every registered printer agent that scans the LAN
discovers at the same time, whether or not it is the active agent, and each device it finds is recorded
under that agent.

With the setting off (the default) only the active agent discovers. The Orca agent scans in the
background once one of its printers is configured, and otherwise from when the printer picker is first
opened; any other active agent always discovers. When another agent goes live, the old one's scan is left
running with its events dropped, and it reports again once it is live again, since stopping a scan can
wait on the agent's thread. Every agent is still created up front, as described below, but no other
agent is started for discovery, and the `disabled_discovery_agents` setting does not apply and is not
shown in Preferences.
`GUI_App::refresh_discovery_agents()` picks the mode, and turning the setting on or off applies it at
once. The rest of this section describes the setting on.

`IPrinterAgent::discovers_on_lan()` says whether `start_discovery()` really scans. It defaults to
false. The Orca agent returns true. The Bambu agent returns true only while the network plug-in is
loaded, because its discovery runs inside the plug-in. The Moonraker family does not scan: it reports
the host the user configured in the preset. A Python agent opts in by overriding `discovers_on_lan()`;
without it, the agent discovers only while it is the active agent.

Every registered printer agent exists up front. `NetworkAgentFactory::create_printer_agents()` creates
the built-in ones when `GUI_App::on_init_network()` builds networking, and hands each cached built-in
agent the rebuilt cloud agent when networking is rebuilt; a Python agent is put in the cache when its plugin
registers it, since its capability object is the agent. `NetworkAgentFactory::get_discovery_candidates()`
only reads that cache, so an agent that scans discovers without a preset having selected it, and
`discovers_on_lan()` is the only thing that says whether it scans. Creating the agents is cheap: the
built-in constructors do no I/O and start no threads.

The cache also records which agents `create_printer_agent_by_id()` handed out to be selected. Only those
are disconnected when the cache lets an agent go, at shutdown or when a Python plugin is reloaded or
unloaded, since the others never connected.

`NetworkAgent::sync_discovery()` takes those agents (from the factory's cache, so the active agent and
the discovering agent are the same object) and makes the discovering set: each agent
that scans and is not disabled, plus the active agent when it does not scan, so it reports its
configured host. A scanning active agent that is disabled joins only while a printer picker asks for
devices (`set_live_discovery_requested()`). Agents that join are started, agents that leave are
stopped, and the others are left running, so an agent switch never stops or re-registers another
agent's discovery. `GUI_App::refresh_discovery_agents()` calls it at startup, after an agent switch,
after the network plug-in is reloaded, and when a Python printer agent is registered or deregistered.

Each discovering agent has its own SSDP callback, which carries the agent's id, and its own session
token. A callback only queues work onto the UI thread while its session is alive, and the queued work
checks the session again, so nothing from an agent fires after it was stopped, replaced, deregistered
or its `NetworkAgent` destroyed. Shutdown stops every discovering agent except the Bambu agent, whose
plug-in scan is stopped only on Windows. Nothing clears the listener at shutdown (only a network
plug-in reload does); an event that still arrives is dropped because the listener checks
`GUI_App::is_closing()`, and every session expires when the `NetworkAgent` is destroyed.

The `disabled_discovery_agents` app setting turns a scanning agent's background discovery off. It holds
agent ids joined by `;` and is empty by default, so every scanning agent discovers. It does not affect
an active agent that only reports its configured host. While printer agents are on, Preferences shows it
on the Online tab under Printer discovery as one checkbox per agent whose `discovers_on_lan()` is true,
checked while it discovers: the Orca agent, the Bambu agent while its network plug-in is loaded, and any
Python agent that opts in. An open printer picker asks for devices regardless: while it is open, the active agent
discovers even when its background discovery is turned off.

`DeviceManager::on_machine_alive()` receives the id of the agent that found the device and uses it
instead of the active agent. A discovery does not take over a device that another agent owns: one saved
in the app config, one in that agent's cloud list, or one in the local list. The active agent is the
exception for two of them. It takes over a local record another agent only found, one that is not
connected and not saved under that agent, so arrival order does not decide which agent owns a printer
they both find. It also takes over a cloud record, which is owned by whichever agent was active when the
list was fetched, and nothing fetches the list again on an agent switch. A refused discovery is logged
once per device and agent, then ignored. With `use_printer_agents` on, a device with no owner counts as
the preset's agent's (`DeviceManager::printer_owner_agent_id()`), so only that agent's discovery takes it
over and records itself as the owner in memory; a device saved without an owner is not saved again by a
discovery, which would save the guessed owner and the announced name, and is saved only by a successful
connect. With it off, any finder takes it and the record is saved. Changing the owner is deliberate
and goes through `DeviceManager::insert_local_device()`, called for the agent the user selected.
`clear_other_devices()` keeps the devices the other agents discovered across an agent switch. It removes
the devices with no owner unless the setting is on, which lists them under the preset's agent.

The printer picker lists every agent's printers: the active agent's first, then each other agent's in
registration order. Only the active agent's printers can be selected; the others carry a hint to select
a matching preset. A discovered LAN printer is listed among the other devices, locked, until the user
enters its access code, and among the user's own devices afterwards. A discovered device is listed only
while its `bind_state` is `free`. A LAN printer of the user's own is listed while offline too and can be
removed: removal erases its saved record and hides it from both lists until the user binds it again or a
discovery finds it anew. A printer removed while its preset still names its `print_host` is not recreated
by that preset in the same session.

### The discovery record

An agent reports each printer it finds as one JSON object. Built-in and Python agents use the same
record:

```json
{"dev_id":"printer-0a1b2c3d4e","dev_name":"Workshop Q1 Pro","dev_ip":"192.0.2.10:8280","dev_type":"Qidi-Q1Pro","dev_signal":"0","connect_type":"lan","bind_state":"free","connection_name":"printer-0a1b2c3d4e"}
```

| Field | Required | Meaning |
| --- | --- | --- |
| `dev_id` | yes | Device id, the key of the device record |
| `dev_name` | yes | Display name |
| `dev_ip` | yes | Address the agent connects to |
| `dev_type` | yes | Reported model; empty makes no model claim ([Printer model identity](#printer-model-identity)) |
| `dev_signal` | yes | Wi-Fi signal text |
| `connect_type` | yes | `lan` marks a LAN printer; `farm` is read as `lan` with `bind_state` `free` |
| `bind_state` | yes | `free` lets the printer be listed |
| `sec_link`, `ssdp_version` | no | Binding details, stored with the device |
| `connection_name` | no | When present, a known device's address follows the report only while its stored connection name is empty or the same |

A record that lacks a required field, or carries a non-string value in one, is dropped without a
message. A report refreshes the device with the same `dev_id`: its name, address and connection details
and, when `dev_type` is not empty, its model. A device that stops answering stays listed for the rest of
the session.

### Adding a printer by address

The add-by-address dialog reaches a printer that discovery cannot. It asks the active agent to probe the
address (`bind_detect`), refuses a printer that reports `bind_state` `occupied` or `connect_type`
`cloud`, then inserts the device through `insert_local_device()` for the active agent with the address
as typed and the entered access code, and selects it. A model the probe reported counts as advertised.
On macOS a Bambu printer is not probed: the dialog opens its manual form, whose serial number and model
the user types and which never count as advertised.

## Device ownership and stale responses

Printer-agent ownership is represented by `printer_agent_id` on device records and `MachineObject`
instances. The finding agent's ID is attached when a device is discovered and the active agent's ID when
one is returned by a cloud list. `insert_local_device()` sets the owner its caller passes, else the
active agent's ID; with the setting on, the caller passes the preset's agent for the preset's host or a
printer added by IP address. With the setting on, a device with no owner is saved under the agent it
connects through once that connect succeeds. Local-machine configuration also persists the agent ID so a
saved LAN device is not silently reused by an unrelated agent.

`DeviceManager` keeps two lists: the cloud list, filled from the cloud provider's printer list, and the
local list, filled by discovery and by adding a printer by address. The user's devices in the picker
merge them by device id: cloud entries whose connection type is not `lan`, and local LAN entries that
have an access code and are `free`. A local entry is hidden when a cloud entry has the same id. A
printer that is reachable both ways under two ids therefore appears twice, and the entry the user
selects decides the path ([Message and command flow](#message-and-command-flow)).

Cloud printer-list responses carry three pieces of request context added by `NetworkAgent`:

```text
provider   cloud provider used for the request
agent_id   active printer agent when the request was made
generation machine-list generation when the request was made
```

`DeviceManager` accepts the response only when those values still match the current provider, active
agent, and generation. This prevents a slow response from the previous preset or provider from
repopulating the current device list.

The provider mapping is currently selected by `GUI_App`: the Bambu agent maps to the Bambu cloud
provider and other agents map to the Orca cloud provider. The generation check protects that existing
selection from races; it does not make cloud-provider ownership intrinsic to an agent. Cloud-printer
ownership and the broader Orca cloud services are therefore still separate architectural concerns.

## Printer model identity

Model identity is separate from printer-agent ownership. `MachineObject::printer_type` can contain a
saved or preset-derived value, but `printer_model_advertised` marks whether the model was actually
reported by the printer. Saved and manually supplied values are not proof of the connected model.
Agents must provide a printer-reported model in binding and discovery responses, or leave it empty;
Moonraker also accepts a model reported by `/server/info`, which its capability manifest then names.

`DevPrinterConfigUtil` resolves reported IDs and names using installed vendor models and legacy
protocol aliases to obtain a canonical model ID; ambiguous aliases are not resolved. An empty report
makes no new model claim, while a nonempty unrecognized report leaves the model unknown. Compatibility
checks compare the canonical ID with the selected preset's model ID, while retaining the existing
compatible-machine and upgrade-kit rules; an installed upgrade kit changes the shown model used for
comparison, not the advertised identity. With `use_printer_agents` off, a missing or unrecognized model
is optional: the user is warned, but model compatibility does not block printing. With it on, Print and
Send to such a printer are blocked when its agent differs from the preset's (see
[Printing and sending to another agent's printer](#printing-and-sending-to-another-agents-printer)).

A capability manifest that names no model makes no claim either, unless the agent answers
`supports_feature(dev_id, "printer_identity")` with true. That says the agent has read the printer's own
description, so the printer has no model to report, and `MachineObject::apply_capability_manifest()` clears
the model, its advertised mark and the reported id. The agents of Klipper printers answer true for the
connected printer once they have read `/server/info`: most Klipper printers name no model there, and the one
taken from the preset must not pass for theirs. Every other built-in agent answers false.

The agents resolve a reported model against the installed vendors and leave `printer_type` empty when
none knows it, so `MachineObject::reported_printer_model` keeps the id as the printer reported it; such a
printer counts as an unknown model, not an unidentified one. It is cleared whenever the model stops
counting as advertised (a model taken from a preset, the Bambu C11 fallback, such a manifest without a
model, or a change of owning agent), so a stale report never offers a switch.

With `use_printer_agents` off, model sync does not choose a printer or nozzle preset for an unknown
model. With it on, a sync started by hand can switch to, or install, the printer's own preset and
switch the nozzle variant (see [Syncing from an incompatible printer](#syncing-from-an-incompatible-printer)).

When the connected printer reports a usable model that is not a mismatch with the selected preset,
the sidebar syncs the installed nozzles. It maps each reported toolhead diameter onto the logical
extruder that drives it through the effective `physical_extruder_map`. A one- or two-tool printer
keeps the existing diameter controls: a shared diameter may select the matching printer preset and
mixed diameters update the edited preset. A printer with more than two tools writes each reported
diameter directly to the edited preset. A diameter the printer does not report, or one that is not
a finite positive number, leaves every diameter in the preset unchanged; for one or two tools, a
reported diameter that is not one of the printer's variants is skipped as well. Every diameter
switch, from a printer of the preset's model or one the user consented to sync from, takes the same
path: a switch cancelled at the unsaved-changes dialog puts the diameter controls back, and a change
of print target during it stops the sync (a sync started by hand says so). Unless the user
consented to a sync from another model, a model mismatch or a missing model leaves the diameters and
the selected preset untouched; AMS and filament synchronization still run.

Device lists name a printer after its model, taken from the built-in printer data or the installed
vendor profiles, and show "Unknown" for a printer without a recognized model. Model-dependent device
features come from the built-in printer data under `resources/printers/`, looked up by the canonical ID;
one of them is the printer series, which decides what the calibration wizard offers. A model that data
does not list falls into the P1P series, for which the wizard offers no automatic calibration.

## Python printer agents

`PrinterAgentPluginCapability` implements `IPrinterAgent` directly. The live capability object is
registered with `NetworkAgentFactory` and handed out as the printer agent when its agent ID is selected.
The plugin receives the selected `ICloudServiceAgent` through `set_cloud_agent()` just like a built-in
printer agent.

When a plugin starts to unload, its capability is marked as unloading before its calls are drained and
its module is released. From then on every `IPrinterAgent` method of the capability answers with the
value of a missing agent instead of calling into Python, so the host can keep holding the agent, as a
deferred deregistration or a discovery refresh does. The guard has two separate limits. A synchronous
call already inside Python when the mark is set is waited for only 2 s before the module is released,
unless the capability has an active Script invocation or active printer-agent file work; those keep the
drain open without a deadline until their workers and capability references settle. Disabled
capabilities that still have active file work receive `on_cancelled()` and their file jobs are cancelled
so that drain can finish. And when the unload runs on a worker thread, the deregistration is deferred to
the UI thread and runs after the mark, so the plugin never receives the `disconnect_printer()` or
`start_discovery(False)` that deregistration sends; a plugin must not rely on them to release its
connections or threads.

Python plugins must implement the core communication and lifecycle methods required by the interface,
including agent metadata, printer connection, discovery callbacks, and the two message-send methods.
Methods that are meaningful only to a particular printer are optional overrides where the C++ base
class provides a default.

The ten `command_*` methods exposed to plugins are available in the Python binding and in the trampoline.
Their override status is intentionally optional:

- the six generic commands use the C++ default when Python does not override them;
- the four vendor-specific commands return `NOT_SUPPORTED` unless Python supplies an implementation;
- a Python implementation can replace either behavior for its own protocol.

The Python camera binding exposes HTTP, HTTPS, RTSP, and HTTP-snapshot modes. WebRTC remains a
built-in C++ camera mode, but is not exposed as a Python mode because the current Python capability
does not provide the corresponding cloud connection contract.

### Printer storage hooks

`supports_feature(dev_id, feature)` reports per-device feature support. The default is `False`. The
host calls it on the caller/UI thread when the Storage view refreshes, so an override must answer
from memory without network I/O, blocking or locks. An override that raises is logged and answered
`False`. The `printer_files` feature does not select a file route: the Storage tab attaches every
device's `IPrinterFileOperations` implementation directly. `file_capabilities()` reports which file
hooks the plugin implements, with directory navigation offered when `files_list` is present; the
hook mask is read from the plugin once after load. `storage_actions()` offers stored-file printing
(`StoredPrintMode::StoredPath`) through the neutral `start_stored_print()` request, which the base
`IPrinterAgent` bridge translates to the required `start_sdcard_print()` hook; it allows model downloads
only when the plugin implements the `files_read` hook, enables print history and timelapse storage when
the plugin reports `printer_files` (since the plugin API has no separate storage-action overrides), and
leaves the all-listed-models policy false with empty selector and placeholder. Batch operations are inherited as unsupported, so the filesystem
uses its sequential per-file fallback for a plugin capability. The Python hooks address files by path
and expose neither `PrinterFileIdentifierKind` nor the storage selector: the plugin capability
inherits the path-only identifier overloads, the selector-ignoring list overload and the default
unsupported model-archive fetch. Its `PrinterFileMetadata` DTO carries `estimated_time`,
`filament_total`, `filament_weight` and `plates`; the provider-native `title`, `thumbnail` and
`plate_thumbnails` fields are not exposed to Python. The file and transport hooks are optional; the
plugin interface keeps its existing mandatory methods and introduces no new mandatory overrides.

A Python printer agent may implement the optional synchronous file hooks on
`orca.printer_agent.PrinterAgentBase`:

- `files_list(dev_id, root, path, offset)` returns `(result, entries, truncated)`; `root` is
  `PrinterFileRoot.GCodes` or `Timelapse`, and entries are `PrinterFileEntry(path, size, modified,
  is_dir)` with a computed read-only `name` basename.
- `files_thumbnail(dev_id, root, path)` returns `(result, bytes)`; empty bytes mean the file has no
  picture.
- `files_read(dev_id, root, path, offset, length)` returns `(result, bytes)` for the next range.
- `files_delete(dev_id, root, path)` returns an int status.
- `files_metadata(dev_id, path)` returns `(result, PrinterFileMetadata | None)`, where
  `PrinterFileMetadata` carries `estimated_time`, `filament_total`, `filament_weight` and `plates`.
- `files_read_project(dev_id, rel_path)` returns `(result, bytes)`.
- `files_move(dev_id, path, to)`, `files_mkdir(dev_id, path)` and `files_rmdir(dev_id, path)` return
  `PrinterFileChange(answered, result, reason)`.

The Python DTO constructors and mutable properties use strict types: bool is not accepted as an
integer, paths and reasons must be strings (not bytes), boolean fields require bool, and a
`PrinterFileChange` whose `answered` is `False` cannot have `result == 0`. The hooks are optional;
the bound defaults return `-7010` unsupported (and `supports_feature` defaults to `False`). Batch
operations are not exposed to Python, so `PrinterFileSystem` uses its sequential per-file fallback
for a plugin capability. A plugin with no file hooks advertises empty file capabilities.

The hook return values are validated before reaching the host. Listing entries must be files or
directories of the requested directory, with safe relative paths and basenames, int32 timestamps
and sizes at most `INT64_MAX`. Mutation paths passed to `files_move`, `files_mkdir` and `files_rmdir`
are also checked as safe nonempty relative paths before the hook runs. Metadata rejects negative time
or filament, non-finite filament and plates that are not strictly ascending positive integers. Reads
split the listed size into ranges
of at most 2 MiB; a successful range must not be empty before the listed end and must not exceed
the requested length. For a listed size of 0 the host asks for one byte and accepts only an empty
success, so a file that grew after listing is reported as a stale listing. Nonzero-file growth is
left to the plugin's `files_read` implementation. Python exceptions map as `FileNotFoundError`
→ `-14`, `TimeoutError` → `-17`, `ConnectionError` → `-6020`, `NotImplementedError` → `-7010`,
`InterruptedError`/`CancelledError` → `-18`, and audit denial or other exceptions → `-1`; malformed
returns map to `-19`. An audited denial is cleared at each worker invocation boundary and fails
closed even if the plugin catches its own `PermissionError`.

The hooks are synchronous Python methods run on `PrinterAgentFileRuntime`'s single lazy serial
worker, not on the caller thread and not by `ScriptAsyncRuntime` or an asyncio loop. The queue is
FIFO and bounded to 32 accepted jobs. Each job holds a strong aliasing capability reference and a
`RefCounter`; no Python object crosses the queue. Non-read completions are handed to the captured
main-thread dispatcher, while read chunks and `done` run on the file worker. A job's terminal
completion is one-shot. Replacing or clearing a dispatcher advances its generation and claims
pending main completions as cancelled, rescheduling them through a valid mechanism; `reset()` also
invalidates all generations. Queued cancellation removes matching jobs from the execution queue,
releases their Python ownership immediately, and runs their native cancelled completion on the
worker. Unloading waits for active Python work and capability references; disabled capabilities with
active file work are still sent `on_cancelled()` and their jobs are cancelled before that wait. It does
not wait for queued jobs already removed from the FIFO. `PluginManager::shutdown()` drains the file
worker and its retired completions before interpreter finalization.

### Device panel capabilities

Agents can advertise `print.support_chamber_temp_display` alongside the numeric `print.chamber_temper`
to display the measured chamber temperature, independently of target-temperature control. The Device
panel also accepts the optional boolean `print.support_external_spool`. A value of false omits the
external spool from the AMS panel; it defaults to true for compatibility with existing agents.
As with other device capabilities, partial status updates retain the last reported value. Real AMS
slots remain available in either case.

An agent whose printer has a chamber heater can make the chamber temperature editable: while it reports the
boolean `print.support_chamber_temp_edit`, the range `print.support_chamber_temp_edit_range`
(`[min, max]`) and the target `print.ctt`, the Device tab sends
`{ "print": { "command": "set_ctt", "ctt_val": <target> } }`, where 0 turns the heater off even when `min`
is higher. The agent reports the boolean as false once the printer no longer has the heater.
`MoonrakerPrinterAgent` reads `min` from the heater's section of Klipper's configuration on connecting,
since Klipper refuses a lower target.

A Printer with heated filament boxes whose target temperature is set directly, such as the Qidi Box,
reports them in the OPCP status field `print.filament_box_heaters` as `{ "id", "temp", "target", "max" }`
objects, one per box, with integer values, and the Device tab sets a target with OPCP
`print.set_filament_box_temp`. The Device tab shows a temperature control for the first one below the
chamber's while it is reported; a target of 0 turns the heater off. `QidiPrinterAgent` reports only the
first Qidi Box.

An agent for a printer with several toolheads that are not a Bambu `DevExtderSystem`, such as a Klipper
toolchanger, can report them in the optional `print.toolheads` object, which `DevAgentToolheads` parses
separately from the Bambu extruder system:

- `list` is an array of `{ "id", "temp", "target" }` objects, one per toolhead, with integer values; at
  most `DevAgentToolheads::MAX_TOOLHEADS` are shown;
- `active` is the id of the active toolhead, defaulting to the first listed;
- `switch_state` is a `DevExtderSwitchState` value: 0 idle, 1 busy, 2 switching, 3 the last switch failed.

When toolheads are reported, the Device tab shows a toolhead selector and sends
`{ "print": { "command": "select_extruder", "extruder_index": <id> } }` when the user picks one. The
agent reports `switch_state` as switching while the change runs, then the new `active` toolhead, or
the failed state when the printer refuses the change. The Device tab treats the switch as ended when
`active` changes, switching stops, or the switch fails.

The H2-series TPU-left firmware check asks the owning agent through
`printer_supports_feature("firmware_support_print_tpu_left")`. The Bambu agent evaluates the printer
profile's `support_print_check_firmware_for_tpu_left` applicability together with the raw
`firmware_support_print_tpu_left` field or `fun2` bit 7, so the device layer needs no separate TPU
cache.

## Camera playback boundary

The camera stream mode describes how a stream is obtained; it does not by itself define ownership of
the wxWidgets view that renders it. `MediaPlayCtrl` selects and tears down the active backend, while
the wx parent owns the child window or renderer. This is important because a web view, native media
control, and frame-based/WebRTC renderer have different wx window-lifetime requirements.

The active agent's stream mode picks the backend. `http_snapshot` uses an embedded web view that polls
the URL for still images. `webrtc` uses `WebRtcMediaController`, which opens the camera on the device's
connection from the cloud provider and hands decoded frames to the frame renderer, `wxMediaCtrl3`. `http`, `https` and
`rtsp` give the frame renderer the agent's local camera URL. The renderer opens `http`, `https`, `rtsp`
and `rtsps` URLs with FFmpeg, and any other URL, such as the Bambu path's, with the Bambu streaming
library. FFmpeg reads an HTTP stream without read-ahead buffering, probes enough of it to see one whole
frame, and gives up after 5 s without data on connect or read, so a stalled stream fails and is retried;
RTSP runs over TCP. A stream whose first frame is narrower than 320 px counts as a failure.

The BBL agent's printers use a direct stream when their raw state advertises one and endpoint plans
otherwise. A validated `ipcam.stream_url` or `ipcam.streams` entry gives `get_camera_stream_mode()`
and `get_camera_url()` a direct HTTP, HTTPS, RTSP or snapshot stream. Without one, `MediaPlayCtrl`
asks `plan_endpoint()` for `PrinterEndpointUse::LiveView` or `VirtualCamera`, and `BBLPrinterTransport`
chooses the local or remote endpoint from its private `BblMediaTransport` snapshot, which is built
from the raw device state and the printer profile state with raw state overriding the profile. The
snapshot carries local and remote live-view and file transports, upload-tunnel, model-download and
internal-storage capabilities; it applies the raw `rtsp_url` override, accepts the legacy `tutk_agaro`
spelling and promotes Agora-capable remote transports. The transport builds the legacy local
`bambu:///` URLs, resolves remote URLs through the cloud provider's `get_camera_url()`, keeps the
existing `refresh_agora_url` callback, and returns the LAN-only, busy, disabled, address-required and
unsupported states as endpoint results. Local routing is chosen whenever LAN mode is on or no remote
transport exists; otherwise the remote endpoint is used. The private BBL file and upload sessions own
their tunnel lifetimes and use the transport for device snapshots, URLs and remote resolution.

`MediaPlayCtrl` derives virtual-camera streaming state from the live service URL: on target or mode
switches and before stopping it asks the active printer agent
`owns_virtual_camera_stream(dev_id, service_url)`. The BBL agent matches the exact `device` parameter of
its URL, so switching away from printer A to B and back still recognizes A's running service and its
stop control stops A, while a similarly prefixed device id never matches. Machine or mode switches,
stops and superseding starts invalidate pending virtual-camera endpoint resolutions. Direct URL and
WebRTC camera paths are unchanged, and the GUI never parses vendor URL parameters.

Cloud URL and connection requests are routed through `NetworkAgent` to the cloud provider selected for
the device. Local URL requests are routed to the active printer agent. The distinction keeps cloud
account services device-scoped while preserving the current one-LAN-agent/one-printer model.

### Upload and status transport

`SendToPrinter` asks the selected printer agent for an `IPrinterUploadSession` for a single-file
upload to the selected storage. `IPrinterUploadSession` has `prepare(context, path, filename)`,
`upload(progress, done)`, `cancel()` and an optional `discover_storages(context, done)` whose default
reports unsupported. Discovery returns a `PrinterUploadStorageList` of typed destinations:
`PrinterUploadStorage` pairs the provider's opaque token `id` with a `PrinterUploadStorageKind` of
`Primary`, `Internal` or `Removable`. `Primary` classifies tokens whose storage kind is not fixed by
name and follows the printer's live canonical `print_medium`; it does not imply the provider's
default selection. `Internal` and `Removable` name fixed internal or removable storage; callers treat
`id` as opaque and pass the selected `id` back as `PrinterTransportContext::upload_storage`. An empty
selection lets the provider choose its default; the BBL session selects the first discovered ID. A
token that names no fixed storage kind is classified `Primary` and resolves against the live
canonical medium. A provider that has no upload session or dispatchable discovery, and an upload that
names a directory, use the ordinary `SendJob` path. A failed discovery follows the provider's
`PrinterUploadStorageList::failure_action`: `Stop` blocks the send and reports the initialization
failure, while `UseSendJob` permits the ordinary `SendJob` path only when the printer has usable
SendJob storage (a normal card, or an abnormal one with the abnormal-storage opt-in), and without
usable storage reports no storage. The BBL session reports `UseSendJob` for non-cancelled LAN discovery
failures and `Stop` for remote failures and cancellation, using the device snapshot captured with the
request. Once the dialog has selected an explicit storage destination, the session must remain current
and prepare that destination: a stale session or target, a destination the printer no longer offers or
that is unavailable, or `prepare()` returning false aborts through `abort_sending_to_prepare()`,
cancelling the worker and upload session and returning the dialog to preparation with the error; it
never falls back to `SendJob` after an explicit selection. An empty frozen selection never substitutes
another destination. The provider owns storage discovery and validates the selected token: the BBL
session asks the printer for its upload destinations over the file-transfer tunnel (local first, with
a remote Tutk fallback when the printer is not in LAN-only mode), caches the discovered list, supplies
the first discovered ID when the selection is empty (or its fallback when discovery is empty), and
rejects an explicit destination unknown only when the discovered list is non-empty. The provider also
owns tunnel setup and teardown,
fallback choice, job state, command type, response parsing, error mapping, timeouts and cancellation.
Its local upload URL uses the legacy `bambu:///local/<ip>?port=6000` punctuation, with no dot or
slash before `?port=6000`; local live-view and file-browser URLs use
`bambu:///local/<ip>.?port=6000`, with a dot before `?port=6000`. `SendToPrinter` owns the dialog: it
populates the storage selection from the discovered list and derives each destination's availability
from its typed kind and canonical device storage state rather than the token text. It keeps the
previous destination while it remains offered and available, otherwise selects the first available
destination, and leaves the selection empty when none is available; unavailable destinations are
disabled in the selection. An upload never targets a destination the printer did not offer or that is
unavailable. An `Internal`
destination is available with the manifest internal-storage print capability, internal
`print_medium`, or when `print_medium` is empty/`unknown` and the canonical root state is normal or
abnormal (not no-card or read-only). A `Removable` destination is disabled when `removable_state` is
absent, read-only or unknown, or when the canonical root state is no-card or read-only, and abnormal
media requires the abnormal-storage opt-in; `removable_state` of `ready` (or `error`, which also marks
it abnormal) reports removable media present even when `print_medium` is `internal`, while without
`removable_state` the canonical root state stands in only when `print_medium` is not `internal`. A
`Primary` destination is evaluated by the same rules after resolving its kind against the live
canonical `print_medium`. Each
destination's availability is evaluated on its own, so internal and removable destinations do not
affect one another's availability. Before export the dialog freezes the selected destination together
with the target device, owning agent, connection generation and upload epoch; after export it
reacquires the live printer, checks that binding and target, and checks the frozen destination's
availability again before preparing and before starting the upload. A missing or stale session aborts
through `abort_sending_to_prepare()` or `SendUploadStart::AbortedTargetChanged`; a non-empty frozen
destination that is no longer offered or usable aborts through `AbortedStorageUnavailable`;
`prepare()` returning false aborts through `AbortedPrepareFailed`; none of them falls back to `SendJob`
after an explicit selection. The dialog supplies `upload_storage` and `upload_progress`, and binds the
session and its callbacks to the target device, owning agent and
`MachineObject::connection_generation()` (advanced on a new status session, a device reset and an
online-state change). Storage discovery, progress and completion callbacks are marshalled to the GUI
thread and ignored unless the epoch, device id, agent identity and connection generation still match
and the target is still the selected machine served by the live agent. When the dialog is preparing, a
status refresh with a changed target cancels the session and resets the selection; while sending, a
target change or reconnect cancels the worker and upload session, reports the reconnect message, and
returns the dialog to preparation instead of continuing with the stale session.
`cancel_upload_session()` increments the upload epoch, cancels and resets the session, clears the
bound device, agent, generation, discovery state, failure action, message and discovered destinations,
and resets the storage controls; it runs on target change, reset, dialog close, completion and abort.
The BBL upload session retires tunnel and job handles instead of destroying them inside
plug-in callbacks, releasing them through the caller's main queue when one is set once active callback
wrappers drain; plug-in unload cancels active upload and discovery operations, rejects stale native
upload probes, drains active native probe calls and performs a final synchronous handle drain after the
plug-in agent stops. `PrintJob` captures the GUI-thread print target snapshot from
`MachineObject::make_print_target()` with `set_print_target()`: device, owning agent instance and
identity, connection generation and the `internal_print_enabled` decision from
`is_support_internal_storage_print` and `IPrinterAgent::allows_internal_storage_print()`. Before
dispatch it revalidates that the snapshot still names the selected live device, owning agent and
generation, aborts when the target changed, and asks that captured owner for
`make_internal_upload_probe(context)`. Probe preparation is gated to eligible normal LAN
prints (`connection_type` `lan`, `print_type` `from_normal`) whose snapshot matches the device and
owning agent and whose agent `requires_upload_check()`; the probe is prepared on the GUI thread without
network I/O, capturing immutable endpoint data rather than GUI objects, and the worker invokes the
returned callable at most once through `std::exchange`. Eligibility and probe success stay separate:
`make_print_job_print_params()` value-initializes parameters and the captured owner's
`apply_internal_storage_print()` sets the native flag; the captured boolean is carried into the real
job's parameters before every dispatch path (LAN, cloud, record and stored-file), while the
access-code verification upload runs with the flag false; the internal-storage preference is not reread
on a worker. The BBL agent's adapter sets `PrintParams::try_emmc_print` and its eligibility follows the
literal `disable_emmc_print` truth table; the Legacy native ABI has no flag and dispatch to it omits
it, while the 02.03.00 and current ABIs keep the flag and the Python `PrintParams.try_emmc_print`
property keeps its binding.
The LAN upload pre-flight `finish_lan_upload_preflight(alternate_ok, ftp_result, on_fail)` passes when
`alternate_ok` is true or the FTP result is 0, invokes the optional failure callback once only when
both fail, and is safe with a null callback. A probe whose agent expired or whose plug-in is unloading
is rejected. Status-tunnel display asks the live agent `uses_status_tunnel()`: the
BBL agent records per-cloud tunnel use in its connection callback state from the `tunnel/<dev>`
connection topic, clears or resets it when a cloud device is selected, unsubscribed or disconnected,
and returns the selected Cloud device's recorded value when one is known, otherwise the last recorded
value. `GUI_App` logs that answer at connection and `StatusPanel` queries it for the
Local/Tunnel/Cloud display.

## Compatibility constraints

The printer-agent boundary intentionally preserves several existing application contracts:

- OPCP is the shared representation of commands and reports, and only the agents know another one;
- existing network status codes are reused, with Orca-specific unsupported/capability errors added
  in the Orca-reserved range;
- `MachineObject` remains the shared device-state model, holding canonical status and camera fields
  and building a generic `PrinterTransportContext` for transport decisions;
- preset and local-machine data retain compatibility with the existing agent-selection behavior;
- Python plugins use the existing capability and pybind11 registration system and the same
  `IPrinterFileOperations` bridge, with no new mandatory overrides;
- `PrintParams` and its native internal-storage flag keep their existing layout for the 02.03.00 and
  current network ABIs and existing plug-in bindings; the Legacy layout has no internal-storage flag
  and dispatch to it omits the flag. Generic callers reach the flag and preference only through the
  owning agent's `allows_internal_storage_print()` and `apply_internal_storage_print()` overrides on
  `IPrinterAgent`, not by naming the vendor field or config key, and no free global vendor adapters
  live in core;
- `PrinterUploadStorageList` reports typed opaque destinations (`PrinterUploadStorage{id, kind}`) and
  the provider's `failure_action` for failed discovery, while
  `PrinterTransportContext::upload_storage` remains an opaque token string so discovery, session
  preparation and plug-ins keep the same selection contract; `Primary` is a classification that
  resolves against the live canonical `print_medium` for unknown tokens, not a declaration of the
  provider's default selection; an explicit destination is never replaced after selection, and a
  failed explicit prepare never falls back to `SendJob`;
- agents implement only the storage and transport operations their printers support, since the
  optional file-connection, storage-action, endpoint-plan, upload-session, upload-storage discovery,
  upload-probe and status-tunnel hooks all have defaults;
- prepared upload probes capture immutable endpoint data and are invoked at most once; upload
  sessions and their callbacks stay bound to a device, agent identity and connection generation and
  are cancelled on target change or plug-in unload;
- vendor transport state stays inside the owning agent (`BBLPrinterTransport`,
  `BBLPrinterFileSession`, `BBLPrinterUploadSession` and the BBL connection callback state for
  Bambu); generic types live in `PrinterTransport.hpp` and `IPrinterUploadSession.hpp`.

The agent abstraction is therefore responsible for containing vendor differences, not for pretending
that all vendor protocols are identical. A printer that lacks a function says so in its capability manifest,
and the agent refuses the commands it cannot carry.

## Main implementation locations

- [`IPrinterAgent`](../../src/slic3r/Utils/IPrinterAgent.hpp) — printer-agent contract, storage actions,
  transport hooks and generic command defaults
- [`IPrinterFileOperations`](../../src/slic3r/Utils/IPrinterFileOperations.hpp) — typed file operations,
  identifier kinds, storage-aware paged and snapshot listing, metadata and model-archive fetch, neutral
  stored-print request, storage actions, file capabilities and file-connection lifecycle
- [`PrinterAgentErrors`](../../src/slic3r/Utils/PrinterAgentErrors.cpp) — shared network error codes,
  provider upload failure action and `classify_printer_file_error()`
- [`PrinterTransport.hpp`](../../src/slic3r/Utils/PrinterTransport.hpp) — generic transport context,
  endpoint plan/state/result types
- [`IPrinterUploadSession.hpp`](../../src/slic3r/Utils/IPrinterUploadSession.hpp) — single-file upload
  session and upload-storage discovery contract
- [`ICloudServiceAgent`](../../src/slic3r/Utils/ICloudServiceAgent.hpp) — cloud service and per-device
  cloud camera contract
- [`NetworkAgent`](../../src/slic3r/Utils/NetworkAgent.hpp) — façade and dispatch between active agents,
  including the full current `IPrinterFileOperations` surface and optional transport hooks
- [`NetworkAgentFactory`](../../src/slic3r/Utils/NetworkAgentFactory.hpp) — built-in and Python agent registry
- [`BBLPrinterAgent`](../../src/slic3r/Utils/BBLPrinterAgent.cpp),
  [`BBLPrinterTransport`](../../src/slic3r/Utils/BBLPrinterTransport.cpp),
  [`BBLPrinterFileSession`](../../src/slic3r/Utils/BBLPrinterFileSession.cpp) and
  [`BBLPrinterUploadSession`](../../src/slic3r/Utils/BBLPrinterUploadSession.cpp) — Bambu agent, its
  private transport/endpoint planning, file session and upload session (including upload-storage
  discovery and destination validation)
- [`MoonrakerPrinterAgent`](../../src/slic3r/Utils/MoonrakerPrinterAgent.cpp) — connection, status stream,
  filament reads and delivery for Klipper printers
- [`MoonrakerOpcp`](../../src/slic3r/Utils/MoonrakerOpcp.hpp) — Klipper's state as OPCP, and OPCP's commands
  for Klipper
- [`DeviceManager`](../../src/slic3r/GUI/DeviceCore/DevManager.cpp) — device ownership, filtering, and
  stale-response checks; [`MachineObject`](../../src/slic3r/GUI/DeviceManager.cpp) canonical device
  state and `make_transport_context()`
- [`PrinterFileSystem`](../../src/slic3r/GUI/Printer/PrinterFileSystem.cpp) — Storage tab filesystem,
  capability composition, storage-selected paged and snapshot listings with stale-reply filtering,
  connection lifecycle/retry, model-archive fetch, mutations and queues
- [`PrinterAgentPluginCapability`](../../src/slic3r/plugin/pluginTypes/printerAgent/PrinterAgentPluginCapability.cpp)
  — Python bindings, file capabilities/actions and file hook defaults
- [`PrinterAgentFileRuntime`](../../src/slic3r/plugin/pluginTypes/printerAgent/PrinterAgentFileRuntime.cpp)
  and [`PrinterAgentFileBridge`](../../src/slic3r/plugin/pluginTypes/printerAgent/PrinterAgentFileBridge.cpp)
  — native file worker and the `IPrinterFileOperations` bridge for Python file hooks
- [`MediaPlayCtrl`](../../src/slic3r/GUI/MediaPlayCtrl.cpp) — camera direct-stream/endpoint-plan selection
  and playback lifecycle
- [`wxMediaCtrl3`](../../src/slic3r/GUI/wxMediaCtrl3.cpp) — frame renderer; FFmpeg and Bambu stream playback
