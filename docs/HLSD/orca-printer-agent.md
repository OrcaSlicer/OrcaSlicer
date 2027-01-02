# The Orca printer agent

The Orca printer agent, `OrcaPrinterAgent` (agent id `orca`), is the printer agent that speaks the Orca
Printing Communication Protocol (OPCP) to a Printer: directly over the LAN, and through the OrcaCloud
relay when the user reaches the printer through their Cloud account. This document describes how it
behaves toward a Printer: what it sends and when, how it reads what comes back, the timers and limits it
works to, and where it departs from the specification.

Three documents divide the subject. OPCP, in the `docs/OPCP/` submodule, states what any Printer and any
Client must do on the wire; this document links its rules instead of restating them. OrcaSlicer is one such
Client, and how it uses what OPCP leaves open is described here and not there. The printer-agent
framework (agent selection, the discovery shared by all agents, the device record, device ownership,
model identity, the device layer's send funnel, camera playback) is in
[Printer agents](printer-agent.md). The capture log that records the agent's traffic is in
[Printer communication capture](printer-comm-log.md).

The agent sits between the device layer (`MachineObject` and `DeviceManager`), which builds every command and
parses every report in OPCP whatever the printer is, and the Printer. Most commands pass through unchanged;
the agent rewrites a few typed commands, refuses the ones a Printer has not advertised, drops the inbound
messages OPCP gives no place, and adds to inbound reports what the device layer expects in another place
([Printer agents](printer-agent.md#message-and-command-flow)).

## Components

```text
           GUI (device page, print and send dialogs, Storage tab, camera view)
                                   |
             device layer: MachineObject / DeviceManager / DeviceCore
                 builds commands, parses reports, runs the liveness timers
                                   |
                            OrcaPrinterAgent
       discovery | LAN session | send path | capability cache | storage
                 |                     |                             |
         OrcaMqttConnection     OrcaCloudServiceAgent         CloudPrinterConnection
         (LAN, one per printer)  sign-in, printer list,       WebRTC, one per printer:
                 |               account relay session,       camera and files
                 |               print-job upload                    |
              Printer  <---------------- OrcaCloud ------------------+
```

- **`OrcaPrinterAgent`** runs SSDP discovery and the add-by-address probe, owns the LAN session, routes
  every request to the LAN or the Cloud session, keeps a per-device cache of the capability manifest,
  uploads print files, carries the file-browser requests, and adapts inbound reports.
- **`OrcaMqttConnection`** is an MQTT 3.1.1 client over WebSocket (`ws://` or `wss://`), with its own
  worker thread, retry loop and keep-alive. The LAN session and the Cloud relay session are two
  instances that differ only in their configuration.
- **`OrcaCloudServiceAgent`** is the OrcaCloud cloud agent: sign-in, tokens, the printer list, the
  account's relay session and the Cloud print upload. It owns the printers' `CloudPrinterConnection`s.
- **`CloudPrinterConnection`** is the one WebRTC connection to a printer reached through the Cloud, which
  the camera view, the skip window and the *Storage* tab share. `OrcaCloudSignalingChannel` negotiates it
  ([The connection to a Cloud printer](#the-connection-to-a-cloud-printer)), and `WebRtcMediaController`
  plays its camera.

## Discovery

The agent always scans, whether or not it is the active agent; when the scan runs and how its results
are recorded is the framework's ([Discovery](printer-agent.md#discovery)). What follows is the Orca
agent's own search.

### The SSDP round

Each round opens a new UDP socket on an ephemeral port, sends one M-SEARCH for
`urn:orcaslicer-org:device:orcasonar` with `MX: 2` to `239.255.255.250:1900` through the system's
default multicast interface, and reads answers on that socket for 3 s
([SSDP search](../OPCP/opcp/01-discovery.md#ssdp-search)). A round that accepted a printer is followed
by the next one 5 s later. Idle rounds back off: 5, 10, 20 and 40 s, then 60 s until a round accepts a
printer again, so a network with no Printer sees a search about once a minute rather than every 8 s.

Between rounds the agent also listens on port 1900, joined to `239.255.255.250`, for `ssdp:alive`
announcements, which still arrive on a network that drops this computer's outbound search. OPCP does not
ask a Client to listen for them; an announcement is read like an answer, and the same printer is
reported from announcements at most once a minute. When another program holds port 1900, the agent only
searches.

An answer or announcement is accepted when:

- its `USN` is `uuid:<device_id>::urn:orcaslicer-org:device:orcasonar`, with `uuid:` and the type
  compared without case and the id trimmed and not empty. The type matters because nothing else is
  fetched: an announcement, or a UPnP device that answers every search, carries its own type;
- it has a `LOCATION` with `://`, whose port must be numeric (8280 when the URL has none).

Headers are matched by name without case, on LF or CRLF lines, with values trimmed; the first occurrence
wins, an empty value counts as absent, and the status line is not checked. Only the first 4096 bytes of a
datagram are read, and a printer is recorded at most once per round.

The answer is the whole identity ([Search response](../OPCP/opcp/01-discovery.md#search-response-printer--client)):
the device id from the `USN`, the name from `DEVICE-NAME.ORCASLICER.ORG` and the model from
`MODEL-ID.ORCASLICER.ORG`. The agent sends the printer no request before it connects. The host in
`LOCATION` is ignored, because it is often an mDNS name the HTTP client cannot resolve; the printer is
reached at the datagram's source address.

### The record the agent reports

The agent reports each printer as the framework's discovery record
([The discovery record](printer-agent.md#the-discovery-record)) with these values:

| Field | Value |
| --- | --- |
| `dev_id`, `connection_name` | The device id |
| `dev_name` | `DEVICE-NAME.ORCASLICER.ORG`, or `orcasonar` when the printer gives none |
| `dev_type` | `MODEL-ID.ORCASLICER.ORG`, or `orcasonar` when the printer gives none |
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

The dialog stores the address as typed and writes the address, its port and the CA file into the edited
printer preset's print-host settings; an `https://` address still gets a plain session ([TLS](#tls)). An
empty access code is stored as "no code", and the session then connects without a password. When the
connection the dialog starts fails, as when the Printer refuses the access code, the dialog waits until the
user has answered the failure's own message and then returns to its form with "Connection failed, please
double check IP and Access Code", so the address or the code can be corrected; its connectivity upload
refused with `401` reads the same way. The dialog sizes itself to the messages and fields it shows.

## The LAN session

### Connecting

Selecting a LAN printer connects to it; the agent holds at most one LAN session, and connecting first
closes the previous one. The session URL is built from the stored address:

| Part | Value |
| --- | --- |
| Scheme | `ws://`, whatever scheme the stored address was typed with ([TLS](#tls)) |
| Host | The stored address's host |
| Port | The stored address's port; without one, the printer preset's print-host port; without that, 8280 ([L-SLICER-01](#l-slicer-01)) |
| Path | `/mqtt` |

The WebSocket upgrade carries `User-Agent: OrcaSlicer/<version>` and `Sec-WebSocket-Protocol: mqtt`, and no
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

Each session that comes up also starts the device layer's status afresh: the merged
status document loses its base, so the session's first diff asks for a full snapshot instead of merging into
what the last session left ([Full snapshots and diffs](../OPCP/opcp/04-status-reporting.md#full-snapshots-and-diffs)),
and every command the Printer answered "unsupported command" is offered again, since the new session may be
another firmware's ([Replies and refusals](#replies-and-refusals)).

### Timers and retries

| Timer | Value | Applies |
| --- | --- | --- |
| Attempt deadline | 10 s from the start of the TCP connect to the CONNACK, covering TLS and the upgrade | Every attempt |
| Retry | 1, 2, 4, 8 and 16 s, then every 30 s, no jitter; back to 1 s after a session that reached CONNACK. A print start that waits for the LAN session cuts the wait to 1 s after the last attempt | Failed attempts and dropped sessions |
| LAN session before a print start | Up to 30 s for the session to be connected again; the user sees *Waiting for the printer connection...* | After a LAN upload |
| CONNACK `4` or `5` | Retries stop | Any attempt |
| PINGREQ | Every 30 s from the CONNACK, whatever other traffic flows | Always |
| PINGRESP deadline | 30 s after an unanswered PINGREQ; the session is then closed and counts as lost | Always |
| Shown as disconnected | No message for 30 s; the session is kept and the next message restores it. At once for an OPCP Printer that has sent a full snapshot, when its LAN session drops or it publishes `event.client.disconnected` | Selected printer |
| `pushing.pushall` until the first status | On every 5 s tick while no full snapshot has arrived | Selected printer, signed in |
| `pushing.pushall` for a diff without a base | On that diff, within the gap below | Always |
| `pushing.pushall` keep-alive | Every 5 min | Selected printer, signed in |
| Gap between non-forced `pushing.pushall` | At least 3 s | Always |
| Manifest re-request | On the first report 10 s after the last request, until a usable reply; a failed reply waits out the same 10 s. Once for each unit or tool status names that the manifest does not describe ([Gating and lifetime](#gating-and-lifetime)) | Always |
| `info.get_version` re-request | 2 s after a reply with incomplete modules, up to 11 times per fresh request | Always |

The device layer sends no `pushing.start` silence probe. A Printer publishes at least every 10 s
([Keep-alive and liveness](../OPCP/opcp/02-lan-connection.md#keep-alive-and-liveness)), so the 30 s
rule above is all it uses to tell a Printer is gone.

Apart from the PINGRESP deadline, the session notices a dead link only through a socket event; it sets no
read timeout after the CONNACK. The keep-alive requests run on the device layer's 5 s refresh
tick and only while the user is signed in to the printer's cloud provider; while the user is not signed in,
OrcaSlicer sends nothing after the connect sequence but PINGREQs, and only the Printer's own messages keep
it shown as connected. Every inbound message counts as a sign of life, except a `files` reply and
`event.client.disconnected`. A Printer that has sent a full snapshot reads offline at once, without waiting out
the 30 s, when it publishes `event.client.disconnected` or its LAN session drops: the Device tab, and the
*Update* tab's caption, show it offline at once, and its next message brings it back ([Keep-alive and liveness](../OPCP/opcp/02-lan-connection.md#keep-alive-and-liveness)).

### Losing and ending a session

A refusal with return code `4` or `5` ends the transport, on the first attempt or any later one. The
device page deselects the printer and tells the user: "Incorrect password" for `5`, which also clears the
stored access code, so the printer shows locked and the next connection asks for the code again, and a
generic connect failure with the code for `4`
([CONNACK](../OPCP/opcp/02-lan-connection.md#connack)).

Any other failure is retried. While the first attempt fails the printer stays in its connecting state.
A session that drops is reported once, and the printer stays selected and shown offline while the
transport keeps retrying; each session it regains runs the whole handshake again. Keeping the printer
selected matters because a print job past its upload needs the session back to start the print.

Deselecting the printer or selecting another one sends an UNSUBSCRIBE when the session is up, waits at
most 1 s for queued requests to go out, and closes the TCP connection without an MQTT DISCONNECT or a
WebSocket close frame. The UNSUBSCRIBE often does not arrive.

### TLS

OPCP defines no LAN TLS ([TLS](../OPCP/opcp/02-lan-connection.md#tls)), so the LAN session is always
`ws://` and the uploads and downloads always `http://`, also for an address typed as `https://` and when
the device layer asks for TLS. A printer preset's CA file is not used.

## Sending commands

### The send path

Every request, the device layer's and the agent's own, goes through one route. It names the request by
its namespace and `command`, refuses a command the Printer has not enabled
([Gating](#gating-and-lifetime)) with `ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED`, which the device layer shows
as a "not supported" dialog, and publishes at QoS 0 on `device/<device id>/request`. `setting_id` stays
on `print.ams_filament_setting`. A LAN request is refused when the live LAN session belongs to
another printer, so a command can never reach the wrong Printer; a Cloud request goes out on the
account's relay session.

`sequence_id`s come from the process-wide counter in the 20000–29999 band that starts at a random point
and wraps ([Message and command flow](printer-agent.md#message-and-command-flow)). The agent's
print starts and manifest requests draw from the same counter; only the three connect requests
keep fixed ids. The agent does not wait for replies to ordinary commands and retries none of them; it
follows their effect in the status reports
([Outcome after the reply](../OPCP/opcp/03-message-envelope.md#outcome-after-the-reply)).

### Typed commands the agent overrides

| Method | What the Printer receives |
| --- | --- |
| `command_go_home()` | `print.home` with `axes` `"xyz"`, or `"xy"` while a job runs, which the device page allows only while it is paused, since a Printer then refuses Z ([`print.home`](../OPCP/opcp/05-commands.md#printhome)) |
| `command_set_bed()` | `print.set_bed_temp`. The flag the device layer passes is ignored |
| `command_set_nozzle()` | `print.set_nozzle_temp` with `extruder_index` 0; no control calls it, since the device page sends `print.set_nozzle_temp` for the tool it shows |
| `command_axis_control()` | `print.xyz_ctrl` for X, Y or Z with `axis`, `dir` and a positive `distance`, never `mode`. `dir` is the sign of the move in G-code coordinates, sent as the device layer gives it ([`print.xyz_ctrl`](../OPCP/opcp/05-commands.md#printxyz_ctrl)); the device page's Z buttons name the part that moves, so it turns their sign for a model the built-in printer data marks as a bed-slinger, whose head rises with Z. Axis `E` is refused locally: the extrude buttons send `print.set_extrusion_length` |
| `command_ams_refresh_rfid()` | `print.ams_get_rfid` with `ams_id` and `slot_id`; a negative id, or a flat index, is refused locally |
| `command_ams_select_tray()` | `print.ams_change_filament` with `target` alone; no control calls it |
| `command_xyz_abs()`, `command_auto_leveling()` | `print.gcode_line` `G90` and `G29`; no control calls them |
| `command_ams_calibrate()`, `command_start_camera()` | Refused locally, never sent |
| `command_get_auto_nozzle_mapping()`, `command_ams_switch_firmware()`, `command_ack_proceed()`, `command_dont_remind_next_time()` | Refused locally, never sent: Bambu-only commands owned by the BBL agent |

The device layer reads every report and builds every command the same way, whatever the agent. It still asks
which agent a printer has where the connection or the print start differs. When the printer-connected callback
reports a printer reached through the Cloud, it leaves the connect requests to an agent that sends its own
there (`MachineObject::printer_supports_feature("agent_sends_cloud_connect")`). Only the Orca agent's print
start carries a `filament_mapping` (`MachineObject::printer_uses_filament_mapping()`).

### What the agent sends and when

The table gives, for each OPCP command and for a few commands that OPCP does not define, whether OrcaSlicer
sends it to an Orca printer and what makes it do so. "Manifest" is the capability manifest's
`capabilities.flags`, "status" is `push_status`; which place each flag is read from is in [Capability flags](#capability-flags). The protocol's own gate of each
command is in the [command summary](../OPCP/opcp/05-commands.md#summary).

| Command | Sent | When |
| --- | --- | --- |
| `pushing.pushall` | Yes | Connect; the device layer's timers above; a diff it cannot apply for want of a base |
| `info.get_version` | Yes | Connect; re-requests; a change of `online.version`; `upgrade_state.dis_state` 3; the *Update* tab |
| `info.get_capabilities` | Yes | Connect; again until a usable reply arrives, and when status names a unit or tool the manifest does not describe ([Gating and lifetime](#gating-and-lifetime)) |
| `info.get_print_history` | Yes | The *Storage* tab's *History* view, with its filter, statuses, date range and paging ([The Storage tab](#the-storage-tab)) |
| `info.delete_print_history` | Gated | The manifest's `support_print_history_delete`: deleting selected jobs, a date range or every job from the *History* view |
| `pushing.start` | No | The device layer has no silence probe ([Timers and retries](#timers-and-retries)) |
| `print.pause`, `print.resume`, `print.stop` | Yes | Device page: pause while running, resume while paused, stop after a confirmation; `resume` and `stop` with `err` and `param` `"reserve"` from error-dialog buttons |
| `print.emergency_stop`, `print.motors_off` | Yes | The device page's *Emergency stop* and *Motors off* buttons ([The device page's own controls](#the-device-pages-own-controls)) |
| `system.uiop` | Gated | Dismissing the error dialog — its *OK* button or closing it — or the job-panel error, with the code shown, while status `print_error` is a fault ([The error dialog](#the-error-dialog)) |
| `print.clean_print_error`, `print.idle_ignore`, `print.ignore`, `print.buzzer_ctrl` | Gated | A button of the error dialog; the first three only while status `print_error` is a fault ([The error dialog](#the-error-dialog)) |
| `print.set_bed_temp` | Yes | Bed target on the device page |
| `print.set_nozzle_temp` | Yes | Nozzle target on the device page |
| `print.home` | Yes | Home on the device page, not while the Printer reports `home_state` `"homing"` ([Homing and print-option state](#homing-and-print-option-state)) |
| `print.set_fan` | Yes | A fan of the device page's fan panel, for the fans the manifest and the topology offer ([Capability flags](#capability-flags)) |
| `print.set_airflow` | Gated | Airflow mode and cooling-filter controls of the fan panel, while the manifest reports `support_airflow_control` and the mode is advertised, and the filter while it reports `support_cooling_filter` |
| `print.close_air_filt` | Gated | `support_air_purification` `1` or more, while status `stg_cur` is `66`: the stage text, after a confirmation |
| `print.set_extrusion_length` | Yes | The extrude buttons, for the current tool |
| `print.set_ctt` | Gated | `support_chamber_temp_edit` |
| `print.xyz_ctrl` | Yes | Jog of X, Y or Z |
| `print.gcode_line` | Yes | The device page's *Console* ([The device page's own controls](#the-device-pages-own-controls)) |
| `print.print_speed` | Yes | Speed menu |
| `print.print_option` | Gated | One flag per switch ([Capability flags](#capability-flags)) |
| `system.ledctrl` | Yes | Lamp switch, shown while status `lights_report` lists `chamber_light`; a toggle sends `chamber_light`, and then each of `chamber_light2`, `toolhead_light` and `work_light` that `lights_report` lists ([Temperatures, lights and parts](#temperatures-lights-and-parts)) |
| `print.calibration` | Yes | Calibration dialog while not printing; each step by its flag, the vibration step always |
| `print.extrusion_cali_get` | Gated | Status `cali_version` ≥ 0: each change of it reads the whole table in one request, or one per nozzle diameter from a Printer whose table does not fit a reply ([Calibration](#calibration)) |
| `print.extrusion_cali_del` | Gated | Status `cali_version` ≥ 0: deleting an entry of the result history |
| `print.extrusion_cali_set` | Gated | Status `cali_version` ≥ 0: editing the result history, and saving a pressure-advance result from the wizard ([Calibration](#calibration)). Below 0 nothing is sent |
| `print.extrusion_cali_sel` | Gated | Status `cali_version` ≥ 0: the slot settings' *PA Profile* ([Calibration](#calibration)) |
| `print.extrusion_cali`, `print.extrusion_cali_get_result` | Gated | The manifest's `support_pa_calibration`: the Flow Dynamics wizard's *Auto-Calibration* ([Calibration](#calibration)) |
| `print.flowrate_cali`, `print.flowrate_get_result` | Gated | The manifest's `support_flow_ratio_calibration`: the Flow ratio wizard's *Auto-Calibration* |
| `print.select_extruder` | Gated | `support_tool_select`: the device page's tool selector, not while a job is loaded, paused included |
| `print.refresh_nozzle` | Gated | `support_refresh_nozzle`: *Refresh* in *Printer Parts*, or an error-dialog button |
| `print.nozzle_rack_move`, `print.nozzle_rack_read`, `print.nozzle_rack_confirm` | Gated | The manifest's `support_nozzle_rack_control` and a rack in `capabilities.topology.nozzle_racks[]`: the nozzle-rack panel, shown only while both hold; its move, read and confirm controls send these commands instead of the Bambu legacy ones |
| `upgrade.upgrade_confirm` | Gated | *Update firmware* ([Firmware update](#firmware-update)), its retry after a failed update, or the forced-update prompt |
| `upgrade.consistency_confirm` | Gated | Status `upgrade_state.consistency_request`, or the manifest's `support_consistency_recovery` |
| `system.print_cache_set` | Gated | `support_save_remote_print_file_to_storage`, from the manifest or status; status `device.settings` reports the setting when present |
| `system.set_door_stat` | Gated | The manifest's `support_door_check`: the print options' *Open Door Detection*. Status `device.settings.door_open_check` reports the setting when present; without it the option shows the one this app last sent, off at first, and a refusal puts back the one before |
| `system.ext_cmd` | No in core | OrcaSlicer has no extension commands; a fork implementing an extension can call `MachineObject::command_opcp_extension()` |
| `print.project_file` | Yes | After a LAN upload; printing a plate of a stored project. `filament_mapping` only with `support_filament_mapping` |
| `print.gcode_file` | Yes | Printing a stored plain G-code |
| `files.space`, `files.list`, `files.metadata`, `files.delete` | Yes | The print and send path, and the *Storage* tab ([The Storage tab](#the-storage-tab)); `paths` instead of `path` when the manifest reports `support_files_batch` `true` and several files are asked for on a LAN session |
| `files.move`, `files.mkdir`, `files.rmdir` | Yes | The *Storage* tab's model view, until the Printer answers the command "unsupported command" |
| `print.ams_*`, `print.auto_stop_ams_dry` | Gated | The manifest's filament flags ([Gating](#gating-and-lifetime)); drying starts only for a unit whose topology entry gives it a dryer, within its range, and a tag read only for a unit whose entry has `rfid` `true` ([Units and slots](#units-and-slots)) |
| `camera.ipcam_record_set` | Gated | The camera settings' recording switch, shown while status `ipcam.ipcam_dev` is `"1"` or absent and `sdcard` is `true` |
| `camera.ipcam_resolution_set` | Gated | `support_1080dpi` and more than one `ipcam.resolution_supported` value |
| `camera.ipcam_cap_pic_set` | Gated | Status `ipcam.cap_pic`: the print options' *Print Status Snapshot* switch, turned on after a confirmation that the pictures go to the cloud |
| `camera.ipcam_timelapse` | Gated | The camera settings' *Timelapse* switch, shown for an OPCP Printer whose manifest or status offers `support_timelapse` and that reports a camera; a print also says whether it records a timelapse with its own `timelapse` option ([A LAN print](#a-lan-print)) |
| `camera.ipcam_get_media_info`, `camera.ipcam_delete_oldest_timelapse` | Gated | `support_timelapse`, from the manifest or status: before a print that records a timelapse, from the print dialog while its *Timelapse* option is on, or from the *Storage* tab while status `ipcam.timelapse` is `"enable"`, and the deletion on the user's yes ([A LAN print](#a-lan-print)) |
| `xcam.xcam_control_set` | Gated | `support_ai_monitoring`, `support_first_layer_inspect`, `support_build_plate_marker_detect`, and the manifest's flag for each other detector: `support_xcam_pileup_detector`, `support_xcam_clump_detector`, `support_xcam_airprint_detector`, `support_xcam_plate_offset_switch`, `support_xcam_fod_check`, `support_xcam_model_movement_check`; `spaghetti_detector` follows the Bambu translation's `support_xcam_spaghetti_detector` |
| `system.get_access_code` | No | — |
| `pushing.hibernate`, `pushing.awake`, `system.set_update_policy`, `system.get_settings`, `info.get_macros` | No | Cloud-only commands |
| `print.skip_objects` | Gated | The manifest's `support_skip_objects`, while a sliced project prints: the job panel's *Skip* ([Skipping objects](#skipping-objects)) |
| `print.back_to_center` | No | Not in OPCP: Home sends `print.home` |

### Commands outside OPCP

The device layer is shared with the Bambu agent, so some controls build commands that OPCP does not
define or keeps outside its levels ([Commands outside the levels](../OPCP/opcp/05-commands.md#commands-outside-the-levels)).
An OPCP Printer meets these of them:

- `print.select_extruder` goes only to a Printer whose manifest reports `support_tool_select`, which the
  agent gates like the manifest's other flags ([`print.select_extruder`](../OPCP/opcp/05-commands.md#printselect_extruder)).
- The commands OPCP keeps outside its levels that a Printer offers through a manifest flag go only while
  the flag says so: `print.extrusion_cali` and `print.flowrate_cali` with their result requests from the
  wizard's *Auto-Calibration*, and `system.set_door_stat` from the door option. Each follows the latest
  manifest, so a Printer that pushes a new one changes them without a reconnect. `print.extrusion_cali_sel`
  goes while status `cali_version` is 0 or more, like the table's other commands
  ([Calibration](#calibration)).
- The `nozzle_blob_detect` and `air_print_detect` fields of `print.print_option` go to an OPCP Printer only
  while its manifest reports `support_nozzle_blob_detect` and `support_air_print_detect`, and
  `air_purification` only with a level its `support_air_purification` offers. The smart clumping form
  `nozzle_blob_detect_v2` never goes, and its switch is not shown
  ([`print.print_option`](../OPCP/opcp/05-commands.md#printprint_option)).
- The nozzle-rack panel and its controls are shown only while the manifest reports
  `support_nozzle_rack_control` and the topology lists a rack. The move, read and confirm controls send
  `print.nozzle_rack_move`, `print.nozzle_rack_read` and `print.nozzle_rack_confirm`, which the agent
  gates on the same flag; a translated Bambu manifest also reports `support_nozzle_auto_mapping` for a
  Printer with a rack, so the send dialog's printer-side auto nozzle mapping is skipped for an OPCP Printer
  that does not offer it.
- The remaining device-layer commands outside the protocol are Bambu-only. The device layer asks the
  owning agent for them, and the Orca agent refuses them locally instead of sending a command a Printer
  would answer `-19` ([Commands outside the protocol](../OPCP/opcp/05-commands.md#commands-outside-the-protocol)).

### The device page's own controls

The device page offers an OPCP Printer three controls that no other printer has. The first two grey out once
the Printer answers their command "unsupported command" ([Replies and refusals](#replies-and-refusals)):

- **Emergency stop** sends `print.emergency_stop` at once, without a question, since a person reaching for
  it has no time for one. While the Printer takes the command, it is enabled whenever the Printer is
  connected, a running job included
  ([`print.emergency_stop`](../OPCP/opcp/05-commands.md#printemergency_stop)). When the Printer
  refuses it for another reason, the app says that the Printer may still be running.
- **Motors off**, below the jog wheel, sends `print.motors_off`. It is disabled while a job is preparing,
  printing or paused, which a Printer refuses because a paused job could not resume at its place
  ([`print.motors_off`](../OPCP/opcp/05-commands.md#printmotors_off)).
- **Console** opens the *G-code Console*, which shows what the Printer prints and the commands its clients send
  ([Console output](../OPCP/opcp/04-status-reporting.md#console-output)), with the refusals of those sent from it.
  Every OPCP Printer has it, since nothing in OPCP tells whether a Printer reports its console.

The console window belongs to one printer and closes when another is selected:

- What the user types or pastes goes as one `print.gcode_line`, each non-blank line ended with `\n`, so a
  pasted script runs whole ([`print.gcode_line`](../OPCP/opcp/05-commands.md#printgcode_line)). A refusal shows
  in the log with the Printer's reason and raises no notice. The input takes text only while the Printer is
  connected and takes the command.
- The log shows entries: what was printed or sent in one go, one line or several, so a pasted script is one entry
  too. Each has one local time and one mark. All commands look the same, whichever client sent them, and the other
  entries have their colour from their `lvl`. An entry's further lines stand under the first, brought there by
  spaces, so that they also line up in copied text and on macOS, which ignores the indents of a text control. A row
  with the date stands above each day's entries, so an old error is not taken for a new one. The text is shown as it
  is, never as markup.
- *Hide temperatures*, on at first, leaves out the temperature reports a Printer prints every second while it
  heats, and with them its answer to `M105`. The console knows them by the start of their text (`B:`, `C:`, `T:`
  or `T0:` and a number), and every line of an entry has to be one, since an answer can begin with a temperature.
  An entry at `error` or `warning` always shows, and so does a command. *Show source*, on at first, adds a column
  that tells what comes from the firmware, from the Printer's own service and from a client.
- *All* and *Errors* beside the filter field swap between every entry and error entries only. The filter keeps
  entries whose text contains what is typed and highlights each match in the log. *Copy* puts the log as shown on
  the clipboard. *Clear* empties the window without touching the Printer's console: entries already in the device's
  console stay hidden for that Printer until the app exits, across closing and reopening the window, and only
  later entries show. The view and switches are kept for the app's lifetime; the filter lasts for the window.
- The window reads the console four times a second and draws what came in together, so its cost does not grow
  with the number of reports. While the user has scrolled up or selected text, new entries wait, so that the text
  they read or copy stays in place.

### Replies and refusals

The agent does not wait for replies ([The send path](#the-send-path)), but the device layer reads every
reply to the app's own commands, those whose `sequence_id` is in the app's band
([Reply fields](../OPCP/opcp/03-message-envelope.md#reply-fields)):

- A refusal of a command the user asked for (job control, motion, temperatures, fans, the lamp, filament,
  calibration-table and print-option controls, a print start, a tool switch) shows the Printer's `reason`
  in a notice, or a generic notice when it gives none. Temperature conditions use `err_code`, not the
  command's `result`. A refused home has its own text, and a refused tool switch also leaves no switch
  pending, so the selector offers the tools again. Another client's refusals raise no notice.
- A reply's `err_code` describes a device condition independently of the command's `result`.
  A level `D` condition uses a notification, never the error dialog, on success or failure. The
  command's outcome still controls its state changes and refusal handling, without a second
  notification for the same reply.
- Other nonzero `err_code` values use the error dialog unless the catalogue suppresses the entry.
  The command's failure can also be shown as supplementary detail. For an OPCP Printer the
  command-error dialog sends nothing: its buttons only close it, apart from those that open
  another page, and closing it sends no `system.uiop`.
- A refused `system.print_cache_set` or `system.set_door_stat` puts its switch back. Status
  `device.settings` reports either setting when the Printer provides it and updates it after the 3 s
  hold. A camera setting's switch takes a reply's value only from a successful reply.
- `-19` with the `reason` "unsupported command" records the command for the session as one the Printer does
  not implement. OPCP gives such a command `-19` ([Unknown fields and forward
  compatibility](../OPCP/opcp/03-message-envelope.md#unknown-fields-and-forward-compatibility)) but no
  `reason` of its own, so OrcaSlicer goes by the wording that Printers use, and a refusal worded otherwise
  counts as an ordinary one. *Emergency stop* and *Motors off* then grey out, and the refusal of a press in
  this app is told, since the person who pressed must know that nothing happened. The
  *Storage* tab's folder and move actions and its *History* view hide instead of telling it. The
  *Console* stays, to show what the Printer prints, and takes no more input. A command that a manifest flag
  offers is not hidden this way: the flag decides, and a refusal of it is told like any other. Any other `-19`
  is an ordinary refusal, since a Printer that implements a command may still refuse it for another reason, as
  it refuses skip objects while no job runs. Each LAN session that comes up offers the recorded commands again.

## Reading status

### The inbound path

The agent processes each message from either session before forwarding it to the device layer:

1. A matching `files` reply settles the file request. Ordinary successes are consumed; request failures
   and replies with a device condition are also presented as request diagnostics.
2. A `push_status` from the selected LAN printer updates the agent's camera state from
   `ipcam.streams` and its orientation ([Camera](#camera)).
3. Every usable `get_capabilities`, a reply or one the Printer pushed, replaces the capability cache,
   and a `push_status` can make the agent request the manifest again
   ([Gating and lifetime](#gating-and-lifetime)).

A message the agent cannot place is dropped before these steps: one that carries more than one of OPCP's
namespaces, since nothing tells which command it answers, and a `push_status` without an integer `msg` of 0
or 1, since nothing tells what to merge it into ([Envelope](../OPCP/opcp/03-message-envelope.md#envelope),
[`print.push_status`](../OPCP/opcp/04-status-reporting.md#printpush_status)). A message that is
not a JSON object goes on to the device layer, which repairs bad UTF-8 before it reads one.

Messages are handed to the device layer on the UI thread. LAN messages from a session that has since been
replaced are dropped.

`MachineObject::parse_json()` is the single entry for the reports and replies of every printer, and it reads
OPCP only: an agent whose printer speaks something else has converted the message before ([Message and command
flow](printer-agent.md#message-and-command-flow)). The units, tools and nozzles have parsers of their own
(`DevFilaSystemParser::ParseOpcp`, `ExtderSystemParser::ParseOpcp`, `DevNozzleSystemParser::ParseOpcp`),
described in [Multi-extruder and multi-AMS device control](multi-extruder-ams.md). Bambu's packed
`home_flag`, `cfg`, `fun`, `aux` and `stat`, which OPCP does not define, are ignored.

### The merged status document

The device layer keeps one merged document per printer
([Full snapshots and diffs](../OPCP/opcp/04-status-reporting.md#full-snapshots-and-diffs)). A report
with `msg` 0 replaces it and a report with `msg` 1 is merged into it; a report without `msg`, or with any
other value, `"0"` and `"1"` as strings included, is dropped. A diff that arrives before the session's first
full snapshot has no base: it is discarded and asks for `pushing.pushall` at once, and the request's 3 s gap
keeps the diffs that follow from asking again before the snapshot can arrive. Fields absent from a later full
snapshot keep their last parsed value, except storage (`sdcard`), which then reads as no storage, the layer
total, the queue position and the lights ([Temperatures, lights and parts](#temperatures-lights-and-parts)).
`device.storage.print_medium` is cleared when a full snapshot leaves out `device.storage`, and
`device.storage.removable_state` refines the storage state (`error` and `read_only`) for removable
media while `sdcard` remains the authority for whether the `gcodes` root is usable.

The slot group, `ams` and `vir_slot`, is the one exception: a diff
that carries either key first drops both from the merged document, so the group is replaced
whole and a key the new group leaves out, such as `ams.cfs` after a feeder is removed, is gone
([The slot group](../OPCP/opcp/06-filament.md#the-slot-group)).

`console` is no part of the merged document: its entries are a history, and from the merged document every later
diff would seem to print them again. The device layer moves them out of each report into the printer's
[`DevConsole`](../../src/slic3r/GUI/DeviceCore/DevConsole.h) before it merges the rest
([Console output](../OPCP/opcp/04-status-reporting.md#console-output)):

- Entries are only ever added at the end, so the window only ever has to add what is new. A diff has new entries
  only. A full snapshot, which comes whenever any client connects, repeats the latest ones in their order, so those
  after the newest one the console has are added, such as those of the time the connection was down. All are when it
  has none of them, as after a restart of the Printer. An entry has no id, so it is known by its time, text, level
  and source.
- Entries that arrive before a session's first full snapshot are passed over. The snapshot has them too, after
  those that the console missed while the connection was down, which they would otherwise hide.
- The console keeps the latest entries that make up 2000 lines, also while its window is closed. The bound is in
  lines because they are what the window has to draw.
- A command sent from the window shows at once. When the Printer lists a command with the same text, that entry takes
  its place, so the command shows once. The window does not draw it again for that: it shows this computer's time
  until the log is next written anew, and the Printer's from then on.
- Of several equal commands the latest is taken. Otherwise one that the Printer never listed, because it was lost on
  its way, would get the time of the next, and so would every one after it. A command that was refused, or that could
  not be sent, is not listed, so an equal one listed later is another command.
- A Printer need not list commands. One that it does not list stays as it was sent, with this computer's time.
- A diff that carries `console` beside changed state is read as any other once the entries are taken out.
- A diff that holds nothing but `console` ends there: it needs no base, asks for no full snapshot and is not read
  as state. A setting the user just changed is held for a number of parsed reports, which ten such diffs a second
  would use up at once. It still shows that the Printer is online.

Fields are read with typed reads: a field of the wrong JSON type ends the parse of its block, and an
error in the box list also skips the external slots parsed after it. `t_utc` is envelope metadata,
not printer state: it is read from the incoming frame only (never from restored status) to update
timing and delay bookkeeping and is stripped before the status document is merged, so a report
without it is timed on arrival
([Timestamps](../OPCP/opcp/03-message-envelope.md#timestamps)). A Printer's `net.info` addresses
replace the stored device address in turn.

### Homing and print-option state

The device layer reads the axes a printer reports homed and its print-option settings from the merged
document on every report
([Homed axes and print options](../OPCP/opcp/04-status-reporting.md#homed-axes-and-print-options)).

- **Jogging.** Once a printer has sent `homed_axes`, the jog buttons ask the user to home an X, Y or Z
  axis whose letter is missing instead of moving it, also when the value is `""`. While a job is paused
  they offer no homing for Z, which a Printer then refuses, and tell the user Z cannot be homed. For a
  printer that has never sent `homed_axes` every axis counts as homed, so it is jogged without a prompt and
  refuses the move itself if it must.
- **Switches.** Each `print_options` key sets the *Print Options* or *AMS Settings* switch of its
  `print.print_option` field. The step-loss, prompt-sound, tangle, blob, idle heating, auto-refill,
  air-printing and purification switches ignore their key for 3 s after the user changes them, so a
  report sent before the printer applied the change does not flip the switch back. A missing key, one that
  is not a boolean, or an `air_purification` that is not an integer from 0 to 2, leaves its switch as it is.
- **Home.** `home_state` follows a `print.home`: while it is `"homing"` the Home button sends nothing,
  and a change from `"homing"` to `"failed"` shows a notice once. A refused `print.home` shows the
  Printer's `reason`.

The device page, the send and print dialogs and the calibration pages treat a printer as ready once it
has sent a full snapshot and an `info.get_version` reply with at least one module, the answers to two of the
[handshake](../OPCP/opcp/02-lan-connection.md#handshake) requests. An `info.get_version` reply replaces the
module list ([Version reporting](../OPCP/opcp/04-status-reporting.md#version-reporting-infoget_version)). A
module whose `sw_ver` is empty makes the device layer request the version again, and so does a module other
than `ota` and `xm` without `sn`, which OPCP leaves optional. A reply with a negative `result` ends that and
keeps the list the Printer gave before, so a Printer that once reported its modules stays ready.

### Temperatures, lights and parts

- The chamber temperature is shown once status has carried `chamber_temper`
  ([Temperatures](../OPCP/opcp/04-status-reporting.md#temperatures)).
- `lights_report` lists every light the Printer reports ([Fans, speed and
  lights](../OPCP/opcp/04-status-reporting.md#fans-speed-and-lights)). The lamp switch is shown only while it
  lists `chamber_light`, and reads that light's `mode`; a status without the list, or with a list that
  leaves `chamber_light` out, has no chamber light to switch, and the light reads off. A toggle sets
  `chamber_light`, and `chamber_light2` with it only when the list names it, since a Printer without that
  light refuses it ([`system.ledctrl`](../OPCP/opcp/05-commands.md#systemledctrl)). `toolhead_light` and
  `work_light` go with them in the same way. The Bambu translation passes on only the chamber lights, so the
  switch leaves a Bambu printer's work light alone.
- The tool selector is offered only while the manifest reports `support_tool_select`, and not while a job
  is loaded, paused included, since a job that resumes on another tool is spoiled
  ([`print.select_extruder`](../OPCP/opcp/05-commands.md#printselect_extruder)).
- *Printer Parts* lists a row for each reported tool, with its nozzle's type, diameter and flow, and one for
  each spare nozzle, a nozzle `device.nozzle` lists that no tool's `hnow` names ([Nozzle
  status](../OPCP/opcp/04-status-reporting.md#nozzle-status)). The rows are read-only: the dialog asks the
  user to change nozzle settings on the Printer, and its *Refresh* sends `print.refresh_nozzle` while the
  Printer reports `support_refresh_nozzle`.
- The translated Bambu status projects flat nozzle reports as canonical `material` and `flow_class` fields
  beside the four-character `type`: canonical material names map to `material`, while legacy `flag3` flow
  bits (`bit_value(flag3, 10, 3)`) `0` and `1` map to `standard` and `high_flow` and the matching `S`/`H`
  type code. Other flow values omit `flow_class` and use a material-only type; an absent `flag3` also leaves
  the flow unreported. Valid raw nested `device.nozzle.info[]` `material` and `flow_class` fields pass
  through, and the emitted `type` is normalized so it neither contradicts explicit fields nor asserts flow
  when only material is known. When normalization cannot keep the original type's flow, or the original is
  `tpu_high_flow`/`e3d_high_flow`, the derived canonical `flow_class` is emitted; explicit `flow_class` is
  preserved verbatim. The OPCP nozzle parser validates those fields, lets them override the type code,
  starts canonical entries with unknown flow so material-only types do not inherit standard, treats `null`
  as unknown without inference, and counts a non-null `flow_class` toward flow-type support. Material-only
  types without a `flow_class` and unfamiliar non-empty `flow_class` values stay unknown but act as flow
  wildcards in matching and Send nozzle validation; explicit `null`, `N/A` and invalid types still block.

### The error dialog

A level `D` `print_error` uses a notification rather than the error dialog or job-panel error.
The device layer attempts one notification when the code first appears or changes, and a clear
allows the same code to be reported again. Matching reply and status notices are combined in either arrival order. Status notifications
follow the app's existing selected-printer and pending-notice rules.

For other conditions, the device layer records every change of the reported `print_error` identity as it arrives: `MachineObject::m_print_error_episode` advances on a new code, a clear, or a change to another code, and on nothing else. The Device page compares that episode with the one it last presented, so a fault that clears and comes back as the same code while the page was hidden still opens the error dialog once when the page is shown. The cancel code `0x0300400C` reports a cancelled job, not a fault.
The device layer retains a numeric error without narrowing it; other values are carried as raw
identities. The dialog and job panel show the code or raw value. A raw status error offers only
navigation and dismissal, not printer actions.

The `print.clean_print_error`, `print.idle_ignore` and `print.ignore` buttons, and the `system.uiop`
`close` sent when dismissing the dialog or job-panel error, go only for the numeric fault still shown
in status, so a cleared or changed fault is not dismissed again. *OK* also sends
`print.clean_print_error`. A command reply can open a separate error dialog; for an OPCP Printer that
dialog sends no printer action ([Replies and refusals](#replies-and-refusals)).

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
`upgrade.upgrade_confirm`. `force_upgrade` makes the print dialog refuse and the *Update* tab ask the user to
confirm the update. A finished update is shown as failed for `UPGRADE_FAIL`, `DOWNLOAD_FAIL`, `FLASH_FAIL`
and `PRE_FLASH_FAIL`, and for a nonzero `err_code` while the status is not `UPGRADE_SUCCESS`, since a Printer
that reports only `dis_state` leaves the status stale
([Firmware and upgrade](../OPCP/opcp/05-commands.md#firmware-and-upgrade)). Retrying a failed update
sends `upgrade.upgrade_confirm` again, since a Printer updates only to the version it offers. The agent
never sends a firmware image or URL, which no OPCP message carries. Beside the printer and its
accessories, the tab lists every other module the Printer marks `visible`, under its display name or the
name it reports it by ([`info.get_version`](../OPCP/opcp/05-commands.md#infoget_version)).

## The capability manifest

### Gating and lifetime

The agent keeps one manifest per device and gates commands on its flags in `capabilities.flags`, by the
[gates](../OPCP/opcp/04-status-reporting.md#command-gating) of OPCP's
[command summary](../OPCP/opcp/05-commands.md#summary): `support_fms` for the feeder
commands (`print.ams_change_filament`, `print.ams_control`, `print.ams_user_setting`, `print.ams_get_rfid`,
`print.auto_stop_ams_dry`), `support_filament_slots` for `print.ams_filament_setting`,
`support_filament_mapping` for `filament_mapping` on a print start, `support_remote_dry` for
`print.ams_filament_drying`, `support_air_purification` for `print.close_air_filt`,
`support_tool_select` for `print.select_extruder`, `support_files_batch` for `paths` on `files.metadata`
and `files.delete`, `support_print_history_delete` for `info.delete_print_history`, and the job options a
print start carries ([A LAN print](#a-lan-print)). Only a JSON `true` opens a gate, or for a level flag a level of `1` or more, so
an absent or `null` flag keeps it shut. The commands outside OPCP's levels that a manifest flag offers are
gated in the device layer ([Commands outside OPCP](#commands-outside-opcp)), and so is the timelapse storage
check, which reads `support_timelapse` from status as well as from the manifest. Every other command goes without a gate, and a
Printer refuses one it does not implement. A reply with `result` `0` is usable and replaces the cache; a
failed one advertises nothing and changes nothing
([Manifest lifetime](../OPCP/opcp/04-status-reporting.md#manifest-lifetime)). `protocol_version` and
`schema_version` are not read.

The agent keeps one manifest request in flight per printer. It sends one at connect, and another on the
first report 10 s after the last request while no usable reply has arrived, because a request goes at most
once and its reply can be lost; 10 s is the time a Printer has to reply
([Ordering and timeouts](../OPCP/opcp/03-message-envelope.md#ordering-and-timeouts)). A failed reply does not
end that wait, so a Printer that cannot build its manifest yet is asked every 10 s rather than on every
report. A Printer pushes its whole manifest unasked, without a `sequence_id`, whenever anything in it
changes, a flag, the model, the topology or an extension, before any status that depends on it; every usable manifest replaces the cache and the device
layer's fans, units and extensions, and a pushed one leaves a request in flight waiting for its reply. The agent also
asks again when status names a unit in `ams.ams[]`, or a tool in `device.extruder` when the topology lists
its tools, that the manifest does not describe: once for each such unit or tool, so a Printer that never
describes it is not asked on every report, and again only after a manifest described it and a later one
dropped it ([Manifest lifetime](../OPCP/opcp/04-status-reporting.md#manifest-lifetime)).

The cache is forgotten when the agent connects to a printer, disconnects, loses the LAN or the Cloud
session, unbinds a printer, or changes the Cloud selection or transport. Until the next reply every gated
command is refused and `print.set_bed_temp` is sent.

The agent reports the `printer_files` feature through `supports_feature` for every printer and
implements the typed `IPrinterFileOperations` contract over OPCP: the *Storage* tab attaches the
device's `IPrinterFileOperations` implementation directly to `PrinterFileSystem`
([The Storage tab](#the-storage-tab)). The feature is not a file-route selector. Python printer-agent
plugins implement the same `IPrinterFileOperations` contract through their `PrinterAgentBase.files_*`
hooks, report the hooks they implement through `file_capabilities()`, and may report `printer_files`
to opt into the print-history and timelapse-space storage actions.

### Capability flags

The device layer reads the flags of [Capability flags](../OPCP/opcp/04-status-reporting.md#capability-flags)
from two places, and each writes the device's flags when it is parsed: the manifest's `capabilities.flags`
when a usable manifest arrives, and the `support_*` fields of the merged status document on every report. An
Orca agent's manifest is sent whole (`whole_capability_manifest`), so each usable one replaces every flag the
device layer takes from a manifest; a flag it leaves out or sends as `null`, which OPCP calls unknown, reads
`false` ([Manifest lifetime](../OPCP/opcp/04-status-reporting.md#manifest-lifetime)). A translated manifest
from another agent changes only the flags it carries, keeping the rest. The status fields
of the merged document are read again right after it, so a flag present in both the manifest and `push_status`
ends up with the `push_status` value, as a gate that takes either expects
([Summary](../OPCP/opcp/05-commands.md#summary)). In status an absent or `null` flag keeps the value the
device has. The fan flags are the manifest's alone.

| Flags | Read from | What they change in OrcaSlicer |
| --- | --- | --- |
| `support_send_to_sd` | Manifest, status | *Send to printer storage*; without `true` the send dialog refuses |
| `support_bed_leveling` | Manifest, status | A level. Bed-levelling step of the Calibration dialog, and the print dialog's *Auto Bed Leveling* option ([A LAN print](#a-lan-print)) |
| `support_chamber` | Manifest, status | The high-temperature filament notice asks the user to close the door |
| `support_chamber_temp_edit` | Manifest, status | Editable chamber target within the range |
| `support_aux_fan` | Manifest | The auxiliary fan control |
| `support_chamber_fan` | Manifest | The chamber fan control |
| `support_airflow_control`, `support_cooling_filter` | Manifest | Airflow mode controls and the cooling-filter toggle. A translated Bambu manifest derives `support_airflow_control` from advertised modes and `support_cooling_filter` from legacy fun bit 46; an explicit native manifest value wins |
| `support_timelapse` | Manifest, status | Timelapse indicator beside the camera; the print dialog's *Timelapse* option, and the timelapse storage check before a print ([A LAN print](#a-lan-print)) |
| `support_first_layer_inspect`, `support_ai_monitoring`, `support_build_plate_marker_detect`, `support_auto_recovery_step_loss` | Manifest, status | Their *Print Options* switches. The *Print Options* button shows while the dialog has any option to show. A status `xcam` without `buildplate_marker_detector` clears the marker flag. A translated Bambu manifest takes `support_ai_monitoring` from the report's own flag, else from the printer's model file for its firmware |
| `support_prompt_sound`, `support_filament_tangle_detect` | Manifest, status | Their *Print Options* switches |
| `support_save_remote_print_file_to_storage` | Manifest, status | The print-cache switch of *Print Options* |
| `support_idle_heating_protection` | Manifest | The *Safety Options* idle heating protection switch, sent as `print.print_option` `idle_heating_protection` `0` or `1`, with the setting read back from status `print_options.idle_heating_protection` |
| `support_filament_setting_while_printing` | Manifest | Slot editing while a job runs, with `support_filament_slots` ([Filament](#filament)) |
| `support_filament_change_abort` | Manifest | The filament-change *Stop* button; when the manifest does not report it, the earlier fallback applies: `print.ams_control` support or the model profile |
| `support_manual_multicolor`, `support_filament_32_colors` | Manifest | The slot editor's multi-colour fields (`cols` and `ctype`) and the 32-colour filament limit |
| `support_pa_profile_mode`, `support_external_change_assist` | Manifest | The print dialog's pressure-advance profile scope and multi-colour-with-external options; the start carries `pa_profile_mode` and `external_change_assist` |
| `support_lidar_calibration`, `support_motor_noise_cali` | Manifest, status | Calibration steps (bits 0 and 3) |
| `support_nozzle_offset_calibration`, `support_high_tempbed_calibration`, `support_clump_position_calibration` | Manifest, status | Calibration steps (bits 4, 5 and 6). `support_nozzle_offset_calibration` is a level, which also offers the print dialog's *Nozzle Offset Calibration* option ([A LAN print](#a-lan-print)) |
| `support_filament_backup`, `support_update_remain` | Manifest, status | *AMS Settings* switches |
| `support_1080dpi` | Manifest, status | Resolution switch |
| `support_cloud_print_only` | Manifest, status | A print to a Cloud printer skips the LAN upload attempt |
| `support_user_preset` | Manifest, status | User filament presets in the slot-edit, history and drying dialogs |
| `support_refresh_nozzle` | Manifest, status | Nozzle refresh of the *Printer Parts* dialog |
| `support_nozzle_rack_control` | Manifest | The nozzle-rack panel, its move, read and confirm controls, and `print.nozzle_rack_move`, `print.nozzle_rack_read` and `print.nozzle_rack_confirm` |
| `support_xcam_refined_detectors` | Manifest (Bambu translation) | Keeps the Bambu refined-detector rule that hides the AI monitoring row once the printer reports `xcam.cfg`; OPCP Printers keep the AI monitoring row under `support_ai_monitoring` |
| `support_xcam_spaghetti_detector` | Manifest (Bambu translation) | The *Spaghetti Detection* row of *Print Options*, sent as `spaghetti_detector` and read back from the `spaghetti_detector` and `spaghetti_detector_sensitivity` the translation puts in status `xcam` |
| `support_nozzle_auto_mapping` | Manifest (Bambu translation) | Printer-side auto nozzle mapping of the send dialog; when absent, no `get_auto_nozzle_mapping` request is sent |
| `support_pa_calibration`, `support_flow_ratio_calibration` | Manifest | The Flow Dynamics and the Flow ratio wizard's *Auto-Calibration* ([Calibration](#calibration)). `support_pa_calibration` is a level, which also offers the print dialog's *Flow Dynamics Calibration* option ([A LAN print](#a-lan-print)) |
| `support_door_check` | Manifest | The *Print Options* door option and `system.set_door_stat` |
| `support_skip_objects` | Manifest | The job panel's *Skip*, while a sliced project prints ([Skipping objects](#skipping-objects)) |
| `support_tool_select` | Manifest | The device page's tool selector and `print.select_extruder` |
| `support_files_batch` | Manifest | `paths` on `files.metadata` and `files.delete` on a LAN session ([The Storage tab](#the-storage-tab)) |
| `support_print_history_delete` | Manifest | The *History* view's deletion controls and `info.delete_print_history` |
| `support_print_all`, `support_print_without_sd` | Status | Print all plates; the storage check for prints not over the LAN |
| `support_tunnel_mqtt`, `support_ams_humidity`, `support_command_ams_switch` | Manifest, status | Nothing |
| `support_flow_calibration`, `support_auto_flow_calibration` | — | Not read: OPCP reserves them |
| `support_nozzle_blob_detect` | Manifest | The *Print Options* nozzle clumping switch |
| `support_air_print_detect` | Manifest | The *AMS Settings* air-printing switch |
| `support_air_purification` | Manifest | A level. `1` or more: the *Print Options* switch to purify the chamber air when a print ends, and the offer to stop the purification described below; `2`: also the switch's choice of filtering inside or exhausting outside. An older manifest's `true` counts as `1` |

The fan panel sets a fan with `print.set_fan`, the fan's index and the speed in percent, and offers these fans
([`print.set_fan`](../OPCP/opcp/05-commands.md#printset_fan)): the auxiliary and chamber fans (2 and 3)
when the manifest's flag for each, above, is `true`, and the part-cooling fan unless the current tool's
`part_fan` in the manifest's `topology` is `false`, each tool's entry matched by its `id`; an id past the
listed tools or past T14 is ignored.

The panel's airflow modes come from status `device.airflow` (`mode`, `modes`, `parts` and
`cooling_filter_enabled`), which only tells the state: the mode can be changed while the manifest reports
`support_airflow_control` and the mode is one status `device.airflow.modes` advertises, and the cooling
filter while it reports `support_cooling_filter`, in cooling mode. The manifest's `capabilities.airduct`
is not read.

The translated Bambu status keeps the legacy `device.airduct` airflow modes and projects the cooling
`subMode` (`1` filter on, `0` off) as `device.airflow.cooling_filter_enabled`, omitting it in other modes
or when `subMode` is absent or invalid. A translated Bambu manifest derives `support_airflow_control` from
the advertised modes and `support_cooling_filter` from legacy fun bit 46, unless an explicit native manifest
flag overrides each. After a print, while the Printer reports stage `66`, the stage text reads
"Purifying the chamber air" and, when the manifest reports `support_air_purification` `1` or more, offers to
stop the purification.

### Extensions

An extension adds data, capabilities or commands of its own under a single name
([Extensions](../OPCP/opcp/12-versioning.md#extensions)). Its capabilities stand in the top-level
`extensions` object of the capability manifest, **beside** `capabilities`, and its live state in the
`extensions` object of `print.push_status`.

- `MachineObject` keeps the manifest entries and the live state separately. A usable manifest replaces
  the whole list and drops the state, replies and pending requests of any extension it no longer lists;
  a failed manifest changes nothing. `OrcaPrinterAgent` treats extension fields as unknown fields and
  ignores them.
- Status `extensions` merges like any other object: a diff may carry one extension and one key inside it,
  and omitted keys keep their value. A full snapshot replaces the state. Status is read independently of
  the manifest's list; extensions the manifest does not list are not exposed once it arrives.
- `MachineObject` exposes `opcp_extension_names()`, `opcp_extension_capabilities()`,
  `opcp_extension_state()`, `opcp_extension_reply()` and `command_opcp_extension()` for an extension
  implementation to read state and send actions. `command_opcp_extension()` checks the name, action
  and manifest listing before sending.
- A `system.ext_cmd` reply repeats the extension's `name` and `action` and carries the extension's own
  result fields. Replies are matched to OrcaSlicer's own pending requests by `sequence_id`; the pending
  request names the extension and action, so a malformed echo cannot move the reply to another extension.
  Replies are kept apart from status state: a success reply does not update extension state; only
  `print.push_status` does.
- OrcaSlicer's core defines no extension of its own. A printer maker, plugin or fork that adds one
  reads its manifest and state entries through these APIs and sends its actions with
  `command_opcp_extension()`; unknown extensions are ignored. Each extension's manifest and state
  entries are arbitrary JSON owned by that extension, and the core keeps no list of known extensions.

## Filament

The device page shows the box slots from `ams` and one external slot per reported tool from `vir_slot`
([Filament system](../OPCP/opcp/06-filament.md)), each tool's spool holder `255 − n` for tool `n` ([External
spool slots](multi-extruder-ams.md#external-spool-slots)). A report's `vir_slot` replaces the spool holders
whole, so one it leaves out is removed, as when the Printer moves to the one-tool report of more than 15
tools. A filament preset's `filament_printable` mask and extruder compatibility describe a printer preset's
extruders. Setting a slot, sending a print and calibrating check them only when the printer has several tools
and its preset says with `physical_extruder_map` which extruder each tool is
(`DevFilaBlacklist::preset_extruder_index()`); otherwise they accept any filament on any tool. Most filament
controls stay shown when a feature is off, and the command is refused when the user acts, with the "not
supported" dialog; the tag re-read button, the step panel's *Stop* and *Done* and the drying window's *Stop*
follow the Printer's state instead, as below.

A slot edit sends `print.ams_filament_setting` with `setting_id` (the chosen preset's, or empty when it has
none), and with `tray_id` 254 for an external slot. The page shows the new colour at once and ignores the edited box slot in the next three
status frames, so a report sent before the Printer applied the edit does not put the old record back; the
edit's reply updates the addressed slot's metadata, colour and temperature range and re-arms its hold,
while a refusal leaves the old record and is told like any other. An external slot is also taken from the
next frame. While a job runs a slot can be edited once the manifest reports `support_filament_slots` and
`support_filament_setting_while_printing`.
The dialog takes a filament's per-nozzle values, its temperature range among them, from the installed
printer preset of the Printer's model, or of the selected printer profile's model when the Printer's
model id names no installed model. A slot whose `tag_uid` holds any non-zero digit is read-only and its
edit sends nothing ([Slot editing](../OPCP/opcp/06-filament.md#slot-editing)).

Loading sends `print.ams_change_filament` with the slot's pair, the tool in `extruder_id`, and the
temperature hints `curr_temp` and `tar_temp`: for a spool holder both the middle of its own nozzle range,
for a box slot the middle of the range of the slot the current tool holds and of the target slot's, and
both -1 when either is missing or has no range. A slot reported empty, a spool holder included, has Load
disabled ([Empty, unknown and unconfigured slots](../OPCP/opcp/06-filament.md#empty-unknown-and-unconfigured-slots)).
The tool is the one the slot reaches: a spool holder's own tool, or for a unit's lane the tool its topology
entry names, preferring a switched unit's current route and then the current tool when the lane reaches
several. Only a tool the Printer
reports takes a load, so on a Printer with more than 15 tools a lane that does not reach tool 0 has Load
disabled with a message ([Slot identity](../OPCP/opcp/06-filament.md#slot-identity)). An unload sends
`slot_id` 255 with the tool that holds the selected slot, a spool holder's included. The wire unloads a
tool, not a lane, so a slot no tool holds has Unload disabled with a message and nothing is sent
([`print.ams_change_filament`](../OPCP/opcp/06-filament.md#printams_change_filament--load-or-unload)).

The step panel reads the loading tool's `star` for both the slot it loads and whether it unloads. It lists
the steps the Printer gives in `ams.cfs`, each an `ams_status` sub code from `0x02` to `0x08`
([The `ams` object](../OPCP/opcp/06-filament.md#the-ams-object)), or, while it gives none, a list of its own
for the kind of change that runs: a load into a tool that holds filament, one into an empty tool, a load from
a spool holder, or an unload, whose page is headed "Unloading". Each step is labelled by what OPCP says its
code means, and the panel marks the one the current sub names; `0x09`, a step the Printer cannot tell, keeps the
step last shown, and an `ams_status` whose main code is neither 0 nor 1 names no change
([Filament change progress](../OPCP/opcp/04-status-reporting.md#filament-change-progress)). While a change
runs, the panel offers *Stop*, `print.ams_control` `abort`, once the manifest reports
`support_filament_change_abort` (or, when the manifest omits the flag, under the earlier fallback:
`print.ams_control` support or the model profile), and while the Printer waits at
`0x06` for the user to see the filament come out, *Done*, which confirms it with `done`
([Box control and maintenance commands](../OPCP/opcp/06-filament.md#box-control-and-maintenance-commands)).

A tool whose `snow` has slot `0xFF` holds no slot, whatever unit its high byte names, and the page draws its
empty road on its own spool holder; the unit it held before, its `spre`, keeps no road unless another tool
still holds one of its slots ([Tool status](../OPCP/opcp/04-status-reporting.md#tool-status)). A tag read
names the slot by its pair. Its button shows only on a unit whose topology entry has `rfid` `true` while the manifest
reports `support_fms`. The page does not judge whether the lane can be read: a Printer that cannot read it
refuses with its reason, which the page shows ([Replies and refusals](#replies-and-refusals)). The slot's spinner follows its tray's `rfid_state`.

### Units and slots

An OPCP unit is described in the `material_units[]` of the manifest's `topology`, and its trays are
listed in status `ams` ([Units](../OPCP/opcp/06-filament.md#units)). A unit or tray listed in status is
present, and a unit the topology lists that status leaves out is absent now; masks and packed unit info
are not read. A unit takes its display name (`unit_name`, else `model`), the tools it reaches (`feeds`,
and per lane `lane_feeds`) and its lane count from its topology entry; a tray past the lane count is
ignored. The device page draws the slots status
lists, by id, so a unit that lists only lanes 0, 2 and 5 shows those three, named A1, A3 and A6, and a slot
picked there is loaded, unloaded and read by its id. A slot is keyed by its pair,
`(ams_id << 8) | slot_id`, wherever the device layer needs one number for it. A unit status lists
without any slot is still drawn, so its humidity and drying stay reachable. A topology entry whose `sn`
differs from that of the unit last seen under its id describes another unit: a slot the user just edited
stops holding the edit, and the drying window forgets the settings it remembered for the id
([Units](../OPCP/opcp/06-filament.md#units)).

A unit plugged in, moved to another tool or removed shows as the manifest the Printer pushes for it
describes it. The device layer binds the units the merged status lists again as each manifest arrives,
so a moved unit shows on its new tool before the next report
([Topology changes](../OPCP/opcp/06-filament.md#topology-changes)). A unit status lists that the
topology does not describe, as between connecting and the manifest reply, shows without its name and
bound to no tool, so no Load, mapping or drying is offered for it, until a manifest describes it.

A unit whose topology entry has `dryer` `true` with a `dry_temp_min` to `dry_temp_max` range dries its
filament ([`print.ams_filament_drying`](../OPCP/opcp/06-filament.md#printams_filament_drying--dry-a-unit)).
When the manifest reports `support_remote_dry`, its humidity icon opens the drying window Bambu's drying boxes use,
whatever the unit looks like. The window suggests a temperature and time from the filament's drying
presets for the AMS 2 Pro, a dryer of 45 to 65 °C, held within the unit's own range, refuses a temperature
outside that range, and sends `print.ams_filament_drying` with `mode` 1, or 0 to stop; the device layer
sends no start for a unit without a dryer or outside its range. While the unit holds filament the window
also refuses a temperature above the filament's heat-distortion temperature, and the start carries the
filament's softening temperature as the one the unit cools below before it ends. A filament preset without
drying values, as the presets of Orca's own filament library, gives its softening temperature
(`temperature_vitrification`) for both. The window offers *Stop* while the unit reports checking, drying or
a drying error. The unit's `dry_status`, `dry_sub_status`, `dry_setting`, `dry_time` and `dry_sf_reason` come
with the slot group, and a report that leaves one out folds it to zero. A Printer may now dry without
`dry_time` or `dry_setting` ([Drying](../OPCP/opcp/06-filament.md#units)), so `dry_status` decides whether a unit
dries and the window shows no countdown when `dry_time` is absent. The window shows no drying picture for such
a unit, since Bambu's pictures are drawn for its own boxes: the unit keeps its humidity picture, and the
status label reads "Drying" while it dries without naming a step.

*Sync filaments* copies the slots into the project's filament list, box slots first and then the external
slot, taking `tray_info_idx`, `tray_type` and `tray_color`. Each slot is matched to a preset by the shared
pipeline described in [Who consumes the id](filament_id.md#who-consumes-the-id): the preset with that
filament id, else a generic preset of the slot's type, else the project's preset in that position, with
a notice for every fallback except a type match for a slot without an id. The slot edit dialog uses the
same type-to-generic lookup when an OPCP slot reports a `tray_type` with an empty `tray_info_idx`, so its
preset, temperatures and `tray_info_idx` are filled without the user picking a preset first.

A mapped print carries `filament_mapping` with one entry per used filament, its position in the job as
`filament_index`, and the tool that prints it as `extruder_id`: both send dialogs write each entry's tool, the
plate's filament map resolved through the printer preset's `physical_extruder_map`, into `ams_mapping2`, and
the agent copies it into `filament_mapping` in ascending `filament_index`; unused filaments are left out and
nothing is renumbered. The start carries the mapping the print dialog shows, automatic or picked by the user,
when the Printer reports a box and advertises `support_filament_mapping`, on the LAN and through the Cloud
alike, and leaves the field out when no used filament has a slot. A map that leaves a used filament without a
slot is refused. To a Printer with no box, or one that takes no mapping, the automatic mapping is not sent and
the tool numbers decide; a slot the user picked is refused there rather than dropped. A calibration print
names its slots the same way, each with the tool the calibration runs on, and sends no mapping to a Printer
with no box. The agent itself refuses a mapped start the Printer does not advertise ([Per-print filament
mapping](../OPCP/opcp/06-filament.md#per-print-filament-mapping)). The rule that some printer models cannot
mix box and external slots in one print applies only to a printer whose agent does not send `filament_mapping`
(`MachineObject::printer_uses_filament_mapping()`). Automatic matching needs an exact type and takes the
nearest colour, ranking a different alpha last; it does not check a slot's exist bit. It offers each tool's
spool holder beside the units that feed the tool, since a Printer feeds a filament from any slot that reaches
its tool, so a filament only a spool holder carries is mapped to it; for the same reason the dialog never asks
the user to swap an external spool by hand. The slot picker offers each filament its own tool's lanes and
external slot, a lane only for the tools it reaches, whatever the tool count; a Printer that reports a single
tool, one with more than 15 tools included, offers what reaches tool 0. A box slot reported empty, or one whose
filament the Printer has not reported, cannot be picked. OrcaSlicer treats a reported external spool holder
without material data as having unknown contents and keeps it pickable. A confirmed empty external slot cannot
be picked. Synthetic placeholders are not automatic mapping or validation candidates. See [Empty, unknown and
unconfigured slots](../OPCP/opcp/06-filament.md#empty-unknown-and-unconfigured-slots) for the slot
representations.

The Device tab, the print dialog and *Sync filaments* label an OPCP unit's slots by the unit's position,
`A1` to `Z64` for the first 26 units and `27-3` after them, whatever the unit's width; *Sync filaments*
files each lane under the one tool it feeds, a switched unit's route when the lane reaches several. When
that tool is one the Printer does not report, as on a Printer with more than 15 tools, the lane goes under
the lowest reported tool it reaches, and a lane whose tool is not known, or that reaches no reported tool,
is left out.

## Calibration

The Calibration dialog sends `print.calibration` and recognises a run by the job file (`auto_cali_for_user`)
without requiring `stg`/`stg_cur`, and reads it as done when `gcode_state` changes to `FINISH` while the job
is the calibration's own file ([`print.calibration`](../OPCP/opcp/05-commands.md#printcalibration)), since
`gcode_state` alone carries the state of a job
([Print state machine](../OPCP/opcp/04-status-reporting.md#print-state-machine)).

The flow-dynamics and flow-ratio wizards key an OPCP box slot by its pair, `(ams_id << 8) | slot_id`, and a
spool holder by its own id, as the sidebar's filament list does. A calibration request names each slot by
`ams_id` and `slot_id`, without `tray_id`, and its results come back keyed by the same pair
([Calibration commands that address slots](../OPCP/opcp/06-filament.md#calibration-commands-that-address-slots)).
A unit offers as many slot pickers as its topology gives it lanes, 1 to 64, and a spool holder one. Results
are listed under the Device tab's slot labels, in one grid whatever the tool count.

- **Auto-Calibration** sends `print.extrusion_cali` or `print.flowrate_cali`, offered while the latest
  manifest says `support_pa_calibration` or `support_flow_ratio_calibration`; a page shown when a new manifest
  arrives follows it ([`print.extrusion_cali`](../OPCP/opcp/05-commands.md#printextrusion_cali),
  [`print.flowrate_cali`](../OPCP/opcp/05-commands.md#printflowrate_cali)). The results come back by
  `print.extrusion_cali_get_result` and `print.flowrate_get_result`; a pressure-advance result that names no
  tool takes the tool the calibration ran its slot on. Flow-ratio results are saved into filament presets,
  as for every printer. Pressure-advance results go into the Printer's table while it reports
  `cali_version` ≥ 0; otherwise nothing is sent and the wizard lists each slot's K for the user to set on
  the Printer. The result history's new-entry dialog offers the present slots and files the entry under the
  selected slot's pair.
- **Manual calibration** is always offered. Its pressure-advance value goes into the Printer's table, filed
  under its slot's pair, while the Printer reports `cali_version` ≥ 0; otherwise the wizard gives the user
  the K value to set on the Printer.
- **The pressure-advance table** exists while the Printer reports `cali_version` ≥ 0, and *Manage result* is
  offered only then ([Calibration](../OPCP/opcp/05-commands.md#calibration)). Each change of `cali_version`
  makes the device page read the whole table with one `print.extrusion_cali_get` naming `filament_id` `""`
  and nothing else; its reply replaces the table, each entry with its own `nozzle_diameter`. The tools pick
  their entries from it, so a nozzle swap, which leaves `cali_version` as it is, needs no read. A Printer whose
  table does not fit one reply answers that read -1, and is then read once for each distinct nozzle diameter
  `device.nozzle` lists, mounted or spare, or tool 0's while it lists none, and again for a diameter that
  appears there later; each of those replies replaces its diameter's entries. A reply that answers no request
  of the read is ignored ([`print.extrusion_cali_get`](../OPCP/opcp/05-commands.md#printextrusion_cali_get)).
  Every view reads the table this way, the wizard and the result history too, whichever view notices the new
  `cali_version` first; the result history then lists the entries of the tool and the diameter it shows.
  Each table entry keeps its `ams_id`/`slot_id` pair from the reply. A new entry carries `cali_idx` -1;
  an edit or a delete names the entry's own `extruder_id`, and the `nozzle_id` the Printer filed it under,
  or none when it gave none.
- **A slot's entry** is picked in the slot settings' *PA Profile* while the table exists: "Default" or one of
  the entries for the slot's filament made for the nozzle the slot's tool holds now, its tool, diameter and
  flow. *Confirm* sends `print.extrusion_cali_sel` with the slot's `ams_id` and `slot_id`, the entry's
  `cali_idx` (-1 for "Default") and that nozzle's diameter, and the choice shows the `cali_idx` the slot then
  reports ([`print.extrusion_cali_sel`](../OPCP/opcp/05-commands.md#printextrusion_cali_sel)). K and N are not
  typed: an OPCP slot takes them only from the table.

## Printing and the file browser

### A LAN print

A print from the Prepare page to a LAN printer is OPCP's upload and start ([A LAN print
job](../OPCP/opcp/07-files-and-print-jobs.md#a-lan-print-job)), with two checks of OrcaSlicer's own before them:

1. **Connectivity check.** The agent uploads a 16-byte file named `verify_job.gcode` through the same
   path as a real upload and leaves it on the Printer ([Connectivity check
   upload](../OPCP/opcp/07-files-and-print-jobs.md#connectivity-check-upload)). The same check runs before a
   store-only send and when the user re-enters a printer's address from the print or send dialogs. It reads no
   free space, so it needs no session and also runs for a printer added by address.
2. **Space.** `files.space` on the printer's LAN session must answer success with an unsigned
   `free_bytes` at least the file's size, or the job fails without uploading
   ([Free space](../OPCP/opcp/07-files-and-print-jobs.md#free-space)). The agent waits up to 30 s for a
   session that is reconnecting, and fails the job when the printer has no session.
3. **Upload.** The three requests of [Uploading a file](../OPCP/opcp/07-files-and-print-jobs.md#uploading-a-file):
   `POST /files/uploads` with the name and size, a `PUT` of the bytes to the `upload_url` it answers, and
   the commit. An `upload_url` at another scheme, host or port than the Printer's is refused before any
   byte goes out, since every request carries the access code as `X-Api-Key`. Redirects are off, the
   `PUT` has no total timeout, so a large file over a slow link takes as long as it needs, and the user
   can cancel it; progress comes from the bytes sent. Only a `201` from the commit counts as success. A
   commit whose answer is lost or that answers `429`/`503` is sent again, up to three times, waiting
   `Retry-After` (capped at 10 s) or 1 s, and the bytes never are. A file over 1 GiB is refused before
   connecting. A refusal the user can act on is named in the job's message, by its HTTP status: a wrong access
   code (`401`), a busy Printer (`409` whose body has the code word `PRINTER_BUSY`, which OPCP does not define,
   as its `error.code` is a number), a file too large (`413`, or over 1 GiB), no room (`507`, or the
   free-space check above), too many requests (`429`), temporarily unavailable (`503`), an expired or
   conflicting upload (`409` without `PRINTER_BUSY`, `410`) and a rejected request (`400`, `404`, `416`);
   the Printer's error code and message go to the log, any other failure is a failed upload
   ([File commands and transfers](../OPCP/opcp/07-files-and-print-jobs.md#file-commands-and-transfers)).
4. **Start.** `print.project_file` naming the uploaded file and the plate's G-code in it. A long upload can starve the session's
   keep-alive, so the session may still be reconnecting when the upload ends; the start then waits for it
   (see [Timers and retries](#timers-and-retries)). A start that was never queued was never sent, so the
   wait cannot start the job twice. The job is reported as sent once the request is published; the reply
   is not read, and the job's progress comes from status. A second start sent before status shows the first
   changes nothing about it: the Printer refuses the second, or its firmware does
   ([Reply](../OPCP/opcp/07-files-and-print-jobs.md#reply)).

The file uploaded is the sliced project the print dialog exports for the plate, holding that plate's
G-code under the plate's own number, so the start names `Metadata/plate_<N>.gcode` for plate N. Its name
on the Printer is the project name with a `.gcode.3mf`, `.3mf` or `.gcode` ending removed, ASCII
whitespace and `;`, `#`, `*`, `/` and `\` replaced by `_`, `orca_print` when nothing is left, and
`.gcode.3mf` added. OPCP leaves the name to the Client; the replaced characters are `/`, which would make a
folder, and ones for which a Printer may refuse the start ([The `gcodes`
root](../OPCP/opcp/07-files-and-print-jobs.md#the-gcodes-root)). The upload and the start compute the name the
same way, so the start names exactly the stored file. The HTTP requests go to the live
session's host, port and scheme when the session is that printer's, and otherwise to the job's own
address, without ever turning a TLS session's printer into a plain-HTTP target.

The start also carries the print's own options, as a Bambu printer's does, each offered by its flag
([Job options](../OPCP/opcp/07-files-and-print-jobs.md#job-options)). The print dialog shows *Timelapse* while
the Printer reports `support_timelapse`, *Auto Bed Leveling* while `support_bed_leveling` is 1 or more, *Flow
Dynamics Calibration* while `support_pa_calibration` is, and *Nozzle Offset Calibration* while
`support_nozzle_offset_calibration` is. Each calibration offers on and off at level 1, and its automatic mode
too at 2. The start carries `timelapse`, `auto_bed_leveling`, `extrude_cali_flag` and `nozzle_offset_cali`
for the options shown and leaves out the others, so the Printer does as its own settings say for those; the
choices are kept per printer model, as for a Bambu printer. It carries `pa_profile_mode` (`shared` or
`per_nozzle`) while the manifest reports `support_pa_profile_mode`, and `external_change_assist` while it
reports `support_external_change_assist`. The agent writes an option only while the latest
manifest offers it at the value chosen, so the start never carries one the Printer would refuse. A start
the Printer refuses anyway, with `-19`, starts nothing and is told like any refused start.

When the print records a timelapse, its *Timelapse* option on while the Printer reports `support_timelapse`,
the print dialog first asks with `camera.ipcam_get_media_info`, the layer count of the plate's G-code and no storage name,
whether the video will fit ([Timelapse storage](../OPCP/opcp/08-camera.md#timelapse-storage)). The replies echo no
`sub_command`, so the device layer matches them to its requests by `sequence_id`. No reply within 5 s, a
failed one, or `is_enough` `true` sends the print. Otherwise, when the Printer holds videos
(`file_count` above 0), the dialog asks whether to delete the oldest ones: on yes it sends
`camera.ipcam_delete_oldest_timelapse` and the print after that reply, or after 5 s without one; on no it
sends the print as it is. With no videos to delete, the print goes at once.

A store-only send is the same without the start, and its notice names the file as the Printer stores it.

### A Cloud print

A printer selected through the Cloud gets the same file under the same name and the same start command. Only
the way the file travels differs: it goes to the Cloud, and the Printer downloads it from there.

1. **Upload.** `POST /print-jobs/uploads` with the file's name answers a job id, a pre-signed URL and the
   headers its signature covers, which the `PUT` of the bytes carries. When the Cloud has no pre-signed
   uploads (`503 PRINT_JOB_UPLOAD_NOT_CONFIGURED`), one request with the file as its body does both. A file
   over 200 MiB, the Cloud's limit, is refused before it is sent.
2. **Store.** `POST /print-jobs/{job_id}/start` with the name and `start` `false` has the Printer download the
   file and store it under that name. The answer carries the command's `sequence_id`.
3. **Wait.** The Printer's progress and then its reply come on the account session as `print.project_file`
   reports with that `sequence_id`, and the job shows the percentage. The Cloud repeats none of them, so the
   agent has the session up and subscribed to the printer before it uploads, and keeps the reports that
   overtake the answer of step 2. After 30 s without one it asks the Printer with `files.metadata` whether it
   holds the file, of the right size and newer than the one it held before the upload. The job gives up after
   16 minutes: the 10 a Printer has for the download, with room for the rest. When the Printer could not store
   the file, the job's error panel shows the Printer's reason beside its own message.
4. **Start.** The command of a LAN print on the account session, with its plate, filament mapping and job
   options. A store-only send stops before it.

A printer that is not the selected one, as in a print to several devices or when the user selects another
during the upload, is subscribed for the job alone. The agent keeps the manifest of the selected printer only,
so the job asks this one for its manifest, which says whether it takes the mapping and the job options. It also
waits for the reply to the start, which the Device tab tells only for the selected printer, and fails when the
Printer or the Cloud refused it.

The Cloud names a refusal with a code word, which the job's message puts in words: `PRINT_JOB_REPLACED` (another
file of that name was uploaded since), `PROJECT_FILE_UNSUPPORTED` (the Printer's OrcaSonar cannot print a sliced
project), `CONNECTOR_OFFLINE`, `PRINTER_BUSY`, `FORBIDDEN`, `RATE_LIMITED`, `PAYLOAD_TOO_LARGE` and
`VALIDATION_ERROR`. Any other refusal shows its HTTP status. A numeric code is looked up in the error catalogue.

### The running job's picture

On the LAN the job panel loads the picture from status `thumbnail_url`. Through the Cloud the status has none, as
the address is one on the Printer's network, so the panel reads the picture over the WebRTC connection
([The connection to a Cloud printer](#the-connection-to-a-cloud-printer)):

- a sliced project's is `Metadata/plate_<N>.png` for the plate N of status `plate_idx`, read with
  `/files/project_file` as the files of the [skip window](#skipping-objects) are. The stored file's own picture
  would not do: it shows the first plate the project holds G-code for, and the file may have been replaced since
  the job started.
- a plain G-code's is the picture of the file that status `gcode_file` names. So is that of a project whose status
  names no plate, as of one started from the Printer's own web page.

The picture is read once for each job, while the panel is on screen. A job is known by its file, its plate and a
count of the job starts seen, so a job that prints the same file name again gets its own picture, and so does one
found running after the printer was selected again. The panel shows its placeholder until the picture is there,
and keeps it when the Printer has none or serves no files through the Cloud. A Printer that could not be asked is
asked twice more, 15 s apart. Reading the picture opens the connection when nothing else has, and does not keep it
open.

### Skipping objects

The job panel shows *Skip* while the manifest's `support_skip_objects` is true and the job's file, status
`gcode_file`, is a `.gcode.3mf`: a plain G-code lists no objects ([Objects of a
job](../OPCP/opcp/07-files-and-print-jobs.md#objects-of-a-job)). The dialog it opens reads two files of the
running job's project each time it opens, `Metadata/slice_info.config` and `Metadata/pick_<N>.png` for the
plate N of status `plate_idx`, with `/files/project_file`, which serves them from the archive the job runs
from whatever is stored under its name since ([Files of the current
project](../OPCP/opcp/07-files-and-print-jobs.md#files-of-the-current-project)). The request goes over HTTP on
the LAN and on the WebRTC connection through the Cloud. Nothing is kept between openings. A slice info it
cannot read leaves the dialog on its retry page, which asks for an OrcaSonar update when that is the cause
([The connection to a Cloud printer](#the-connection-to-a-cloud-printer)); without the pick picture the
objects are picked from the list alone.

The dialog lists the plate's objects by name and shows those status `s_obj` reports as skipped. Its *Skip*
is enabled only when the plate's `label_object_enabled` is true, and sends `print.skip_objects` with the
picked objects' `identify_id`s; picking every object stops the print instead. A refusal is told like any
other command's.

### The Storage tab

The *Storage* tab is the file browser for every printer. `MediaFilePanel` holds its views, the separate
`PrintHistoryView`, the separate `StoredPrintWorkflow` that starts a stored print, and the folder and
move dialogs. `PrinterFileSystem` owns the browser's model and scheduling: listing, paging, grouping,
sorting, selection, directory navigation, thumbnails, metadata, download and delete queues, events,
and capability composition. The filesystem has no backend interface between it and the device: on
connect and on a change of device or agent, `MediaFilePanel` resolves the device's provider, creates a
`PrinterFileSystem`, and calls its single `PrinterFileSystem::Attach` overload with the device id, the
provider's `IPrinterFileOperations` implementation and a device context providing the ready state, the
printer's command offers, and the callbacks that record an unsupported command and report a refused
one. The filesystem holds only a shared reference to that operations implementation and calls it
directly; it holds no `IPrinterAgent` reference, never casts to one, and does not resolve an agent
itself. `Detach` stops the filesystem, cancels delete and preview activities, advances the attach
generation, resets the device's file connection state, drops the references and clears composed
capabilities and actions.

Every device exposes the same typed `IPrinterFileOperations` contract. `OrcaPrinterAgent` implements it
over OPCP; `BBLPrinterAgent` implements it internally through its private `BBLPrinterFileSession` and
Bambu file protocol, without a public backend or connection object; a Python printer-agent plugin implements
it through its `PrinterAgentBase.files_*` hooks on the native file worker; other agents inherit the
default unsupported operations. The UI and the filesystem contain no vendor, agent-id, protocol or
transport branch. `OrcaPrinterAgent::storage_actions()` reports `StoredPrintMode::StoredPath`,
`print_history` and `timelapse_space` actions, `allow_model_download` true because its file read
capability covers G-code and model downloads, `allow_all_listed_models` false, and empty
internal-storage selector and placeholder asset; stored-file start uses the neutral
`PrinterStoredPrintRequest` through `start_stored_print()`, which the base `IPrinterAgent` bridge
translates to `OrcaPrinterAgent::start_sdcard_print()`. `BBLPrinterAgent::storage_actions()` reports
`StoredPrintMode::ModelArchive`, timelapse space, no print history, model download following its
transport snapshot, all listed models, the `"internal"` selector and the `"printer_file"` placeholder.
Its model-archive operation asks metadata for plate thumbnail keys, fetches the lightweight archive and
falls back to a full read only when the archive reports unsupported; metadata failure still fetches the
archive without thumbnail keys, cancellation and update-required errors stay distinct, and the full
read checks contiguous offsets and the listed size.

`PrinterFileSystem` composes `PrinterStorageCapabilities` from the attached operations implementation's
`file_capabilities()` and `storage_actions()` and the printer's command offers, and keeps the
provider's `PrinterStorageActions`. Those capabilities gate the panel, cards, `PrintHistoryView` and
`StoredPrintWorkflow`, and the filesystem derives its `FileSystemOptions` (directories, placeholder
asset, printable-name restriction `!allow_all_listed_models`) from them unless the caller set options
explicitly. `storage_actions()` is authoritative for the stored-print mode (`NoPrint` by default),
print history and timelapse space, model download (`files.read && allow_model_download`, with
`allow_model_download` true by default), writable directory/move capabilities and the provider's
internal-storage selector and placeholder asset (both empty by default); the composed `history` also
requires the printer to offer `info.get_print_history`, and `mkdir`, `rmdir` and `move` require the
matching command offer. The filesystem also owns the connection lifecycle and
status: it calls `prepare_printer_file_connection()` with the device's ready state, keeps the reported
waiting-enable, waiting-support and status text, calls `retry_printer_file_connection()` on explicit
retry and calls `reset_printer_file_connection()` on detach. Preparation is serialized: no prepare or
retry starts while another preparation is in flight. A preparation failure reported through the
failure callback keeps its status text; an enabled failed preparation is retried once automatically
on the next device update when the device is ready, and a failure before the device is ready is
prepared again when the device becomes ready. Repeated readiness updates do not restart an
already-ready waiting, busy or resolving preparation. On an explicit retry, a preparation that
already ran with the device ready is re-driven through the implementation's retry hook, which returns
`PrinterFileRetry`: `Handled` guarantees completion through the preparation callbacks it retained,
including a synchronous completion, while `NotHandled` (the default) makes the filesystem start a fresh
prepare; a preparation that ran while the device was not ready is prepared fresh. A listing failure is
mapped by the shared `classify_printer_file_error()`: explicit connection failures become `ERROR_PIPE`,
missing files `FILE_NO_EXIST`, unsupported operations `FILE_TYPE_ERR`, malformed replies `ERROR_JSON`,
cancellations `ERROR_CANCEL`, an update requirement `PRINTER_UPDATE_REQUIRED` and other refusals
`ERROR_LIST`. Only `ERROR_PIPE` is treated as a dropped connection: the filesystem marks the
connection failed, retries preparation and lists the folder again after reconnect, while another
listing refusal leaves the connection ready so switching root or folder works without a refresh.
`MediaFilePanel` includes the printer's `connection_generation()` in the attachment identity, so a
same-device LAN reconnect detaches the old filesystem and creates a new one; pending listing, thumbnail
and deletion requests of the old connection are discarded and fresh requests start on the new one. A
delete activity captures the attach generation and target identities; quitting or detaching invalidates
the activity and clears its pending flags before the connection reset, and a late callback from an old
generation is ignored. `BBLPrinterFileSession` owns its preparation, waiting states, IP-address prompt,
connection-failure status and internal reconnect backoff, and shares its local/remote endpoint decision
with `BBLPrinterTransport` through `bbl_file_route()` (unsupported, busy, usable local, missing IP,
LAN-only unavailable, remote). Each session target carries an epoch and each connection records its
epoch; a reset or retarget advances the epoch and cancels queued and checked-out operations from the
old one, so stale cancel commands, send failures, read failures and callbacks never touch the new
target, and shutdown is serialized and reentrant-safe. A native file frame splits at its first bounded
two-byte `\n\n` delimiter into header and payload; a frame without one is JSON-only with an empty
payload (including a lone trailing newline), payload bytes stay bounded to the sample and truncated
payloads reject the read. Every supported BBL file operation (listing,
thumbnails, reads, deletion, metadata, model-archive fetch and project-file reads) transparently
prepares the session when needed, including before the Storage tab is opened, without an interactive
IP prompt; it defers the operation while an asynchronous tunnel target resolution is in flight. A
healthy prepared session is reused, duplicate preparations for the same state report the current
state, and a retry or IP dialog does not invalidate an in-flight preparation or reopen an active
dialog. With no attached operations
implementation, browsing is unsupported rather than assumed to be Bambu, and the filesystem reports a
failed status. The storage mutations *New folder*, *Delete folder* and *Move* are refused unless the
composed `mkdir`, `rmdir` or `move` capability is set, are sent through `make_printer_directory()`,
`remove_printer_directory()` and `move_printer_file()`, list the folder again on success, and record
an "unsupported command" on the device so the control goes.

Files are addressed by path relative to the storage root; a BBL legacy timelapse listing may carry a
bare name with no path, which the filesystem preserves as `PrinterFileIdentifierKind::Name` and passes
to the identifier-preserving thumbnail, read and delete operations (Orca's OPCP entries use paths).
Listings may carry an optional storage selector: `MediaFilePanel::SwitchStorage` chooses the external
default (selector `""`) or the provider's opaque internal-storage token from
`storage_actions().internal_storage_selector`; a provider with an empty selector has no internal view
and the panel stays external. `SetFileType` passes that token to the filesystem, and the filesystem
caches each file type and storage list separately and forwards the selector through the
storage-aware paged list overload; the Orca agent ignores the selector and lists through the
path-only overload, while the BBL provider supplies `"internal"`. Files without a picture start with
the provider's `placeholder_asset`, falling back to a neutral placeholder when it is empty or
unavailable. The filesystem increments its list generation for
each request and ignores a reply for an older generation, another file type, storage or directory;
pages deduplicate entries by identifier (path, or name for a legacy timelapse entry), and batch
deletes are grouped by root and identifier kind.

For `OrcaPrinterAgent`, those calls send the
`files` commands on the session the printer is selected by, its LAN session or the account's Cloud session.
The bytes go over HTTP
at the LAN session's origin with the access code as `X-Api-Key` ([File commands and
transfers](../OPCP/opcp/07-files-and-print-jobs.md#file-commands-and-transfers)), or, through the Cloud, on
the WebRTC connection to the printer, with the same requests and answers ([The connection to a Cloud
printer](#the-connection-to-a-cloud-printer)). Without a session a request fails locally.

The browser's *Timelapse* view is the top level of the `timelapse` root, its videos
([Timelapse](../OPCP/opcp/07-files-and-print-jobs.md#timelapse)). Its *Model* view shows one folder of
`gcodes` at a time, the root first: its folders, then its `.gcode` and `.3mf` files, newest first. It names
the folder shown above the cards; a folder card opens that folder and *Up* the one that holds it. Both views
list with `files.list`, newest first (`sort` `modified`, `order` `desc`), so a page the Printer cuts short
leaves out the oldest files. For an agent whose `list_is_snapshot` capability is unset (the default),
`truncated` means another page exists: the filesystem asks again from an `offset` raised by the entries
received and shows the directory once it is whole, each path once, since files that change between pages
can move an entry to the next one, and stops when a page adds nothing new. For a snapshot agent
`truncated` means the snapshot is incomplete, so no further page is requested. The filesystem enforces
the 5000-entry limit while accumulating pages, never storing more than 5000 entries; pages may be
oversized or not divide the cap, and the raw offset still advances by the page's received size. A
directory with more entries, a listing that reaches the cap with entries left over, a later page with
nothing new or a later page that fails ends the listing as cut short, which tells the user once that some
files are not shown ([Listing a
directory](../OPCP/opcp/07-files-and-print-jobs.md#listing-a-directory)); a later page that fails keeps
the pages already read, while a first-page failure uses the mapped listing error and only `ERROR_PIPE`
marks the connection failed and retries and lists again after reconnect. A card's picture is
`/files/download` with `part=thumbnail`, where `204` means none; a G-code card's time and weight come
from `files.metadata`. Provider-native metadata may also carry `title`, `thumbnail` and
`plate_thumbnails`, shown as the card's title, thumbnail key and per-plate thumbnail keys (a missing
thumbnail key falls back to `thumbnail`). The browser asks for metadata and thumbnails independently,
only for the file cards on screen and only when the corresponding capability is set. A metadata failure
still asks for the default thumbnail when thumbnails are supported; a provider-native metadata
thumbnail key, when present, is passed to the thumbnail request. The preview runner captures the attach
generation, listing generation, file type, storage, directory and each card's identity; callbacks are
marshalled to the GUI thread, drop when any of those changed or the card was replaced, and parse or
install the bitmap only there. On a LAN session a
Printer that reports the manifest flag `support_files_batch` `true` takes `paths` in `files.metadata` and
`files.delete`: the filesystem uses the agent's batch metadata and deletion operations when a request
names more than one file, and the Orca agent sends them in requests of at most 20 metadata or 50 delete
entries and 48 KiB of JSON-string paths; the filesystem asks again for the metadata entries the Printer
defers. Deleting removes only entries the provider confirmed deleted; entries a batch `files.delete`
reply names in `failed`, every entry of an unanswered reply, and every entry of a dispatch failure stay
in the view with their pending flag cleared and their identity preserved. The reply's `reason` is not
used to decide which entries survived. A download over the LAN, of a video or a model file, is
`GET /files/download` in ranges of 2 MiB, each with
up to 120 s, so a file of any size never sits whole in memory; a Printer that answers the whole file at once
is taken at the first range, and later ranges send `If-Range` with the first response's `ETag` so a changed
file is not spliced; a transient range failure is retried up to twice, honouring `Retry-After`
([Downloading a file](../OPCP/opcp/07-files-and-print-jobs.md#downloading-a-file)). Through the Cloud one
request brings the whole file, and one that breaks off is taken up again where it stopped, with the same
`If-Range`, up to three times in a row without a new byte. Locally, a download writes to an exclusive
unique `.part` temporary file in the destination directory, using a safe basename derived from the
printer file name (unsafe or overlong names become `download_<hash>`); it rejects a chunk at an
unexpected offset, checks write results and exact listed size, syncs and computes the MD5 before
publishing. Publication atomically replaces the destination with the still-open validated temporary
file, using the verified open handle's identity; the handle is closed afterwards, and a close failure
after publication is logged as a warning without rolling the published destination back. A failed or
cancelled transfer removes its temporary file and leaves an existing destination in place. Local-file
reuse is verified asynchronously on a lazily owned worker: a copied file identity, listing generation,
request serial, local path and recorded checksum are checked off the GUI thread, superseded work is
cancelled and stale completions after detach, relist or replacement are discarded without touching an
active download. The GUI receives a verified path or no path for an explicit open or reveal, and an
obsolete request produces no UI action; a downloaded file is reused when its size, and its recorded
checksum when present, still match. A transfer's completion maps cancellation to `ERROR_CANCEL`, a
missing file to `FILE_NO_EXIST` and a printer refusal to a non-connection error such as `ERROR_LIST`;
only connection failures become `ERROR_PIPE`, and a local I/O error takes precedence over the remote code. The
*Timelapse* view also shows the storage's free and total room from status `device.cam.tl_free_kb` and
`tl_total_kb` ([Timelapse storage](../OPCP/opcp/08-camera.md#timelapse-storage)).

The *Model* view also changes the storage, each change until the Printer answers its
command "unsupported command" ([Replies and refusals](#replies-and-refusals)): *New folder* makes a folder
in the one shown (`files.mkdir`), a folder card's delete removes it after a question, which says only an
empty folder can be deleted (`files.rmdir`), and a file card's move takes a new path typed relative to
`gcodes`, which also renames the file (`files.move`). Deleting captures the targets' identities (attach
generation, view type, storage, directory, identifier, size, modification time and directory flag) before
the confirmation and validates the whole set against the current filesystem, capabilities and view
afterwards, returning false without dispatching when a target is missing or changed, so a reorder
during the dialog cannot redirect the deletion; the delete root comes from the captured view rather
than a path/name cache. A delete activity tracks the attach generation, groups requests by root and
identifier kind, removes confirmed successes by identity, retains failed or unanswered targets with
pending cleared, and is invalidated on quit or detach before the connection reset; a late reply for a
replaced target of the same name cannot remove the replacement. Folder create,
delete and move apply the same context guards after their dialogs. The view lists the folder again after a change the
Printer made, and names the Printer's reason for one it refused
([Deleting and moving files](../OPCP/opcp/07-files-and-print-jobs.md#deleting-and-moving-files)).

The agent matches each `files` reply to its request by printer and `sequence_id`. A command waits 15 s
for its reply, and every command still waiting fails at once when the session ends or when the Cloud answers
that it did not pass the command on. A matched failure or
device condition is also presented through the request-error path; it is not printer status and does not
change liveness. The print action of the *Model* view is owned by the separate `StoredPrintWorkflow`.
`PrinterFileSystem::PrintPlan()` derives the action from the composed `stored_print` capability and the
file: `StoredPrintMode::StoredPath` starts the stored file itself, `StoredPrintMode::ModelArchive` starts
a printer whose storage prints from its native archive, and `StoredPrintMode::NoPrint` hides *Print*.
A directory is never printable. With the default printable-name restriction
(`allow_all_listed_models` false), *Print* is offered only on a `.gcode` or `.gcode.3mf` card, the files
a Printer can start ([File types](../OPCP/opcp/07-files-and-print-jobs.md#file-types)), and a
stored-path `.gcode.3mf` card also needs the file metadata capability; a provider allowing all listed
models offers *Print* on its other listed model files, and a model-archive plan needs only the file read
capability, not metadata or model-download permission. The workflow captures the selected target from
the panel (attached filesystem and operations, device, connection generation) and the file identity
before starting; it validates the selected machine id, effective agent id and agent instance, connection
generation, attached filesystem and the resolved file identity, expected mode and plate-metadata need
at every stage, and aborts when the target, owner, connection, view, storage, directory or file changed
or the filesystem detached. Provider callbacks are marshalled to the GUI thread and ignored when their
request token, target or identity is stale. For a stored-path print, a project's plates come from
`files.metadata`, its `plates` field: a project with one asks the user to confirm, one with several asks
which to print, and one with none, or whose metadata cannot be read, is not started and says so. The
final start uses the neutral `PrinterStoredPrintRequest` on the attached operations implementation
(`start_stored_print()`); for an OPCP printer's stored-path print, a project goes as
`print.project_file` with the file's path, a leading `/` removed, and the plate; a plain G-code goes as
`print.gcode_file` after the user confirms. Both go on the same session and not through the print
dialog, so they carry no job options and the Printer prints by its own settings
([Job options](../OPCP/opcp/07-files-and-print-jobs.md#job-options)). A Printer that records a timelapse
by its setting, status `ipcam.timelapse` `"enable"`, is first asked whether its storage has room, with a
layer count of 0 since a stored file's is not known; the storage check and the wait for the oldest-video
deletion each get their own 5 s budget polled every 100 ms, and only these timelapse-storage waits
fail open (an unanswered or non-refusing check or a timed-out deletion lets the print proceed). A target
change still aborts before deleting or printing, including on timeout.
The tab refuses the print, with the print dialog's message, while a job is loaded or a filament change
runs, while the printer reports no usable storage, and while its firmware updates or waits for a forced
update ([Storage state](../OPCP/opcp/07-files-and-print-jobs.md#storage-state-in-printpush_status)). A
`ModelArchive` print instead calls `PrinterFileSystem::FetchModel()` with a progress dialog the workflow
can cancel; `FetchModel()` calls the provider's `fetch_printer_model_archive(PrinterModelArchiveRequest,
cancelled, callback)` directly and falls back to `read_printer_file()` only when that operation reports
unsupported, mapping other failures through the shared classifier (preserving update-required and
cancellation results) and never falling back on cancellation. The BBL provider performs its own
metadata, lightweight-archive and unsupported-only full-read fallback sequence; the archive result is
revalidated just before the plater is touched and opens in the Prepare flow.

The *History* view (`PrintHistoryView`, a separate panel hosted by `MediaFilePanel`) lists the jobs the
Printer has printed, newest first: each job's file, result, start, end and printing time, with a dash
for what the Printer does not know or a running job has not reached
([`info.get_print_history`](../OPCP/opcp/05-commands.md#infoget_print_history)). It asks for a page of at
most 50 jobs, filtered by a file-name expression (`filter`), statuses (`status`), a start-time range
(`since`, `until`, typed as `YYYY-MM-DD` local dates or Unix seconds) and `offset`, on *Apply* and on
*Refresh*, and each time it comes on screen, unless a request is under way; its *Load more* asks for the
next page from the number of jobs received so far while the reply's `total` or `truncated` leaves jobs out.
The view shows how many of the matching jobs it has read, appends pages deduplicating jobs by id, and reads
from whichever session reaches the printer. A job without an id, a start time or a result OPCP defines is
left out; when it refuses, or sends no reply within 15 s, the view says that instead, with the Printer's
reason when it gave one. A Printer that reports `support_print_history_delete` `true` also offers
*Delete selected* (by `ids`, at most 50 at a time), *Delete by date* (`since`, `until`) and *Delete all*
(`all`), each after a confirmation, gated on the flag and until the Printer answers the command
"unsupported command". A job that is printing or paused is never deleted: by ids it fails with `-19` and is
named in `failed`; a range or `all` leaves it in place. The view reports the Printer's `failed` ids and
`deleted` count and reads the history again afterwards, while `stats` stays the Printer's totals, which a
deletion does not lower. The view itself is shown while the composed `history` capability holds (the
agent's `print_history` action and the printer offering `info.get_print_history`) and until the Printer
answers `info.get_print_history` "unsupported command".

## Camera

The camera view's backends and their lifetime are the framework's
([Camera playback boundary](printer-agent.md#camera-playback-boundary)). The agent decides the mode and
the URL, and the view makes one mode decision first. A direct stream mode (`http`, `https`, `rtsp` or
`http_snapshot`) plays the URL from `get_camera_url()` (through
`NetworkAgent::get_local_camera_stream_url()`) and asks the agent to start the camera with
`command_start_camera()`; WebRTC uses the Cloud provider's device connection. Only an agent that reports
no direct stream mode uses an endpoint plan: the view requests a `PrinterEndpointUse::LiveView` plan
through `IPrinterAgent::plan_endpoint()` (and `VirtualCamera` for the virtual camera), treating the
result's URL as opaque and dispatching on `PrinterEndpointState`, which carries local, remote,
unsupported, disabled, busy, address-required and LAN-only-unavailable states. `PrinterTransport.hpp`
defines the plan contract: a state before resolution and an optional resolver that returns an opaque
URL, message and error; an agent without a transport path leaves the plan unsupported. The view asks the
provider with the current device snapshot on each request; it keeps no remembered endpoint and does not
switch local or remote preference after a failure. A late result for another machine or a superseded
request epoch is dropped. A direct stream
never also takes the endpoint-plan path. `BBLPrinterAgent` reports validated
`ipcam.stream_url` or `ipcam.streams` entries through the direct stream getters and uses endpoint plans
from its `BBLPrinterTransport` for its legacy local and remote Bambu live view and virtual camera.

On the LAN the agent takes the first `ipcam.streams` entry whose mode it knows (`rtsp`, `http`,
`http_snapshot`) from the selected LAN printer's reports; a full snapshot without `ipcam` means no camera,
and a diff without it changes nothing ([`streams` entries](../OPCP/opcp/08-camera.md#streams-entries)).
Playback starts when the user presses play and stops when the view is hidden or stopped or the URL or mode
changes; a failed stream is not reopened on its own. A snapshot stream that loads no frame for 5 s stops
and shows the failure instead of staying on "Playing...". A stream that cannot be opened or read, or whose
URL has no scheme, stops with "Failed to load the camera stream."; when the agent advertises no playable
stream, the camera view shows "No camera stream is available from this printer." and disables its play
button. The camera's orientation comes from the same
reports: `ipcam.flip_h`, `flip_v` and `rotation` are read per printer, a full snapshot that carries
`ipcam` resets the three, and a diff applies only the keys it carries
([Camera orientation](../OPCP/opcp/08-camera.md#camera-orientation)). The view turns each frame clockwise
by `rotation` and then mirrors it, so a camera mounted upside down is shown upright; the embedded browser
that draws a `http_snapshot` camera turns and mirrors its pictures the same way, applying a later
orientation change while it plays. A printer selected through
the Cloud reads its orientation from the Cloud status checkpoint's `camera` object (`flip_h`, `flip_v` and
`rotation`, read when the printer list or its status is fetched); missing fields read as their defaults and
a rotation other than 90, 180 or 270 as 0. A checkpoint without a `camera` object clears the stored
orientation, as does signing out. Its WebRTC frames are turned by the same view as the LAN's.
At 90 and 270 a stream's picture is upright but keeps the stream's landscape window, because the box the
decoder fits into is the unturned frame; a snapshot picture is laid out turned, so it fills the view.

The print options show a *Print Status Snapshot* switch while status carries `ipcam.cap_pic`, and turn it
on only after the user confirms that the pictures are uploaded to the cloud
([Camera control commands](../OPCP/opcp/08-camera.md#camera-control-commands)); a full snapshot without the
field takes the switch away.

The camera settings offer the recording switch only while the Printer reports usable storage, which
`camera.ipcam_record_set` needs, and the *Timelapse* switch while an OPCP Printer reports
`support_timelapse` and a camera, sending `camera.ipcam_timelapse`. The recording and resolution switches show the requested value at once and
ignore the reported resolution for six reports and the reported recording state for 3 s; the AI-detection
switches ignore `xcam` for 3 s after `xcam.xcam_control_set`
([Camera control commands](../OPCP/opcp/08-camera.md#camera-control-commands)).

A printer selected through the Cloud always plays over WebRTC, on the connection its files share
([The connection to a Cloud printer](#the-connection-to-a-cloud-printer)):

- Starting the view opens the camera's channel and hiding or stopping it closes the channel, which is what
  starts and stops the Printer's camera source. The connection itself stays for the files.
- A channel the Printer cannot serve brings a reason: a busy printer, a camera that is turned off ("The
  printer's camera is turned off.") or an error.
- While a large file downloads over a slow connection the view is paused and says so, and it comes back by
  itself when the download ends.
- A refused sign-in ends the view with "OrcaCloud refused access to the camera." and no retry of its own. The
  camera never signs the user out.
- No frame within about 40 s after the start, or after a pause, ends the view with "The printer's camera is
  not sending any video." and no retry of its own; pressing play tries again.
- A failed view is retried on its own, waiting 5 s longer after each failure in a row, unless the printer
  is busy, its camera is turned off, the sign-in was refused or no video arrived.
  The app-config key `liveview`/`auto_retry` set to `false` turns the retries off.
- At most four frames wait for decoding, and frames under 33 ms apart are skipped.

## OrcaCloud

OPCP covers a printer on the user's own network only; what follows is OrcaCloud's own protocol.

### Hosts and sign-in

OrcaSlicer has the production API, auth and web hosts and the publishable key built in; the app-config
keys `orca_api_url`, `orca_auth_url`, `orca_cloud_url` and `orca_pub_key` replace them, so a test
deployment works without a rebuild. The key goes as `apikey` to the auth host and to the API host.

Sign-in uses PKCE with a loopback redirect:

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
stored, in the system secret store or an encrypted file, never the access token. The display name falls back from `display_name` to
`nickname`, `full_name`, `name` and `username`.

### The printer list

The cloud agent fetches the printer list at sign-in, when a printer picker or a print, send or
calibration dialog opens, and after a rename. It drops printers shared with the user as `viewer` or with
no role, and takes each printer's id, name, model and job state; its online state is the list's live
`relay.connector_online` when that is present, and the last checkpoint's `connection.state` only when
presence is unknown.
How the list merges with the LAN printers is the framework's
([Device ownership and stale responses](printer-agent.md#device-ownership-and-stale-responses)).

OrcaSlicer calls no pairing, rename, removal or sharing route, nor `GET /info` or the REST command route.
Pairing happens on the Printer; the in-app bind reports failure, and a rename in the app does not reach
the Cloud, so the Cloud's name returns with the next list.

### The relay session

The cloud agent opens one account session, `wss://<API host>/api/v1/printers/mqtt?relay_replies=1`, the
first time the user selects a printer through the Cloud, and keeps it across selections. The session is
plain `ws` only when the configured API address is plain `http`, as a local OrcaCloud's is. The upgrade carries the access
token as a bearer, `User-Agent: OrcaSlicer/<version>` and `Sec-WebSocket-Protocol: mqtt`. The CONNECT carries a
clean session, keep-alive 300 s, client id `OrcaSlicer` and no credentials; PINGREQ goes every 150 s and
a PINGRESP must follow within 150 s. The attempt deadline, retries and terminal return codes are those
of the LAN session.

Selecting a printer subscribes its report topic, unsubscribes the previous printer's, which is how the
Cloud learns the client stopped watching, and sends the three connect requests; each reconnection sends
them again. Each Cloud session, established or re-established, also starts the selected printer's status
afresh, as a new LAN session does: the merged status base is dropped and the commands the Printer answered
"unsupported command" are offered again ([The merged status document](#the-merged-status-document),
[Replies and refusals](#replies-and-refusals)). The device layer's connect-time requests are not sent on
this leg ([Message and command flow](printer-agent.md#message-and-command-flow)). Its liveness timers apply
as on the LAN. While a printer is selected and the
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
is swallowed without a notice.

The pinned OPCP specification does not describe relay replies; this section states the behaviour the
Cloud already serves.

### The connection to a Cloud printer

The camera and every file of a printer selected through the Cloud travel peer to peer, over the one WebRTC
connection the app holds to that printer. The Cloud carries neither; it only introduces the two sides. Sharing
one connection keeps the setup, which takes a second or more, to the first use, and takes one viewer's place
at the Printer instead of one for each window.

**Lifetime.** The connection opens when the camera or a file is first asked for. Each use is a channel of its
own, which closes when it is done; the connection stays for 60 s after the last one, so that closing the
camera view does not cost the skip window a new setup. An OrcaSonar that serves no files ends the whole
connection with the camera's channel, so there the connection closes with the view. A connection that cannot be
made within 30 s, or drops, ends what was open on it with a reason, and the next use opens a new one; after a
failed attempt the files asked for within 5 s fail at once, so that a tab full of pictures does not repeat it.
Signing out closes every connection.

**Relay credentials.** When the two sides cannot reach each other directly the data goes through a TURN relay,
whose credentials last ten minutes. A connection that uses a relay is replaced a minute before they lapse: the
camera goes on by itself, and a download holds the replacement back until ten seconds before the end and then
resumes on the new connection. Credentials that last less are replaced halfway through.

**Channels.**

| Channel | Protocol | Carries |
| --- | --- | --- |
| `camera`, unordered and reliable | `orca-jpeg` | One JPEG per message, of at most 1 MiB. A Printer that cannot serve it sends a text with the reason and closes it. |
| `file`, ordered and reliable, one per request | `orca-file-v1` | The request target and the `Range` and `If-Range` headers as one text message, the status and headers of the answer as another, then the body |

At most four `file` channels are open at a time, as many as a Printer must serve; further files wait for one. A
channel that brings nothing for 30 s is given up. Cancelling a download closes its channel, which is how the
Printer learns of it.

**A printer that serves no files.** The Cloud's printer list tells with the capability `webrtc_files` whether the
Printer's OrcaSonar serves files this way. Where it does not, a download and the skip window say that OrcaSonar
needs an update, and the file cards show no pictures. The agent asks the Cloud again, at most every 30 s, so an
update takes effect without a restart.

**A slow connection.** A large download takes the bandwidth the picture needs, and the picture slows the
download. When at least 8 MiB are still to come and the files arrive at under 768 KiB/s over 3 s, the connection
closes the camera's channel, and opens it again 2 s after the last file. A user who stops the paused view and
starts it again gets the picture for the rest of the download.

**Signaling.** `OrcaCloudSignalingChannel` negotiates the connection:

- The live token is requested with an empty body, and the signaling socket is opened before the peer
  connection, both at the API base URL's scheme, host, port and path (`wss` for `https`, `ws` for
  `http`). A `404` for the token ends the connection: the printer was removed or is no longer shared.
- The token's `ice_servers` are used, or the built-in STUN servers of Cloudflare and Google when it has
  none. Local candidates trickle as objects; the Printer's candidates that arrive before its answer are
  held until the answer is applied. Channels opened later need no new offer.
- The socket sends a ping every 30 s and ignores `camera.started`, `camera.error` and `pong`.
- Once the peer connects, the socket sends `camera.mode` `webrtc`, so the Cloud keeps the Printer's peer
  when the socket closes. A socket lost after that is reopened with a new live token and reattached to the
  peer with `camera.mode` carrying the `viewer_id` from the Printer's answer, and the data flows on. The
  wait before reopening starts at 2 s and doubles up to 30 s; a socket that stayed open 30 s starts it
  over. A socket lost before the peer connects ends the connection.
- When the API host refuses the access token for a live token, the cloud agent refreshes the sign-in
  under its usual 401 policy and the channel tries again, at once for the first socket and after the usual
  wait for a reopened one. A rejected refresh, or a refusal of the refreshed token, ends the connection.
- Closing the connection sends `webrtc.closed` when an offer went out, best-effort: the frame is dropped when
  others are still waiting to be written.

A `CloudPrinterConnection` does its setup and its closing on a worker thread of its own, so neither the camera
view nor the windows wait for the network. The classes are free of the GUI; the callers bring their results to
the main thread.

### What OrcaSlicer does through the Cloud

| Flow | Performed |
| --- | --- |
| Printer list and presence | Yes, presence from `relay.connector_online` |
| Live status | Yes, on the account session |
| Control (pause, resume, stop, temperatures, other commands) | Yes, the same commands on the account session; one the Cloud refuses is reported to the user from its relay reply |
| Print, store-only send | Yes, the Printer downloads the file from the Cloud and is started as on the LAN ([A Cloud print](#a-cloud-print)) |
| Listing, deleting, moving and renaming files, folders | Yes, the `files` commands on the account session ([The Storage tab](#the-storage-tab)); batch `files.metadata` and `files.delete` are sent only on a LAN session |
| Free-space check before a print or a send | No, a Printer without the room refuses to store the file and says so |
| File pictures, the running job's picture, downloads, timelapse videos, *Skip* | Yes, over WebRTC, from an OrcaSonar that serves files there ([The connection to a Cloud printer](#the-connection-to-a-cloud-printer)) |
| Print history | Yes, `info.get_print_history` on the account session; `info.delete_print_history` when the Cloud advertises `support_print_history_delete` and relays it, reaching only the jobs of the current pairing |
| Camera | Yes, over the same WebRTC connection |
| Pairing, rename, removal, sharing, printer information, the Cloud's console route, REST commands | No |

## Where the Orca agent departs from OPCP

Each entry is a behaviour of the Orca agent, or of the device layer as the Orca agent uses it, that
differs from what OPCP specifies, or that OPCP allows and a Printer has to tolerate to work with
OrcaSlicer. Each gives what is observable on the wire, its effect, and what a Printer should do about it. An
entry is removed when the behaviour is fixed. OPCP states only the rules; these entries are OrcaSlicer's.

### L-SLICER-01

| Behaviour | Effect | What a Printer should do |
| --- | --- | --- |
| The LAN session dials the port of the stored address: the `LOCATION` port of a discovered printer or the port the user typed. Only an address without a port falls back, to the printer preset's print-host port and then 8280. OPCP allows this. | A Printer that names a port other than 8280 in `LOCATION`, or is added at one, is dialled there for `/mqtt`, and never connects unless it serves `/mqtt` on that port as well. | Serve the identity page on 8280 and name 8280 in `LOCATION` ([Ports and the LAN connection](../OPCP/opcp/01-discovery.md#ports-and-the-lan-connection)). |

### L-SLICER-20

| Behaviour | Effect | What a Printer should do |
| --- | --- | --- |
| For a printer preset that does not use the Bambu device tab, the native *Device* page, the printer picker and printing through the Orca agent exist only while the preference *Use printer agents instead of print hosts* is on. It is off by default; the *Device* tab then asks for a print-host connection ([Agent registration and selection](printer-agent.md#agent-registration-and-selection)). | With default preferences the user never reaches the printer picker, so a Printer that is not already stored is neither listed nor connectable. | Nothing on the wire. Tell users to turn the preference on. |

## Limits to know

- A unit is drawn in one tool's pane of the device page, the tool it is routed to or else the lowest tool it
  reaches, even when its lanes feed several tools. Loading, unloading and the slot picker still follow each
  lane's own tool.
- *Skip* shows for any sliced project the Printer runs, since whether its plate labels the objects is known only
  once the dialog has read the project. For a plate that does not, the dialog lists the objects with *Skip*
  disabled.
- The door option shows the setting status `device.settings.door_open_check` reports, or the one this app
  last sent when the Printer reports none, off when it starts.
- A calibration picker past the fourth of a unit prints on the automatic pressure-advance object of the
  picker four places before it. That holds while one filament is calibrated at a time, which the wizard does
  for every printer outside the X1 series.
- The result history's *Nozzle Diameter* stays where it was when another tool is picked, so a tool whose nozzle
  differs from tool 0's lists its entries only once the user picks its diameter too.
- An access code the Printer refuses with CONNACK `5` is forgotten, and the printer shows locked until the
  user types a code again ([Losing and ending a session](#losing-and-ending-a-session)).
- The *Storage* tab shows at most the newest 5000 entries of a folder, enforcing the cap while pages are
  accumulated; a snapshot reply its provider marks truncated is shown as incomplete without asking for
  another page. It uses batch `files.metadata` and
  `files.delete` requests only on a LAN session; over the Cloud it sends one request per file, since a full
  batch can be larger than the 32 KiB the Cloud accepts for a command.
- The console cannot tell which command an answer belongs to, or when a script ends: OPCP's reply to a script is a
  plain ack, and an answer does not name its command.
- In the console, a command stands where it was sent, also when the Printer ran it after something it printed or
  another client sent in the meantime. It has this computer's time at first, so where the two clocks differ its
  answer can show an earlier time, or stand under another date.
- A command that the Printer lists with another text shows twice in the console, as it was sent and as it is listed:
  a Printer keeps the absolute paths of its host out of an entry. A command that was lost on its way without a
  refusal stands for the next equal one that another client sends, which then does not show.
- Console entries lost in a diff while later ones arrive are not added afterwards. An answer of more than 2000 lines
  can push out all the others, and if it is too long for a full snapshot, the next one shows those others again.
- On macOS the console's log goes to its end with each new entry even when the user has scrolled up, since
  wxWidgets does not report the scroll position there. Selected text holds it, as elsewhere. A long line's
  continuation starts at the left edge there instead of under its text.

## Main implementation locations

- [`OrcaPrinterAgent`](../../src/slic3r/Utils/OrcaPrinterAgent.cpp) — discovery, LAN session, send path,
  capability cache, inbound adaptation, uploads and file requests
- [`OrcaMqttConnection`](../../src/slic3r/Utils/OrcaMqttConnection.cpp) — MQTT over WebSocket, retries and
  keep-alive for both legs
- [`OrcaCloudServiceAgent`](../../src/slic3r/Utils/OrcaCloudServiceAgent.cpp) — sign-in, tokens, printer
  list, relay session, Cloud print upload
- [`CloudPrinterConnection`](../../src/slic3r/Utils/CloudPrinterConnection.cpp) and
  [`OrcaCloudSignalingChannel`](../../src/slic3r/Utils/OrcaCloudSignalingChannel.cpp) — the WebRTC connection
  to a Cloud printer, its camera and file channels
- [`WebRtcMediaController`](../../src/slic3r/GUI/WebRtcMediaController.cpp) — Cloud camera view
- [`PrinterSequenceIds`](../../src/slic3r/Utils/PrinterSequenceIds.hpp) — the shared `sequence_id` counter
- [`DeviceManager`](../../src/slic3r/GUI/DeviceCore/DevManager.cpp) and
  [`MachineObject`](../../src/slic3r/GUI/DeviceManager.cpp) — liveness timers, status merge, readiness,
  flags
- [`json_diff`](../../src/slic3r/Utils/json_diff.cpp) — the merged status document
- [`DevConsole`](../../src/slic3r/GUI/DeviceCore/DevConsole.cpp) — the console's entries
- [`StatusPanel`](../../src/slic3r/GUI/StatusPanel.cpp) and
  [`GcodeConsoleDialog`](../../src/slic3r/GUI/GcodeConsoleDialog.cpp) — the device page's OPCP controls
- [`MediaFilePanel`](../../src/slic3r/GUI/MediaFilePanel.cpp) — the *Storage* tab's views, folder and move
  dialogs, *History* host, and connect wiring that attaches the device's operations implementation to
  the filesystem
- [`PrinterFileSystem`](../../src/slic3r/GUI/Printer/PrinterFileSystem.cpp) — the file-browser model and
  scheduler, storage-selected paged or snapshot listings with stale-reply filtering, provider action
  and capability composition, serialized connection lifecycle/retry and status, captured file
  identities, delete activity and preview runners, neutral model-archive fetch, storage mutations,
  sandboxed exclusive-temp downloads with atomic publish and asynchronous local verification
- [`PrinterStorageTypes.hpp`](../../src/slic3r/GUI/Printer/PrinterStorageTypes.hpp) — shared
  `PrinterStorageCapabilities` and `StoredPrintMode` types
- [`PrintHistoryView`](../../src/slic3r/GUI/Printer/PrintHistoryView.cpp) and
  [`StoredPrintWorkflow`](../../src/slic3r/GUI/Printer/StoredPrintWorkflow.cpp) — the separate history
  panel and the stored-file print workflow with target/identity revalidation, separate timelapse
  budgets and neutral archive/stored-print dispatch
- [`IPrinterFileOperations.hpp`](../../src/slic3r/Utils/IPrinterFileOperations.hpp) — the typed file
  operation, path/name identifier, storage-aware listing, metadata/model-archive, neutral stored-print
  request, storage-actions, capability and connection-lifecycle contract implemented by agents and the
  plugin bridge
- [`PrinterAgentErrors.cpp`](../../src/slic3r/Utils/PrinterAgentErrors.cpp) — shared network error codes
  and `classify_printer_file_error()`
- [`BBLPrinterFileSession`](../../src/slic3r/Utils/BBLPrinterFileSession.cpp) — the private Bambu file
  protocol session behind `BBLPrinterAgent`'s file operations, including target epochs/reset races,
  bounded frame splitting, shared file-route selection, transparent standalone preparation,
  deduplicated prepare/retry/IP dialog, legacy bare-name and storage handling
- [`PrinterTransport.hpp`](../../src/slic3r/Utils/PrinterTransport.hpp) — the generic endpoint
  plan/state/result contract used by camera live-view and virtual-camera playback, with no free vendor
  adapters
- [`PrinterAgentFileRuntime`](../../src/slic3r/plugin/pluginTypes/printerAgent/PrinterAgentFileRuntime.cpp)
  and [`PrinterAgentFileBridge`](../../src/slic3r/plugin/pluginTypes/printerAgent/PrinterAgentFileBridge.cpp)
  — the native file worker and Python `PrinterAgentBase.files_*` hook bridge used by plugin-backed
  storage
