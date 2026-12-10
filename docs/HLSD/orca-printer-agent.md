# The Orca printer agent

The Orca printer agent, `OrcaPrinterAgent` (agent id `orca`), is the printer agent that speaks the Orca
Printing Communication Protocol (OPCP) to a Printer: directly over the LAN, and through the OrcaCloud
relay when the user reaches the printer through their Cloud account. This document describes how it
behaves toward a Printer: what it sends and when, how it reads what comes back, the timers and limits it
works to, and where it departs from the specification.

Three documents divide the subject. OPCP, in the `docs/OPCP/` submodule, states what any Printer and any
client must do on the wire; this document links its rules instead of restating them. The printer-agent
framework (agent selection, the discovery shared by all agents, the device record, device ownership,
model identity, the device layer's send funnel, camera playback) is in
[Printer agents](printer-agent.md). The capture log that records the agent's traffic is in
[Printer communication capture](printer-comm-log.md).

The agent sits between the device layer (`MachineObject` and `DeviceManager`), which builds every command
and parses every report in the Bambu-shaped dialect, and the Printer. Most commands pass through
unchanged, because OPCP keeps the field names the device layer already uses; the agent rewrites a few
typed commands, refuses the ones a Printer has not advertised, and adds to inbound reports what the
device layer expects in another place ([Printer agents](printer-agent.md#message-and-command-flow)).

## Components

```text
           GUI (device page, print and send dialogs, Storage tab, camera view)
                                   |
             device layer: MachineObject / DeviceManager / DeviceCore
                 builds commands, parses reports, runs the liveness timers
                                   |
                            OrcaPrinterAgent
       discovery | LAN session | send path | capability cache | uploads | files.*
                 |                     |                             |
         OrcaMqttConnection     OrcaCloudServiceAgent       OrcaCloudSignalingChannel
         (LAN, one per printer)  sign-in, printer list,      WebRTC signaling for the
                 |               account relay session        Cloud camera
                 |               (an OrcaMqttConnection)              |
              Printer  <---------------- OrcaCloud ------------------+
```

- **`OrcaPrinterAgent`** runs SSDP discovery and the add-by-address probe, owns the LAN session, routes
  every request to the LAN or the Cloud session, keeps a per-device cache of the capability manifest,
  uploads G-code, carries the file-browser requests, and adapts inbound reports.
- **`OrcaMqttConnection`** is an MQTT 3.1.1 client over WebSocket (`ws://` or `wss://`), with its own
  worker thread, retry loop and keep-alive. The LAN session and the Cloud relay session are two
  instances that differ only in their configuration.
- **`OrcaCloudServiceAgent`** is the OrcaCloud cloud agent: sign-in, tokens, the printer list, the
  account's relay session and the Cloud print upload.
- **`OrcaCloudSignalingChannel`** and `WebRtcMediaController` play a printer's camera through the Cloud.

## Discovery

The agent always scans, whether or not it is the active agent; when the scan runs and how its results
are recorded is the framework's ([Discovery](printer-agent.md#discovery)). What follows is the Orca
agent's own search.

### The SSDP round

Each round opens a new UDP socket on an ephemeral port, sends one M-SEARCH for
`urn:schemas-upnp-org:device:Basic:1` with `MX: 2` to `239.255.255.250:1900` through the system's
default multicast interface, and reads answers on that socket for 3 s
([SSDP search](../OPCP/opcp/01-discovery.md#ssdp-search)). It never listens on port 1900, so it sees no
`NOTIFY`. A round that accepted a printer is followed by the next one 5 s later. Idle rounds back off: 5,
10, 20 and 40 s, then 60 s until a round accepts a printer again, so a network with no Printer sees a
search about once a minute rather than every 8 s.

A response is accepted when:

- its `USN` starts with `uuid:` and contains `::urn:schemas-upnp-org:device:basic:1`, compared without
  case;
- it has a `LOCATION`, whose port must be numeric (8280 when the URL has none);
- its `SERVER` header is absent, empty, or contains `orcasonar` in any case
  ([L-SLICER-06](#l-slicer-06)).

Headers are matched by name without case, on LF or CRLF lines, with values trimmed; the first occurrence
wins, an empty value counts as absent, and the status line is not checked.

For each accepted response the agent fetches the device description at the datagram's source address,
the `LOCATION` port and the `LOCATION` path, keeping the `LOCATION` scheme
([Device description](../OPCP/opcp/01-discovery.md#device-description-slicer--printer-http)). The host
in `LOCATION` is ignored because it is often an mDNS name the HTTP client cannot resolve. The fetch has a
4 s connect and 6 s total timeout, follows redirects, does not verify an `https://` certificate, ignores
`Content-Type`, and needs status 200. It runs inside the round, one response after another, so a slow
description delays the others, and responses still queued when the 3 s end are lost with the socket.
Only the first 4096 bytes of a datagram are read. A printer is recorded at most once per round.

The identity comes from the description alone: `UDN` with its `uuid:` prefix removed, `friendlyName`
and `modelNumber`, or the un-prefixed elements `device_id`, `device_name` and `model_id` when those are
missing. Values are trimmed; an empty device id rejects the printer.

### The record the agent reports

The agent reports each printer as the framework's discovery record
([The discovery record](printer-agent.md#the-discovery-record)) with these values:

| Field | Value |
| --- | --- |
| `dev_id`, `connection_name` | The device id |
| `dev_name` | The friendly name, or `orcasonar` when the printer gives none |
| `dev_type` | The model id, or `orcasonar` when the printer gives none |
| `dev_ip` | `<datagram source address>:<LOCATION port>` |
| `dev_signal`, `connect_type`, `bind_state`, `sec_link`, `ssdp_version` | `"0"`, `lan`, `free`, `secure`, `v1` |

`orcasonar` is a placeholder, not a model: it matches no installed vendor model, so a printer without a
model id has an unknown model and the print dialog only warns
([Printer model identity](printer-agent.md#printer-model-identity)). Because `dev_ip` carries the
`LOCATION` port and `connection_name` equals the device id, a later sighting moves a known printer to its
current address and port, and the LAN session dials that port ([L-SLICER-01](#l-slicer-01)).

### Adding a printer by address

The shared add-by-address dialog ([Adding a printer by address](printer-agent.md#adding-a-printer-by-address))
asks the agent to probe the address. The agent fetches `GET http://<host>:<port>/` in plain HTTP whatever
scheme was typed, on the typed port or 8280, with the same 4 s and 6 s timeouts, and takes the first
`device_id=`, `device_name=` and `model_id=` line values of the page
([Manual add by IP address](../OPCP/opcp/01-discovery.md#manual-add-by-ip-address)). An empty device id
fails with "Failed to connect to printer.". Name and model fall back to `orcasonar` as above.

The dialog stores the address as typed, so an `https://` address selects TLS for the session
([L-SLICER-08](#l-slicer-08)), and writes the address, its port and the CA file into the edited printer
preset's print-host settings. An empty access code is stored as "no code", and the session then connects
without a password. On macOS the dialog skips the probe ([L-SLICER-07](#l-slicer-07)).

## The LAN session

### Connecting

Selecting a LAN printer connects to it; the agent holds at most one LAN session, and connecting first
closes the previous one. The session URL is built from the stored address:

| Part | Value |
| --- | --- |
| Scheme | `wss://` when the stored address begins with `https`, otherwise `ws://` |
| Host | The stored address's host |
| Port | The stored address's port; without one, the printer preset's print-host port; without that, 8280 ([L-SLICER-01](#l-slicer-01)) |
| Path | `/mqtt` |

The WebSocket upgrade carries `User-Agent: OrcaSlicer` and `Sec-WebSocket-Protocol: mqtt`, and no
`Origin` or `Authorization`. A `101` that does not echo `mqtt` fails the attempt. The CONNECT is MQTT
3.1.1 with a clean session, no Will, keep-alive 60 s, user name `orcasonar`, and the access code as the
password, or no password when none is stored
([MQTT CONNECT](../OPCP/opcp/02-lan-connection.md#mqtt-connect)).

The client id is `orcaslicer-lan-<device id>-<suffix>`, where the suffix is eight hex digits drawn once
per process. Every reconnect from one process therefore reuses its id and takes over its own earlier
session on the Printer, while two OrcaSlicer processes do not collide.

A packet that declares more than 16 MiB closes the session, so a broken length cannot make the client
allocate without bound.

### Handshake

After a CONNACK with return code 0 the session subscribes to `device/<device id>/report`, one topic per
SUBSCRIBE, requesting QoS 1. Requests for that device wait until its SUBACK, so no reply goes out
before the client can receive it; a refused subscription drops them and refuses later requests until the
next session. A report topic longer than 96 bytes is never subscribed; requests are still published but
no report arrives. QoS 1 deliveries are acknowledged with PUBACK. Inbound, any PUBLISH on a `device/`
topic is taken, with the text between `device/` and the last `/` as the device id.

The agent then sends its three connect requests, with the same fixed ids on every session
([Handshake](../OPCP/opcp/02-lan-connection.md#handshake)):

```json
{"pushing":{"command":"pushall","sequence_id":"20002","version":1,"push_target":1}}
{"info":{"command":"get_version","sequence_id":"20003"}}
{"info":{"command":"get_capabilities","sequence_id":"20004"}}
```

When the agent reports the LAN connection up, the device layer adds a forced `pushing.pushall` and an
`info.get_version` of its own, with ids from the shared counter
([Message and command flow](printer-agent.md#message-and-command-flow)). A Printer therefore receives five
requests within milliseconds of the SUBACK, some of them repeats, on every session. The agent never sends
`pushing.start` at connect and never `system.get_access_code`.

### Timers and retries

| Timer | Value | Applies |
| --- | --- | --- |
| Attempt deadline | 10 s from the start of the TCP connect to the CONNACK, covering TLS and the upgrade | Every attempt |
| Retry | 1, 2, 4, 8 and 16 s, then every 30 s, no jitter; back to 1 s after a session that reached CONNACK. A print start that waits for the LAN session cuts the wait to 1 s after the last attempt | Failed attempts and dropped sessions |
| LAN session before a print start | Up to 30 s for the session to be connected again; the user sees *Waiting for the printer connection...* | After a LAN upload |
| CONNACK `4` or `5` | Retries stop | Any attempt |
| PINGREQ | Every 30 s from the CONNACK, whatever other traffic flows | Always |
| PINGRESP deadline | 30 s after an unanswered PINGREQ; the session is then closed and counts as lost | Always |
| Shown as disconnected | No message for 30 s; the session is kept and the next message restores it | Selected printer |
| `pushing.start` silence probe | After 20 s without a message, at most once per 15 s, until `support_mqtt_alive` is `true` | Selected printer, signed in; published on the LAN only |
| `pushing.pushall` until the first status | On every 5 s tick while no full snapshot has arrived | Selected printer, signed in |
| `pushing.pushall` keep-alive | Every 5 min | Selected printer, signed in |
| Gap between non-forced `pushing.pushall` | At least 3 s | Always |
| `files.*` reply | 10 s, then the request fails; no retry | Always |
| `info.get_version` re-request | 2 s after a reply with incomplete modules, up to 11 times per fresh request | Always |

Apart from the PINGRESP deadline, the session notices a dead link only through a socket event; it sets no
read timeout after the CONNACK. The probes and keep-alive requests run on the device layer's 5 s refresh
tick and only while the user is signed in to the printer's cloud provider; a Slicer whose user is not
signed in sends nothing after the connect sequence but PINGREQs, and only the Printer's own messages keep
it shown as connected. Every inbound message counts as a sign of life except a reply the agent keeps to
itself (a `files.*` reply, below), and `event.client.disconnected` shows the printer offline at once
([Keep-alive and liveness](../OPCP/opcp/02-lan-connection.md#keep-alive-and-liveness)).

### Losing and ending a session

A refusal with return code `4` or `5` ends the transport, on the first attempt or any later one. The
device page deselects the printer and tells the user: "Incorrect password" for `5`, which also clears the
stored access code, and a generic connect failure with the code for `4`
([CONNACK](../OPCP/opcp/02-lan-connection.md#connack)).

Any other failure is retried. While the first attempt fails the printer stays in its connecting state.
A session that drops is reported once, and the printer stays selected and shown offline while the
transport keeps retrying; each session it regains runs the whole handshake again. Keeping the printer
selected matters because a print job past its upload needs the session back to start the print.

Deselecting the printer or selecting another one sends an UNSUBSCRIBE when the session is up, waits at
most 1 s for queued requests to go out, and closes the TCP connection without an MQTT DISCONNECT or a
WebSocket close frame. The UNSUBSCRIBE often does not arrive.

### TLS

With a `wss://` session the agent sends the host as SNI, verifies the chain and the host name (an IP
address SAN when the host is an IP literal), and trusts the CA file of the printer preset when one is set,
otherwise the system store; the platform root store is added in both cases. A self-signed certificate
works only through the CA file. The native upload and the thumbnail fetch use `https://` with the same
trust when the session is TLS. How few configurations reach this path is in
[L-SLICER-08](#l-slicer-08); OPCP defines no LAN TLS ([TLS](../OPCP/opcp/02-lan-connection.md#tls)).

## Sending commands

### The send path

Every request, the device layer's and the agent's own, goes through one route. It names the request by
its namespace and `command`, refuses a command the Printer has not enabled
([Gating](#gating-and-lifetime)) with `ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED`, which the device layer shows
as a "not supported" dialog, removes `setting_id` from `print.ams_filament_setting`, and publishes at
QoS 0 on `device/<device id>/request`. A LAN request is refused when the live LAN session belongs to
another printer, so a command can never reach the wrong Printer; a Cloud request goes out on the
account's relay session.

`sequence_id`s come from the process-wide counter in the 20000–29999 band that starts at a random point
and wraps ([Message and command flow](printer-agent.md#message-and-command-flow)). The agent's
`print.gcode_file` and `files.*` requests draw from the same counter; only the three connect requests
keep fixed ids. The agent does not wait for replies to ordinary commands and retries none of them; it
follows their effect in the status reports
([Ordering and timeouts](../OPCP/opcp/03-message-envelope.md#ordering-and-timeouts)).

### Typed commands the agent overrides

| Method | What the Printer receives |
| --- | --- |
| `command_go_home()` | `print.back_to_center` when the status's `fun` bit 32 is set, which an OPCP Printer does not report; otherwise `print.gcode_line` `G28`, or `G28 X` while a job runs |
| `command_set_bed()` | `print.set_bed_temp` when the manifest lists it or before any manifest arrived; otherwise `print.gcode_line` `M140 S<t>` ([Command gating](../OPCP/opcp/04-status-reporting.md#command-gating)). The `fun` bit the device layer passes is ignored |
| `command_axis_control()` | `print.xyz_ctrl` with `axis`, `dir` and a positive `distance`, never `mode`. `dir` is the sign of the move, inverted for Y and Z only on the bed-slinger models of the built-in printer data |
| `command_ams_refresh_rfid()` | `print.ams_get_rfid` with the flat index `4 × ams_id + slot_id`; a negative slot is refused locally |
| `command_ams_select_tray()` | `print.ams_change_filament` with `target` alone; no control of the device page reaches it |
| `command_xyz_abs()`, `command_auto_leveling()` | `print.gcode_line` `G90` and `G29`; no control calls them |
| `command_ams_calibrate()`, `command_start_camera()` | Refused locally, never sent |

`command_set_nozzle()` keeps the framework default, `print.gcode_line` `M104 S<t>`; the device page calls
it only for a Bambu vendor preset with at most two tools, and otherwise sends `print.set_nozzle_temp`.

### What the agent sends and when

The table gives, for each OPCP command, whether OrcaSlicer sends it to an Orca printer and what makes it
do so. "Manifest" is the capability manifest's `capabilities.flags`, "status" is `push_status`; which
place each flag is read from is in [Capability flags](#capability-flags). The protocol's own gate of each
command is in the [command summary](../OPCP/opcp/05-commands.md#summary).

| Command | Sent | When |
| --- | --- | --- |
| `pushing.pushall` | Yes | Connect; the device layer's timers above; after more than five diffs it could not apply |
| `info.get_version` | Yes | Connect; re-requests; a change of `online.version`; `upgrade_state.dis_state` 3; the *Update* tab |
| `info.get_capabilities` | Yes | Connect only |
| `pushing.start` | LAN only | The silence probe; the cloud leg swallows it instead of publishing |
| `print.pause`, `print.resume`, `print.stop` | Yes | Device page: pause while running, resume while paused, stop after a confirmation; `resume` and `stop` with `err` and `param` `"reserve"` from error-dialog buttons |
| `system.uiop` | Yes | Closing a numeric error dialog. A status dialog sends the error it still shows; a command-error dialog sends the current `print_error`. A raw status error sends no acknowledgement |
| `print.clean_print_error`, `print.idle_ignore`, `print.ignore`, `print.buzzer_ctrl` | Gated | A button of the error dialog ([The error dialog](#the-error-dialog)) |
| `print.set_bed_temp` | Gated | As `command_set_bed()` above |
| `print.set_nozzle_temp` | Yes | Nozzle target on the device page |
| `print.set_ctt` | Gated | `support_chamber_temp_edit` |
| `print.xyz_ctrl` | Yes | Jog; the extruder jog as axis `E` outside the bit-field status form |
| `print.gcode_line` | Yes | `G28`; `M140` and `M104` as above; fan lines `M106 P<fan> S<value>`, the slider level × 25.5 rounded down, outside the bit-field status form |
| `print.print_speed` | Yes | Speed menu |
| `print.print_option` | Gated | One flag per switch ([Capability flags](#capability-flags)) |
| `system.ledctrl` | Yes | Lamp button, always offered; one toggle sends `chamber_light` and then `chamber_light2` |
| `print.calibration` | Yes | Calibration dialog while not printing; each step by its flag, the vibration step always |
| `print.extrusion_cali_get`, `print.extrusion_cali_del` | Gated | Status `cali_version` ≥ 0: each change of it, and the result history |
| `print.extrusion_cali_set` | Yes | Editing the result history (`cali_version` ≥ 0), and saving a manual pressure-advance result, offered for every model outside the built-in printer data; with `cali_version` below 0 it carries the legacy fields `tray_id`, `k_value`, `n_coef` and temperatures |
| `print.refresh_nozzle` | Gated | `support_refresh_nozzle`; an error-dialog button |
| `upgrade.upgrade_confirm` | Gated | *Update firmware* ([Firmware update](#firmware-update)), or the forced-update prompt |
| `upgrade.consistency_confirm` | Gated | Status `upgrade_state.consistency_request` |
| `system.print_cache_set` | Gated | Status `support_save_remote_print_file_to_storage` |
| `print.gcode_file` | Yes | After a LAN upload; printing a stored file. `filament_mapping` only with the `filament_mapping` feature |
| `files.list`, `files.metadata`, `files.delete` | Yes | The *Storage* tab, on the LAN or the Cloud session |
| `files.thumbnails` | Yes | The *Storage* tab on the Cloud session; on the LAN a thumbnail is an HTTP request |
| `print.ams_*`, `print.auto_stop_ams_dry` | Gated | The manifest's filament gates ([Gating](#gating-and-lifetime)) |
| `camera.ipcam_record_set` | Gated | Status `ipcam.ipcam_dev` `"1"` or absent, and `sdcard` `true` |
| `camera.ipcam_resolution_set` | Gated | `support_1080dpi` and more than one `ipcam.resolution_supported` value |
| `xcam.xcam_control_set` | Gated | `support_ai_monitoring`, `support_first_layer_inspect`, `support_build_plate_marker_detect`; other detectors only behind status bits an OPCP Printer does not report |
| `camera.ipcam_timelapse`, `upgrade.start`, `print.project_file`, `system.get_access_code` | No | — |
| `pushing.hibernate`, `pushing.awake`, `files.move`, `files.mkdir`, `files.rmdir`, `files.upload`, `files.upload_cancel`, `timelapse.wake`, `system.set_update_policy`, `system.set_settings`, `system.get_settings`, `info.get_macros` | No | Cloud-only commands |
| Commands outside the levels | Other | Only behind status an OPCP Printer does not report ([Commands outside OPCP](#commands-outside-opcp)) |

### Commands outside OPCP

The device layer is shared with the Bambu agent, so some controls build commands that OPCP does not
define or keeps outside its levels. A conforming Printer, which reports none of the status that unlocks them,
meets few of them:

- The bit-field status form, a report carrying all of `cfg`, `fun`, `aux` and `stat`, switches the
  device layer to reading per-tool state from `device.extruder` and to `print.set_fan`,
  `print.set_extrusion_length`, `print.select_extruder` and bit-field speed and lamp state
  ([L-SLICER-16](#l-slicer-16)). Its `fun` bits unlock `print.back_to_center` (32),
  `system.set_door_stat` (12) and `print.skip_objects` (49), and `fun2` bits three more detectors.
- `print.extrusion_cali`, `print.flowrate_cali` and their result requests are sent only to X1- and
  O-series model ids; `print.extrusion_cali_sel` only through the Bambu agent.
- The remaining device-layer commands outside the protocol (`print.set_airduct`, the nozzle-rack
  commands, `camera.ipcam_get_media_info` and others) reach a Printer unchanged when their control is
  shown, and a Printer answers an unsupported command with `errno 2147500034` (`0x80004002`)
  ([Commands outside the protocol](../OPCP/opcp/05-commands.md#commands-outside-the-protocol)).
  `print.ams_reset` and `print.ams_filament_drying` are refused locally unless the manifest lists them.

## Reading status

### The inbound path

Every message from either session reaches the device layer through the agent, which does three things on
the way:

1. A `files.*` message whose string `sequence_id` and device match a pending file request completes that
   request. A plain success or a malformed matched reply is consumed there and goes no further, so it is
   not printer state and does not count as a sign of life; the capture log records it as consumed
   ([Where traffic is captured](printer-comm-log.md#where-traffic-is-captured)). A well-formed failure,
   or a success carrying a nonzero `err_code`, still goes on to the device layer after the request is
   settled, so the shared OPCP reply handler can show its catalogue message.
2. A `push_status` from the selected LAN printer updates the agent's camera state from
   `ipcam.stream_mode` ([Camera](#camera)).
3. A `get_capabilities` reply refreshes the capability cache, and its first tool with a positive
   `nozzle.diameter_mm` is remembered; later `push_status` reports that carry no `nozzle_diameter` get
   that diameter and `nozzle_type` `"N/A"` added, because the device layer reads the nozzle only from a
   report that carries both. The reply itself is forwarded unchanged.

Messages are handed to the device layer on the UI thread. LAN messages from a session that has since been
replaced are dropped.

### The merged status document

The device layer keeps one merged document per printer
([Full snapshots and diffs](../OPCP/opcp/04-status-reporting.md#full-snapshots-and-diffs)). A report
with `msg` 0 replaces it, a report with `msg` 1 is merged into it, and a report without `msg` is taken as
a full snapshot; any other `msg`, `"0"` and `"1"` as strings included, drops the report. A diff that
arrives before any full snapshot is discarded. After more than five failed diffs since the last
successful diff, the device layer asks for `pushing.pushall`. A diff-triggered request less than 3 s
after the previous request is dropped. Fields absent from a later full snapshot keep their last parsed
value, except storage (`sdcard`), which then reads as no storage, the layer total and the queue position.

Fields are read with typed reads: a field of the wrong JSON type ends the parse of its block, and an
error in the box list also skips the external slots and the `device` block parsed after it. `t_utc` is
read only beside the namespace object, where OPCP Printers do not put it, so messages are timed on
arrival ([Timestamps](../OPCP/opcp/03-message-envelope.md#timestamps)). A Printer's `net.info` addresses
replace the stored device address in turn.

The device page, the send and print dialogs and the calibration pages treat a printer as ready once it
has sent a full snapshot and an `info.get_version` reply with at least one module
([Initial synchronisation](../OPCP/opcp/04-status-reporting.md#initial-synchronisation)). A report
without `msg` counts toward readiness only for a printer with a model id. An `info.get_version`
reply replaces the module list; a module whose `sw_ver` is empty, or a module other than `ota` and `xm`
without `sn`, makes the device layer request the version again, and a `"fail"` reply ends that
([Version reporting](../OPCP/opcp/04-status-reporting.md#version-reporting-infoget_version)).

### The error dialog

The device page reads `print_error` about once a second while it is shown and opens the error dialog
when the value changes to a new active error ([L-SLICER-21](#l-slicer-21)), showing its code or raw
value and a message on the job panel. A numeric error is a nonzero unsigned 32-bit code; any other
value is carried as a raw identity. A command reply with a nonzero `err_code` opens a separate
device-error dialog. For a failed OPCP reply with a distinct `errno`, the dialog also shows the
command failure. Failures without a device-error dialog are shown as notifications. A deliberately
suppressed device error does not hide a command failure. Closing a numeric status-error dialog for
the error it still shows, or a numeric command-error dialog with the current `print_error`, sends
`system.uiop` `close`; a raw identity, or a status error that changed while the dialog was open,
sends no acknowledgement. A raw status dialog offers only navigation and a plain dismissal, never a
printer action.

For error text, the device layer asks the owning printer agent, then the advertised model's vendor
catalogue, then Orca's bundled catalogue, using the numeric code or raw identity as the key. If no
source has it, the dialog shows an unknown error and that value. Health items (`hms`) use the same
lookup order ([Errors](../OPCP/opcp/04-status-reporting.md#errors)). Vendor resources live in
`resources/hms/<vendor>/`, and Orca's fallback lives in `resources/hms/orca/`.

The Bambu agent handles its own serial-prefix-specific catalogues, updates and action data. It
fetches updates only when the Bambu network plug-in is enabled and stealth mode is off. Other
agents may supply their own messages; the default agent lookup and update hooks do nothing.

### Firmware update

The *Update* tab follows `upgrade_state`. `dis_state` 1 shows as nothing available on the LAN, 2 blocks
printing, and 3 requests the version again; without `dis_state`, `status` values in progress block
printing, and `new_version_state` 1 enables *Update firmware*, which sends
`upgrade.upgrade_confirm`. `force_upgrade` and `consistency_request` make the print dialog refuse and the
*Update* tab ask the user to confirm the update. A finished update is shown as failed only for
`UPGRADE_FAIL` ([L-SLICER-17](#l-slicer-17),
[Firmware and upgrade](../OPCP/opcp/05-commands.md#firmware-and-upgrade)). The agent never sends a
firmware image or URL: a Printer fetches its own update.

## The capability manifest

### Gating and lifetime

The agent keeps one manifest per device and reads from it `supported_features` (`fms`, `filament_slots`,
`filament_mapping`, `project_file_mapping`) and `supported_commands`, at the top level and under `capabilities.protocol`: the
command lists add up and the `protocol` features win. It gates the filament commands, `filament_mapping`
and `print.set_bed_temp` as OPCP's [Command gating](../OPCP/opcp/04-status-reporting.md#command-gating)
states, and sends every other command whether or not it is listed. It never checks `result`, so a
`"fail"` reply replaces the cache with one that enables nothing and switches the bed target to `M140`.
`protocol_version`, `conformance_level`, `profile` and the rest of the manifest are not read.

The cache is forgotten when the agent connects to a printer, disconnects, loses the LAN or the Cloud
session, unbinds a printer, or changes the Cloud selection or transport. Until the next reply every gated
command is refused and `print.set_bed_temp` is sent. A Printer therefore cannot change its manifest within
a session; the agent picks the change up at the next connection.

The agent reports the `printer_files` feature for every printer, so the *Storage* tab always uses its
file requests ([Message and command flow](printer-agent.md#message-and-command-flow)).

### Capability flags

The device layer reads the flags of [Capability flags](../OPCP/opcp/04-status-reporting.md#capability-flags)
from three places, and each writes the device's flags when it is parsed: the manifest's
`capabilities.flags` when the reply arrives; the `support_*` fields of the merged status document on
every report; and, in the bit-field form only, the `fun` and `cfg` bits after them. A flag present in both
the manifest and `push_status` therefore ends up with the `push_status` value. An absent or `null` flag
keeps the value the device has.

| Flags | Read from | What they change in OrcaSlicer |
| --- | --- | --- |
| `support_send_to_sd` | Manifest, status | *Send to printer storage*; without `true` the send dialog refuses |
| `support_mqtt_alive` | Manifest, status | `true` stops the silence probe |
| `support_bed_leveling` | Manifest, status | Bed-levelling step of the Calibration dialog; the print dialog's levelling option, which is not transmitted |
| `support_chamber` | Manifest, status | The high-temperature filament notice asks the user to close the door |
| `support_chamber_temp_edit` | Manifest, status | Editable chamber target within the range |
| `support_aux_fan` | Manifest, status | Both the auxiliary and the chamber fan controls, when the printer reports no air-duct modes |
| `support_chamber_fan` | Manifest, status | Nothing: the chamber fan follows `support_aux_fan` |
| `support_timelapse` | Manifest, status | Timelapse indicator beside the camera; the print dialog's timelapse option, which is not transmitted |
| `support_first_layer_inspect`, `support_ai_monitoring`, `support_build_plate_marker_detect`, `support_auto_recovery_step_loss` | Manifest, status | Their *Print Options* switches, and the *Print Options* button itself ([L-SLICER-18](#l-slicer-18)). A status `xcam` without `buildplate_marker_detector` clears the marker flag |
| `support_prompt_sound`, `support_filament_tangle_detect` | Manifest, status | Their *Print Options* switches |
| `support_save_remote_print_file_to_storage` | Status | The print-cache switch of *Print Options* |
| `support_lidar_calibration`, `support_motor_noise_cali` | Manifest, status | Calibration steps (bits 0 and 3) |
| `support_nozzle_offset_calibration`, `support_high_tempbed_calibration`, `support_clump_position_calibration` | Status | Calibration steps (bits 4, 5 and 6) |
| `support_filament_backup`, `support_update_remain` | Manifest, status | *AMS Settings* switches |
| `support_1080dpi` | Manifest, status | Resolution switch |
| `support_cloud_print_only` | Manifest, status | A print to a Cloud printer skips the LAN upload attempt |
| `support_user_preset` | Manifest, status | User filament presets in the slot-edit, history and drying dialogs |
| `support_refresh_nozzle` | Manifest, status | Nozzle refresh of the *Printer Parts* dialog |
| `support_flow_calibration` | Manifest; status with another meaning | Automatic flow-ratio (manifest) and pressure-advance (status) calibration in the wizard, which offers neither for a model outside the built-in printer data, the P1P series ([Printer model identity](printer-agent.md#printer-model-identity)); from status also the print dialog's flow-dynamics option, which is not transmitted |
| `support_print_all`, `support_print_without_sd` | Status | Print all plates; the storage check for prints not over the LAN |
| `support_tunnel_mqtt`, `support_ams_humidity`, `support_command_ams_switch`; `support_nozzle_blob_detect` | Manifest, status; the last from the manifest only | Nothing |

## Filament

The device page shows the box slots from `ams` and one external slot per reported tool from `vir_slot`
([Filament system](../OPCP/opcp/06-filament.md)). With a non-Bambu preset the external slots are kept as
`255 − n` for tool `n`; the device page draws only 255 and 254
([External spool slots](multi-extruder-ams.md#external-spool-slots)). No filament control is hidden when
a feature is off: the command is refused when the user acts, with the "not supported" dialog.

A slot edit sends `print.ams_filament_setting` without `setting_id`, and with `tray_id` 254 for an
external slot. The page then ignores the edited box slot in the next three status frames, and again
after it applies the reply, so it shows the edit from the reply, or, after a plain acknowledgement, only
the colour until those frames have passed. An external slot is taken
from the next frame. A slot whose `tag_uid` holds any non-zero digit is read-only and its edit sends
nothing ([Slot editing](../OPCP/opcp/06-filament.md#slot-editing)).

Loading sends `print.ams_change_filament` with the slot's address and, as `curr_temp` and `tar_temp`, the
middle of the slot's nozzle range; an external spool is addressed by its own slot id, which with a Bambu
vendor preset is always 254 ([L-SLICER-15](#l-slicer-15)).

*Sync filaments* copies the slots into the project's filament list, box slots first and then the external
slot, taking `tray_info_idx`, `tray_type` and `tray_color`. Each slot is matched to a preset by the shared
pipeline described in [Who consumes the id](filament_id.md#who-consumes-the-id): the preset with that
filament id, else a generic preset of the slot's type, else the project's preset in that position, with
a notice for every fallback except a type match for a slot without an id.

A mapped print carries `filament_mapping` with one entry per used filament, its position in the job as
`filament_index`; unused filaments are left out. The send dialog requests a per-print mapping only after
the user changes a slot. The agent refuses a mapped start unless the Printer advertises
`filament_mapping` for LAN or `project_file_mapping` for Cloud
([Per-print filament mapping](../OPCP/opcp/06-filament.md#per-print-filament-mapping)). Automatic matching
needs an exact type and takes the nearest colour, ranking a different alpha last; it does not check a
slot's exist bit. Up to two tools the dialog offers the boxes of tools 0 and 1 and the external slots 255
and 254; with more tools it offers each filament's own tool's boxes and external slot.

## Printing and the file browser

### A LAN print

A print from the Prepare page to a LAN printer runs a connectivity check, then the upload, then the
start ([A LAN print job](../OPCP/opcp/07-files-and-print-jobs.md#a-lan-print-job)):

1. **Connectivity check.** The agent uploads a 16-byte file named `verify_job.gcode` through the same
   path as a real upload and leaves it on the Printer. The same check runs before a store-only send and
   when the user re-enters a printer's address from the print or send dialogs.
2. **Space.** `GET /files/space` must answer 200 with an unsigned `free_bytes` at least the file's size,
   or the job fails without uploading.
3. **Upload.** `POST /files/upload` with one multipart `file` part and the access code as `X-Api-Key`
   (omitted when there is none), redirects off because the request carries the code, a 5 s connect
   timeout and no total timeout, so a large file over a slow link takes as long as it needs; the user
   can cancel it. Progress comes from the bytes sent. Only `201` counts as success. A file over 1 GiB
   is refused before connecting.
4. **Start.** `print.gcode_file` naming the uploaded file. A long upload can starve the session's
   keep-alive, so the session may still be reconnecting when the upload ends; the start then waits for it
   (see [Timers and retries](#timers-and-retries)). A start that was never queued was never sent, so the
   wait cannot start the job twice. The job is reported as sent once the request is published; the reply
   is not read, and the job's progress comes from status.

The file uploaded is the plate's G-code beside the exported `.3mf`. Its name on the Printer is the project
name with any `.3mf` removed, ASCII whitespace and `;`, `#`, `*`, `/` and `\` replaced by `_`, `.gcode`
added when missing, and `orca_print` when nothing is left; the upload and the start compute it the same
way, so the start names exactly the stored file
([Upload name](../OPCP/opcp/07-files-and-print-jobs.md#upload-name)). The HTTP requests go to the live
session's host, port and scheme when the session is that printer's, and otherwise to the job's own
address, without ever turning a TLS session's printer into a plain-HTTP target.

`print.gcode_file` carries only `param` and, for a mapped print, `filament_mapping`. The print dialog's
other options (bed levelling, flow dynamics, timelapse, use of the AMS) are not transmitted.

A store-only send is the same without the start. For a printer selected through the Cloud it uses the
LAN upload when the printer's address, access code and storage are known; there is no Cloud path.

### The Storage tab

The *Storage* tab sends `files.*` on the LAN session when it is the printer's, on the relay session when
the printer is selected through the Cloud, and otherwise fails the request locally
([File browser](../OPCP/opcp/07-files-and-print-jobs.md#file-browser-the-files-namespace)). It lists
only the root of `gcodes`, hides directories, shows `.gcode` and `.3mf` files newest first grouped by
month, and does not read `truncated`. Metadata and thumbnails are requested only for the cards on screen,
at most four of each at a time.

On the LAN a thumbnail is `GET /files/thumbnail` without credentials, with a 5 s connect and 15 s total
timeout; `200` is the image, `404` means none, and a failed card is not asked again. Through the Cloud it
is a `files.thumbnails` request for one path with `max_width` 64 and `max_bytes` 40960. A failed
`files.*` reply follows the command-error presentation above; its `reason` is shown as bounded plain supplementary text.
Printing a stored file
sends `print.gcode_file` with its path, a leading `/` removed, on the same session.

## Camera

The camera view's backends and their lifetime are the framework's
([Camera playback boundary](printer-agent.md#camera-playback-boundary)). The agent decides the mode and
the URL.

On the LAN the agent takes the first `ipcam.stream_mode` entry whose mode it knows (`rtsp`, `http`,
`http_snapshot`) from the selected LAN printer's reports; a full snapshot without `ipcam` means no camera,
and a diff without it changes nothing ([`stream_mode` entries](../OPCP/opcp/08-camera.md#stream_mode-entries)).
Playback starts when the user presses play and stops when the view is hidden or stopped or the URL or mode
changes; a failed stream is not reopened on its own. The orientation fields are not read
([L-SLICER-22](#l-slicer-22)).

The recording and resolution switches show the requested value at once and ignore the reported
resolution for six reports and the reported recording state for 3 s; the AI-detection switches ignore
`xcam` for 3 s after `xcam.xcam_control_set`
([Camera control commands](../OPCP/opcp/08-camera.md#camera-control-commands)).

A printer selected through the Cloud always plays over WebRTC
([Cloud camera](../OPCP/opcp/08-camera.md#cloud-camera-webrtc),
[Camera through the Cloud](../OPCP/opcp/10-cloud-client.md#camera-through-the-cloud)):

- The live token is requested with an empty body, and the signaling socket is opened before the peer
  connection, both at the API base URL's scheme, host, port and path (`wss` for `https`, `ws` for
  `http`). A `404` for the token ends the view: the printer was removed or is no longer shared.
- The token's `ice_servers` are used, or the built-in STUN servers of Cloudflare and Google when it has
  none. Local candidates trickle as objects; the Printer's candidates that arrive before its answer are
  held until the answer is applied.
- The socket sends a ping every 30 s and ignores `camera.started`, `camera.error` and `pong`.
- Once the peer connects, the socket sends `camera.mode` `webrtc`, so the Cloud keeps the Printer's peer
  when the socket closes. A socket lost after that is reopened with a new live token and reattached to the
  peer with `camera.mode` carrying the `viewer_id` from the Printer's answer, and the video plays on. The
  wait before reopening starts at 2 s and doubles up to 30 s; a socket that stayed open 30 s starts it
  over. A socket lost before the peer connects ends the view
  ([Signaling frames](../OPCP/opcp/10-cloud-client.md#signaling-frames)).
- When the API host refuses the access token for a live token, the cloud agent refreshes the sign-in
  under its usual 401 policy and the camera tries again, at once for the first socket and after the usual
  wait for a reopened one. A rejected refresh, or a refusal of the refreshed token, ends the view with
  "OrcaCloud refused access to the camera." and no retry of its own. The camera never signs the user out.
- Stopping the view sends `webrtc.closed` when an offer went out, best-effort: the frame is dropped when
  others are still waiting to be written. Stop waits on the network only while the camera is in one of
  three blocking steps: the live-token request (up to curl's 5 s connect timeout, about a second once
  connected), the name lookup for the socket, and a sign-in refresh.
- A failed view is retried on its own, waiting 5 s longer after each failure in a row, unless the printer
  is busy, its camera is turned off ("The printer's camera is turned off.") or the sign-in was refused.
  The app-config key `liveview`/`auto_retry` set to `false` turns the retries off.
- The data channel (protocol `orca-jpeg`) is unordered and reliable, and the peer connection advertises a
  1 MiB message size. At most four frames wait for decoding, and frames under 33 ms apart are skipped.
  No frame within about 16 s after connecting fails the view.

## OrcaCloud

### Hosts and sign-in

OrcaSlicer has the production API, auth and web hosts and the publishable key built in; the app-config
keys `orca_api_url`, `orca_auth_url`, `orca_cloud_url` and `orca_pub_key` replace them, so a test
deployment works without a rebuild. The key goes as `apikey` to the auth host and to the API host
([Headers](../OPCP/opcp/10-cloud-client.md#headers)).

Sign-in uses PKCE with a loopback redirect ([Sign-in](../OPCP/opcp/10-cloud-client.md#sign-in)):

1. OrcaSlicer draws a 32-byte verifier (its S256 challenge goes to the auth host) and a 16-byte hex
   state, and listens on `http://localhost:41172/callback`, or 41173 or 41174 when the port is busy
   (`ORCA_LOOPBACK_PORT` overrides it).
2. It opens `{web}/orcaslicer-login?lang=<language>` in an embedded web view. The page asks
   `get_login_cmd`; OrcaSlicer answers `login_config` with the auth host, the key and the PKCE parameters.
3. The page answers `user_login`, carrying the session of a password sign-in it ran itself, or
   `thirdparty_login`, carrying a provider URL OrcaSlicer opens in the system browser.
4. The loopback listener takes `orca_state` (or `state`) and the code, checks the state before anything
   else, exchanges the code at `{auth}/auth/v1/token?grant_type=pkce`, and answers the browser with an
   "Authentication complete" page.

The cloud agent refreshes the session when 15 minutes or less remain, and once after a 401 from the API host
before retrying the request; a transient failure gets one more attempt after 500–750 ms. Refreshes are
serialised across OrcaSlicer processes on one machine. Only the refresh token, the user id and names are
stored, in the system secret store or an encrypted file, never the access token
([Refresh](../OPCP/opcp/10-cloud-client.md#refresh)). The display name falls back from `display_name` to
`nickname`, `full_name`, `name` and `username`.

### The printer list

The cloud agent fetches the printer list at sign-in, when a printer picker or a print, send or
calibration dialog opens, and after a rename. It drops printers shared with the user as `viewer` or with
no role, and takes each printer's id, name, model and job state; its online state comes from the last
checkpoint ([L-SLICER-11](#l-slicer-11), [List printers](../OPCP/opcp/10-cloud-client.md#list-printers)).
How the list merges with the LAN printers is the framework's
([Device ownership and stale responses](printer-agent.md#device-ownership-and-stale-responses)).

OrcaSlicer calls no pairing, rename, removal or sharing route, nor `GET /info` or the REST command route.
Pairing happens on the Printer; the in-app bind reports failure, and a rename in the app does not reach
the Cloud, so the Cloud's name returns with the next list.

### The relay session

The cloud agent opens one account session, `wss://<API host>/api/v1/printers/mqtt?relay_replies=1`, the
first time the user selects a printer through the Cloud, and keeps it across selections
([The relay session](../OPCP/opcp/10-cloud-client.md#the-relay-session)). The upgrade carries the access
token as a bearer, `User-Agent: OrcaSlicer` and `Sec-WebSocket-Protocol: mqtt`. The CONNECT carries a
clean session, keep-alive 300 s, client id `OrcaSlicer` and no credentials; PINGREQ goes every 150 s and
a PINGRESP must follow within 150 s. The attempt deadline, retries and terminal return codes are those
of the LAN session.

Selecting a printer subscribes its report topic, unsubscribes the previous printer's, which is how the
Cloud learns the client stopped watching, and sends the three connect requests; each reconnection sends
them again. The device layer's connect-time requests are not sent on this leg
([Message and command flow](printer-agent.md#message-and-command-flow)), and neither is its `pushing.start`
silence probe: the Cloud reserves the `pushing` commands for itself and counts one published by a client
as a policy strike. Its other liveness timers apply as on the LAN. While a printer is selected and the
user is signed in, the app checks the API host's health every 5 s.

The upgrade asks for relay replies (`relay_replies=1`), so the Cloud answers in the printer's place when
it does not pass a command on: an error reply in the command's namespace, carrying the command's
`command` and `sequence_id`, on the printer's report topic, with `relay_code` naming the case. Such a
frame is the Cloud's, not the printer's, so the agent stops it before the device layer sees it — an
offline printer would otherwise be marked online — and reports it instead: `CONNECTOR_OFFLINE` as
"The printer is offline. The command was not sent.", `FORBIDDEN` as "You do not have permission to
control this printer.", `RATE_LIMITED` as "Too many requests. Please wait a moment and try again.".
`VALIDATION_ERROR` means the app sent a command the Cloud's policy rejects, which is a mismatch to fix
rather than something the user can act on, so it goes to the log only. A reply for a `pushing.*` command
is swallowed without a notice. A `files.*` command the Cloud refuses goes through the same mapping and
notice as the others, at once, and the pending request itself then still ends as failed through its own
10 s watchdog.

OPCP describes relay replies only from the revision after the one `docs/OPCP` pins. That revision also
rewrites the REST status, console and LAN file contracts, so the pin stays until those changes are
reviewed; this section states the behaviour the Cloud already serves.

### What OrcaSlicer does through the Cloud

| Flow | Performed |
| --- | --- |
| Printer list and presence | Yes, with presence from the last checkpoint ([L-SLICER-11](#l-slicer-11)) |
| Live status | Yes, on the account session |
| Control (pause, resume, stop, temperatures, other commands) | Yes, the same commands on the account session; one the Cloud refuses is reported to the user from its relay reply |
| Print | Uploads through the pre-signed PUT, or through the single-request POST when the pre-signed upload endpoint answers 503 with OPCP code `0x87004018` (stored with `stage=false` and `start=false`), then calls the print job's `/start` route; acceptance means the command was accepted, not that printing has started |
| Store-only send | No Cloud path; the LAN upload when the address is known |
| File browser and thumbnails | Yes: `files.list`, `files.metadata`, `files.delete`, `files.thumbnails` |
| Camera | Yes, over WebRTC |
| Pairing, rename, removal, sharing, printer information, console, REST commands | No |

## Where the Orca agent departs from OPCP

Each entry is a behaviour of the Orca agent, or of the device layer as the Orca agent uses it, that
differs from what OPCP specifies or that a Printer has to tolerate to work with OrcaSlicer. Each
gives what is observable on the wire, its effect, and what a Printer should do about it. An entry is
removed when the behaviour is fixed. OPCP states only the rules; these entries are OrcaSlicer's.

### L-SLICER-01

| Behaviour | Effect | What a Printer should do |
| --- | --- | --- |
| The LAN session dials the port of the stored address: the `LOCATION` port of a discovered printer or the port the user typed. Only an address without a port falls back, to the printer preset's print-host port and then 8280. | A Printer that serves its device description or identity page on a port other than 8280 is dialled there for `/mqtt`, and never connects unless it serves `/mqtt` on that port as well. | Serve the device description and the identity page on 8280 and name 8280 in `LOCATION` ([Ports and the LAN connection](../OPCP/opcp/01-discovery.md#ports-and-the-lan-connection)). |

### L-SLICER-06

| Behaviour | Effect | What a Printer should do |
| --- | --- | --- |
| Discovery ignores an SSDP response whose non-empty `SERVER` header does not contain `OrcaSonar`. | A Printer that sends its own `SERVER` header never appears in the device list. | Omit `SERVER` ([Search response](../OPCP/opcp/01-discovery.md#search-response-printer--slicer)). |

### L-SLICER-07

| Behaviour | Effect | What a Printer should do |
| --- | --- | --- |
| On macOS, *Connect* in the add-by-address dialog skips the identity probe and opens a manual form that accepts only a 15- or 18-character serial number and a model from a fixed built-in list ([Adding a printer by address](printer-agent.md#adding-a-printer-by-address)). | On macOS a Printer can be added only through discovery. | Answer SSDP searches on every network interface the Slicer can reach it through ([Network scope](../OPCP/opcp/01-discovery.md#network-scope)). |

### L-SLICER-08

| Behaviour | Effect | What a Printer should do |
| --- | --- | --- |
| The agent uses `wss://` only for a stored address that begins with `https://`, as the add-by-address dialog stores when the user types one. It probes the identity page of such an address in plain HTTP, and a later discovery sighting replaces the address with one without a scheme. | LAN TLS works only in a narrow configuration and is lost after any discovery sighting. | Serve plain `ws://`; do not depend on TLS ([TLS](../OPCP/opcp/02-lan-connection.md#tls)). |

### L-SLICER-11

| Behaviour | Effect | What a Printer should do |
| --- | --- | --- |
| The Cloud printer list derives "online" from the last checkpoint's `connection.state == "online"`, not from `relay.connector_online`. | A Printer whose last checkpoint says `printing`, `paused` or `error` is listed offline; a disconnected one whose last checkpoint said `online` is listed online. | Report `connection.state` as [Status checkpoints](../OPCP/opcp/09-cloud-printer.md#status-checkpoints) defines it; do not bend it to this behaviour. |

### L-SLICER-14

| Behaviour | Effect | What a Printer should do |
| --- | --- | --- |
| Selecting a printer preset whose print host matches no known printer creates a printer keyed by that address and connects to it with the preset's API key, or no password, as access code. Adding a printer by address is one way a preset comes to hold a print host: the dialog writes the typed address there. | The Printer sees a session whose client id and topics carry an address instead of its device id. | Nothing: publish only on `device/{device_id}/report`; such a session shows no status ([Topics and QoS](../OPCP/opcp/02-lan-connection.md#topics-and-qos)). |

### L-SLICER-15

| Behaviour | Effect | What a Printer should do |
| --- | --- | --- |
| With a Bambu vendor printer preset, loading from any external spool sends `print.ams_change_filament` with `ams_id` and `target` 254, the first tool's spool included. | The Printer is told to load from the second tool's external spool, which a single-tool Printer does not have. | Follow [Slot identity](../OPCP/opcp/06-filament.md#slot-identity) and refuse an address it does not have with `errno 2231386114` (`0x85004002`) rather than guess ([`print.ams_change_filament`](../OPCP/opcp/06-filament.md#printams_change_filament--load-or-unload)). |

### L-SLICER-16

| Behaviour | Effect | What a Printer should do |
| --- | --- | --- |
| The device layer reads per-tool state (`device.extruder`) only when a report carries all of `cfg`, `fun`, `aux` and `stat`, and that same status form switches it to commands outside the protocol (`print.set_fan`, `print.set_extrusion_length`) and to bit fields for speed level and lamp. | A multi-tool Printer cannot show its other tools without leaving OPCP's command set. | Report as a single tool until the protocol defines a multi-tool form ([Temperatures](../OPCP/opcp/04-status-reporting.md#temperatures)). |

### L-SLICER-17

| Behaviour | Effect | What a Printer should do |
| --- | --- | --- |
| The *Update* tab shows "Update failed" only for `upgrade_state.status` `UPGRADE_FAIL`, and "Update successful" for every other finished value, `DOWNLOAD_FAIL`, `FLASH_FAIL` and `PRE_FLASH_FAIL` included. | A download or flashing failure reported under its own value is shown to the user as a success. | Report every failed update as `UPGRADE_FAIL` ([Firmware and upgrade](../OPCP/opcp/05-commands.md#firmware-and-upgrade)). |

### L-SLICER-18

| Behaviour | Effect | What a Printer should do |
| --- | --- | --- |
| The device page shows its *Print Options* button only when `support_first_layer_inspect`, `support_ai_monitoring`, `support_build_plate_marker_detect` or `support_auto_recovery_step_loss` is `true`, although the dialog also holds the prompt-sound, tangle-detection and print-cache switches. | A Printer that has only a buzzer, a tangle sensor or a print cache cannot expose its switch. | Nothing: report each flag truthfully; never set one of the four to reach the dialog ([Capability flags](../OPCP/opcp/04-status-reporting.md#capability-flags)). |

### L-SLICER-20

| Behaviour | Effect | What a Printer should do |
| --- | --- | --- |
| For a printer preset that does not use the Bambu device tab, the native *Device* page, the printer picker and printing through the Orca agent exist only while the preference *Use printer agents instead of print hosts* is on. It is off by default; the *Device* tab then asks for a print-host connection ([Agent registration and selection](printer-agent.md#agent-registration-and-selection)). | With default preferences the user never reaches the printer picker, so a Printer that is not already stored is neither listed nor connectable. | Nothing on the wire. Tell users to turn the preference on. |

### L-SLICER-21

| Behaviour | Effect | What a Printer should do |
| --- | --- | --- |
| The device page reads `print_error` for its error dialog only while it is shown, about once a second, and compares it with the value it read the time before. | A `0` between two reports of the same code goes unseen when it lasts less than about a second or while the device page is closed, and the second fault then opens no dialog. | Raise a different code for a new fault than for the one before it ([Errors](../OPCP/opcp/04-status-reporting.md#errors)). |

### L-SLICER-22

| Behaviour | Effect | What a Printer should do |
| --- | --- | --- |
| OrcaSlicer does not read `ipcam.flip_horizontal`, `ipcam.flip_vertical` or `ipcam.rotation`, and shows the camera's frames as the Printer sends them, over the LAN and through the Cloud. | A camera mounted upside down plays upside down in the device view, while Mainsail and Fluidd show it upright. | Report the orientation anyway, and do not turn the frames on the Printer to make up for it: a viewer that applies the orientation would then turn them twice ([Camera orientation](../OPCP/opcp/08-camera.md#camera-orientation)). |

## Main implementation locations

- [`OrcaPrinterAgent`](../../src/slic3r/Utils/OrcaPrinterAgent.cpp) — discovery, LAN session, send path,
  capability cache, inbound adaptation, uploads and file requests
- [`OrcaMqttConnection`](../../src/slic3r/Utils/OrcaMqttConnection.cpp) — MQTT over WebSocket, retries and
  keep-alive for both legs
- [`OrcaCloudServiceAgent`](../../src/slic3r/Utils/OrcaCloudServiceAgent.cpp) — sign-in, tokens, printer
  list, relay session, Cloud print upload
- [`OrcaCloudSignalingChannel`](../../src/slic3r/Utils/OrcaCloudSignalingChannel.cpp) and
  [`WebRtcMediaController`](../../src/slic3r/GUI/WebRtcMediaController.cpp) — Cloud camera
- [`PrinterSequenceIds`](../../src/slic3r/Utils/PrinterSequenceIds.hpp) — the shared `sequence_id` counter
- [`DeviceManager`](../../src/slic3r/GUI/DeviceCore/DevManager.cpp) and
  [`MachineObject`](../../src/slic3r/GUI/DeviceManager.cpp) — liveness timers, status merge, readiness,
  flags
- [`json_diff`](../../src/slic3r/Utils/json_diff.cpp) — the merged status document
