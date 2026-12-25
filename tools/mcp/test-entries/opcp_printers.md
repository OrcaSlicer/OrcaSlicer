# OPCP printers

The design of this area's sweep tests. The rules every entry follows and the grades are in
[TESTS.md](../TESTS.md).

These tests drive OrcaSlicer against the OPCP printer simulator (`opcp-protocol-sim`) as a person drives a printer
on the LAN: through the Device tab, the print and send dialogs, the Storage tab and the calibration pages. A step
marked *(feature in progress)*, *(fix in progress, <gap>)* or *(reachability in progress)* describes behaviour, or a
way for MCP to reach a control, being built; its entry is adjusted when that lands. What all the tests share:

**The simulator.** One shared simulator serves three printers over OPCP. `opcp-sim-1t6`, "OPCP Sim 1T 6-slot", model
id `custom-generic-klipper-printer`: one tool, one 6-lane unit (`ams_id` 0) feeding T0, a chamber, fans 2 and 3,
lights `chamber_light`, `chamber_light2` and `work_light`. `opcp-sim-5t`, "OPCP Sim 5T",
`custom-generic-toolchanger-printer`: five tools T0 to T4, each loaded from its own spool holder `255 − n`, no unit, a
rack of three spare nozzles, a chamber, fan 3, lights `chamber_light` and `toolhead_light`, and
`support_tool_select`. `opcp-sim-5t4`, "OPCP Sim 5T AMS", the same model id: the 5T's build with a 4-lane unit
(`ams_id` 0) feeding T0, which starts loaded from its lane A1; T1 to T4 start empty. Its admin API, at the address
in `ORCA_OPCP_SIM`, gives each printer's
summary (`GET /api/opcp/printers`: address, port, access code, `clients`, `client_addrs`), its `push_status`
(`/status`), its manifest (`/manifest`), what it saw on MQTT and HTTP (`/log`) and its stored files (`/files?root=`),
and takes events (`POST .../event`, every argument a string) that change the printer as its hardware or its user
would. One of them, `flag {name, value}`, turns a manifest flag the app gates a control on (`support_pa_calibration`,
`support_flow_ratio_calibration`, `support_door_check`, `support_timelapse` or `support_skip_objects`) off or on. The
summary lists the flags turned off in `flags_off`; the printer pushes its new manifest unasked with its next report,
up to 5 s later, and answers the commands of a flag that is off `-19` "unsupported command".

**Its own app.** Each test is `launch: own` with `args: ["--bin", "{bin}"]`: it seeds a data folder of its own, not a
job's, with the default printer and `use_printer_agents` true in its conf (`seed_datadir()`, then `write_conf()`),
and runs its own app on it with `checks.launched()`, which stops the app on every path out, so no session and no
stored machine outlives the test. `start()` then gives it its presets and slots; on a folder `launch` did not seed it
leaves the preferences as it finds them, so `use_printer_agents` stays true. Its `sweep.json` entry is `optional`,
since the simulator is not reachable everywhere, so a sweep runs it only with `--optional` or when `--only` names
it; it has `needs: ["ORCA_OPCP_SIM"]`, so asked for without the simulator's address it stops the run; and it has
`locks` naming each printer it drives (`opcp-sim-1t6`, `opcp-sim-5t`, `opcp-sim-5t4`), with the `why` "drives a
printer of the shared OPCP simulator".

**Before anything changes**, in this order:
1. The simulator answers: `GET /api/opcp/printers` within 10 s, listing each printer the test drives. Otherwise the
   test fails once, naming the address, and runs nothing else.
2. Alone: each printer's `clients` is empty, waited for up to 30 s, since a test that just ended may still be
   closing its session. Otherwise the test fails naming the clients and their `client_addrs`: someone else
   (`opcpcheck-<device_id>-<n>`, a person's OrcaSlicer) is using the printer, and a reset would pull it from under
   them.
3. `reset` (with `files: "true"` where the entry says so), then `/status` reads `gcode_state` `IDLE` and
   `print_error` 0. A reset rebuilds the printer from its deployed configuration: time scale, test aids
   (`refuse_next`, `http_fail_next`, `files_list_limit`, `camera_orientation`, a held Wi-Fi value), manifest flags
   and nozzle rack included. It does not take back `cali_version` and `online.version`, which only move on, and it
   keeps the log.

**Connecting the app.** `opcp_sim.connect()` adds the printer as a person does, since the folder stores none:
`view_set {tab: "device"}`; the machine selector (`{class: "SideToolsPanel"}`, clicked at 100, 25) and its *Bind with
Access Code* (`{class: "PinCodePanel", index: 1}`, the second of its two bind rows, clicked at 60, 10); the dialog
"Connect the printer using IP and access code" with the printer's address (its first `TextInput`) and access code (the
field named `OrcaSecretForMcp`); *Connect*, pressed with `widget_click` at x 50, y 2: it acts on the mouse press, which
only a click at a point delivers (a plain `widget_click` sends the button's command, which it ignores), and the point
lies inside the 5 px of it the dialog shows, since the dialog cuts the button off *(an app bug being fixed)*. The
dialog then reads "Connecting to printer... The dialog will close later", waited for 30 s, and closes itself about 2 s
later, waited for 30 s. Then it waits, 60 s, until `printer_status` reads the printer connected and equal to the
deployed state below. A test that drives the 5T or the 5T AMS first installs `Generic ToolChanger Printer` 0.4 with `printer_install` and gives
`start()` its presets.

**The deployed state.** Each test's first check compares `printer_status` with these values; fields not listed are
not compared. Both printers: `connected` and `online` true, `state` `IDLE`, `stage_code` 255, `percent`,
`remaining_seconds`, `layer` and `total_layers` 0, `file` `""`, `error_code` 0, `print_type` `"idle"`,
`current_tool` 0; `temperatures`: each of `nozzles` `{current: 24, target: 0}`, `bed` `{24, 0}`, `chamber`
`{current: 24, target: 0}` (the current is null until the chamber reading lands, *fix in progress, S10*); `fans`
`{part: 0, aux: 0, chamber: 0}`; `light` false; `speed` `{level: 2, percent: 100}`; `homed_axes` `""`, `home_state`
`"idle"`; `hms` `[]`; `storage` and `timelapse` true; `firmware` the modules `ota` `1.1.0-sim`, `mcu` `v0.12.0-sim`
and `ams/<unit id>` `00.01.06.00` for each unit, in any order. Every slot below is `{empty: false, rfid_state:
null}` unless it says empty, and an empty slot is `{empty: true, type: "", color: "00000000"}`.

| | `opcp-sim-1t6` | `opcp-sim-5t` | `opcp-sim-5t4` |
|---|---|---|---|
| `name`, `model`, `printer_type` | OPCP Sim 1T 6-slot, Generic Klipper Printer, `custom-generic-klipper-printer` | OPCP Sim 5T, Generic ToolChanger Printer, `custom-generic-toolchanger-printer` | OPCP Sim 5T AMS, Generic ToolChanger Printer, `custom-generic-toolchanger-printer` |
| `tools` | one: `{id: 0, temperature: {24, 0}, nozzle: {diameter: 0.4, type: "hardened_steel"}, filament: true, slot: {ams_id: 0, slot_id: 0}}` | five, ids 0 to 4, each with that temperature and nozzle, `filament` true and `slot` its own holder `{255 − n, 0}` | five, ids 0 to 4, each with that temperature and nozzle; T0 `filament` true, `slot` `{0, 0}`; T1 to T4 `filament` false, `slot` null |
| `units` | `{id: 0, tools: [0], humidity_percent: 35, temperature: 24, dry_status: 0, dry_minutes_left: 0}`, slots 0 to 5: PLA `F72323FF`, PLA `FFFFFFFF`, PETG `161616FF`, PLA `2850E0FF`, empty, empty | none: `[]` | `{id: 0, tools: [0]}`, the 1T6's environment, slots 0 to 3: PLA `F72323FF`, PLA `FFFFFFFF`, PETG `161616FF`, PLA `2850E0FF` |
| `spool_holders` (each `slot_id` 0) | 255 ABS `E0E0E0FF` | 255 ABS `E0E0E0FF`, 254 TPU `28A745FF`, 253 PLA `FFC107FF`, 252 PLA `8E44ADFF`, 251 ASA `FF6F00FF` | as the 5T's, but 252 PETG `8E44ADFF` |

**`opcp_sim.py`.** The tests' shared module, beside `checks.py`: the admin API's reads and `event()`, the three
checks above, `connect()`, the deployed state as data, `mark()`, `sent()`, `answer()`, `http()`, `download()` and
`upload()`.
`mark()` notes the log's last entry. `sent(command)` gives the requests of that command the printer got after the
mark, each `in` entry's payload without `sequence_id`; `answer()` gives a request's reply (`result`, `reason` and its
data) from the `out` entry of the same `sequence_id`, and fails naming the entry when the log cut its payload at 8192
characters. `http()` gives the HTTP entries after the mark, each its method and path with query, its status and its
size. `download()` is a GET of a stored file over the printer's own HTTP with its access code as `X-Api-Key`, as the
app downloads; `upload()` stores a file in `gcodes` the same way, by the three requests of OPCP 07's "Uploading a
file", as another client would. The log keeps the last 500 entries, about 40 minutes of an idle printer and less while it prints, so
each step reads it within its own wait.

**Reading back.** Each step is read from both sides: what the printer got and did, through `/log`, `/status`, the
summary and `/files`, and what the app shows, through `printer_status`, and for what only the Device tab shows,
`widget_list`, the windows `window_list` lists, `app_state.dialogs` and `app_state.notifications`. What the app tells
a person of the printer, a refusal's reason ("The printer refused the command: …") or the chamber's note, comes as a
modal dialog titled "Orca Slicer information" on every system: a check reads its message from `app_state.dialogs`
with its whitespace normalised, since the dialog wraps long lines, and answers it OK. A payload is
compared on the fields the entry writes.

A D notice is the modal “Orca Slicer information”. In the English UI, check its entire message with whitespace normalised and answer OK once. Check `window_list` for `DeviceErrorDialog` independently, including while the notice is open. After dismissal, sample the dialogs and error windows every 0.5 s for 5 s following the last report or reply under test: no further information dialog or error window, and no `system.uiop` since the action. `reply_next` supplies one reply without executing the command.

A request the app must not send is checked absent from `sent()` once the
printer's clock, read from its log, has run 5 s past the action, its report period while idle (`reported()`). The log
keeps no keep-alive report, so a quiet printer can log nothing for longer: the wait asks the printer's identity over
its own HTTP (`GET /`), which the log records with the printer's time.

**Time.** The simulator's clock runs at the scale the event `speed {value}` sets, 1 after a reset. A test that
waits for a print, a calibration, a drying or an update sets the scale its entry gives and leaves it so. Homing and
the steps of a filament change run at five times the scale: at scale 1 the 1T6 homes in 0.6 s and the 5T in 2.4 s.
Heating runs at a quarter of the scale, never slower than real time.

**Pressing controls.** Most of the Device tab is drawn by its widgets, so a control is pressed by its label where it
has one, else by `{class, index}` and a point inside it, as the machine selector and its *Bind with Access Code* are
(see Connecting the app). A switch of the Print Options dialog is an unlabelled `CheckBox` toggle, named by the label
on the `widget_list` line after it, and read by its `[checked]`; so is a switch of the AMS settings window. On the
Status page:
- The target fields of the nozzle, the bed and the chamber are the page's `wxTextCtrl`s from top to bottom. A target
  is typed (`widget_set_value` with `submit: false`) and Enter pressed (`keyboard_press` Return), as a person does;
  the field sends a target once per change, so leaving it afterwards sends nothing more.
- The extruder column's arrows are the unlabelled buttons above its "Extruder" label: the upper one retracts, the
  lower one extrudes. Of the bed's buttons labelled "10", the first raises the bed and the second lowers it.
- The jog ring is `{class: "AxisCtrlButton"}`, 258 px square: X −10 at its outer left (48, 129), Y +10 at its outer
  top (129, 48), Home at its centre (129, 129); a press acts on the segment under it.
- The fan button is `{class: "FanSwitchButton"}`; it opens the fan panel, a modal dialog listing each fan's name, and
  a fan's *+* is the right end of its row, `{class: "FanOperate", index}` at (145, 14), the rows in the panel's order.
  The panel is closed with `dialog_answer` close. The lamp is `{class: "ImageSwitchButton", label: "Lamp"}`.
- Unit A's slots are `{label: "A1", class: "AMSLib"}` to A6 (a spool holder "Ext"), picked at their centre; a slot's
  edit strip is its foot, (26, 62). The humidity icon is `{label: "A humidity"}`; the unit's settings icon is
  `{class: "wxStaticBitmap", index: 0}`; each lane's tag re-read control is `{class: "AMSrefresh", index}`, in lane
  order. *Load* and *Unload* are enabled a moment after a slot is picked, so a step waits for that.
- While a filament change runs, the step panel shows only its title, "Filament loading..." or "Filament
  unloading...": clicking the title opens the step list (a `list` whose rows are the steps) with its *Retry* and
  *Stop*.

The Storage tab's cards are rows named after their files, and the calibration dialog's stages a `list` whose rows
are their names. Several of the tab's controls act on mouse-down: those drawn by Orca are clicked at a point inside
them (*Connect*, *Start Calibration*, the camera settings icon); a native one is reached by its label where that
takes the press (a resolution). Text a widget paints is not in
`widget_list`; where only paint shows a value, the entry checks it on the printer's side and says so under **Not
checked**. The error window (`DeviceErrorDialog`), the stop question and the update question are not modal:
`window_list` lists them, and they are closed with Escape (`keyboard_press` on their ref) or their button's
`widget_click`.

**What they leave.** Nothing in a job's data folder. Each entry's **Leaves** names what it leaves on the printer,
which the next OPCP test's reset takes back.

## `test_opcp_connect`
`test_opcp_connect.py` · Python

**Tests:** Finding and keeping an OPCP printer: SSDP discovery of both printers; adding the 1T6 by address with a
wrong access code, then the right one; the connection lost and regained by itself when the printer goes offline and
back; and the units following the manifest the printer pushes when a unit is unplugged, plugged back and changes its
lane count, with no restart. It locks both printers, since discovery reads both.

**Starts from:** Its own data folder and app (see the area's intro), `start()` on the Klipper printer, the three
checks of both printers, and the Device tab; not `connect()`: the scenarios add the printer themselves.

**Leaves:** On the 1T6, unit 0 with 8 lanes.

**Decides by:** Exits 1 when a check prints FAIL or on an uncaught exception.
- Discovery: within 90 s, since the app's search backs off to a round a minute, the machine selector's Other Device
  lists a row labelled with each printer's name and address with port, as the summary gives them: "OPCP Sim 1T
  6-slot (192.168.88.243:8280)" and "OPCP Sim 5T (192.168.88.244:8280)" *(feature in progress: the rows take the
  printer's name as their label)*.
- Wrong access code: the add dialog with the 1T6's address and `00000000`, *Connect*: its probe reads the printer's
  identity, not the code, so the app adds the printer and opens its session, which the printer refuses (CONNACK 5).
  Within 30 s a modal dialog opens over the add dialog, which still reads "Connecting to printer... The dialog will
  close later": its title "Orca Slicer information", its message exactly "Incorrect password". It is answered OK. The
  add dialog then stays open (its own close does not come once that dialog has been over it) and is closed with
  Escape; `app_state.dialogs` is then empty, `printer_status` replies exactly `{"connected": false}` and the 1T6's
  `clients` is empty.
- Right access code: `connect()` with the summary's address and access code `12345678`: the dialog reads
  "Connecting to printer... The dialog will close later" and closes itself. Within 60 s `printer_status` equals the
  1T6's deployed state; `clients` is exactly one id matching `orcaslicer-lan-opcp-sim-1t6-[0-9a-f]{8}`; `sent()`
  holds `pushing.pushall`, `info.get_version` and `info.get_capabilities`. Once the app writes its configuration
  (`until()`, 60 s, on `read_conf()`), `local_machines.opcp-sim-1t6` holds `dev_name` "OPCP Sim 1T 6-slot",
  `dev_ip` the address typed with the printer's port, `192.168.88.243:8280`, `printer_type`
  `custom-generic-klipper-printer`, `printer_agent_id` `orca` and `access_code` `12345678`.
- Offline: `online {value: "false"}`. Within 30 s `printer_status` reads `connected` true and `online` false, and
  the Update tab's caption reads "OPCP Sim 1T 6-slot(Offline)" *(fix in progress, S6)*; `clients` is empty.
  `online {value: "true"}`: within 120 s, the app's retry wait included, `printer_status` equals the deployed state
  again, `clients` is the one id read after the add (its suffix is random for each app run, so it is read: the check
  is that the same app came back), and `sent()` since the event holds a `pushing.pushall`: the regained session ran
  the handshake. Sampled every second through both waits, `printer_status` never read `connected` false and
  `app_state.dialogs` stayed empty: the printer stayed selected.
- Units follow the manifest, each within 30 s:
  - `unit_plug {ams_id: "0", present: "false"}`: `units` `[]`; `spool_holders` as deployed; `tools[0]` `{filament:
    true, slot: {0, 0}}`: the tool keeps the filament it holds while its unit is away.
  - `unit_plug {ams_id: "0", present: "true"}`: `units` the deployed unit 0.
  - `unit_lanes {ams_id: "0", lanes: "4"}`: unit 0's slots exactly slots 0 to 3 as deployed.
  - `unit_lanes {ams_id: "0", lanes: "8"}`: slots 0 to 3 as deployed, 4 to 7 empty.
  - Throughout, `clients` is that one id and `app_state.dialogs` is empty: no restart, no question.

**Not checked:**
- CONNACK return code 4 ("Connect ... failed!"): the simulator refuses a code only with 5.
- That the refusal clears the stored access code: the conf may not be written before the right code replaces it.
- SSDP announcements and mDNS: the simulator only answers M-SEARCH. TLS and the Cloud relay: not on the LAN path.
- The offline link and text the selector paints ("Failed to connect to the printer").

**Strength:** Partial — the session is read on both sides, the refusal by its dialog and an empty client list, the
stored machine through the file and each topology change by the whole unit list, but discovery waits on its rows'
names.

## `test_opcp_status`
`test_opcp_status.py` · Python

**Tests:** What the Device tab shows from the 1T6's own reports, each changed by an event: an error raised while idle
with its window and the `system.uiop` its closing sends, the cancel code that opens none, HMS alerts, the firmware
versions and a newer one offered, the storage and timelapse flags; the Print Options dialog's switches with what each
sends, among them nozzle clumping detection and the purification at print end with its choice of filtering inside or
exhausting outside, which the 1T6 offers both; and its door option and clumping switch, each offered as the manifest
says. A running job's progress, speed and errors are in
`test_opcp_print`, and the stage text, shown only while a job prints or has finished, in `test_opcp_files`, which
finishes one; temperatures, fans and the light change only by the app's commands and are in `test_opcp_controls`.

**Starts from:** Its own data folder and app, `start()` on the Klipper printer, the three checks, `connect()`.

**Leaves:** On the printer: the prompt sound, step-loss recovery, tangle detection, first-layer inspection, AI
monitoring and nozzle clumping detection off; the purification at print end off (`air_purification` 0); sent files
stored; the print status snapshot on; the door detection off.

**Decides by:** Exits 1 when a check prints FAIL or on an uncaught exception. Each step's state is waited for, 30 s.
- The deployed state.
- Idle error: `idle_error {kind: "humidity"}`. `print_error` 117473393; `error_code` 117473393; `window_list` lists
  one error window whose text holds "Unknown error: 07008071" and that has no action button (the bundled
  catalogue has no entry for `07008071`). Escape closes it: `sent()` holds one `system.uiop` `{name: "print_error", action: "close",
  source: 1, type: "dialog", err: "07008071"}`, answered 0; `print_error` 0, `error_code` 0, no error window.
- D status: `idle_error {code: "0x0300D001"}`. `/status.print_error` and `printer_status.error_code` read 50384897. One notice reads “The chamber is too hot for the selected filament.” After OK, `firmware {value: "true"}` causes another `push_status (full)` carrying 50384897. No second notice. `clear_error`: both codes 0. After the cleared state has held for one report period, raising the same code again gives one fresh notice; clear it again, both codes 0.
- Cancel code: `idle_error {code: "0300400C"}`. `error_code` 50348044; once the printer has reported for 5 s after
  it, `window_list` lists no error window and `sent()` holds no `system.uiop`. `clear_error`: `error_code` 0.
- HMS: `hms_add {attr: "0x07000300", code: "0x00020001"}`: `hms` `["0700030000020001"]`. `hms_add {attr:
  "0x03000100", code: "0x00010002"}`: `["0700030000020001", "0300010000010002"]`. `hms_remove` of the first:
  `["0300010000010002"]`. `hms_clear`: `[]`. No error window opens throughout.
- Firmware: `firmware_offer {version: "1.2.0-sim"}`. `/status` `upgrade_state.new_version_state` 1; the Update tab
  reads the version "1.1.0-sim->1.2.0-sim" and *Update firmware* enabled; `firmware` is still the deployed list.
  `firmware_offer {version: ""}`: `new_version_state` 0, *Update firmware* disabled, the version "1.1.0-sim(Latest
  version)". The update itself is in `test_opcp_calibration`.
- Storage: `sdcard {value: "false"}`: `storage` false. `sdcard {value: "true"}`: true.
- Timelapse flag: `timelapse {value: "false"}`: `/status` `ipcam.timelapse` `"disable"`, `timelapse` false;
  `timelapse {value: "true"}`: `"enable"`, true.
- Print options: *Print Options* opens "Print Options", where "Auto-recover from step loss", "Allow Prompt Sound",
  "Filament Tangle Detection", "First Layer Inspection", "Enable AI monitoring of printing", "Nozzle Clumping
  Detection" and "Purify Air at Print End" read checked, and "Store Sent Files on External Storage" and "Print Status
  Snapshot" unchecked, each switch named by the label after its toggle (see Pressing controls). "Nozzle Clumping
  Detection" is one row with a toggle, and the dialog lists no `MultiSwitchButton`: the smart clumping mode is not
  offered. The purification's selector, the `SwitchBoard` named `purify_air_mode`, 300 × 26, with "Internal
  Circulation" drawn as its left half, pressed at (75, 13), and "Exhaust" as its right, at (225, 13), is listed (a
  selector lists itself enabled whether or not it takes presses, so presses decide that). Each switch below is set with `widget_click` on its toggle, its request
  checked, then sampled every 0.5 s for 5 s, which covers the switch's 3 s hold: it reads its new value throughout,
  and again when the dialog is closed with Escape and opened.
  - "Allow Prompt Sound" off: `print.print_option` `{sound_enable: false}`, answered 0;
    `print_options.sound_enable` false.
  - "Auto-recover from step loss" off: `{auto_recovery: false}`, answered 0; `print_options.auto_recovery` false.
  - "Filament Tangle Detection" off: `{filament_tangle_detect: false}`, answered 0;
    `print_options.filament_tangle_detect` false.
  - "First Layer Inspection" off: `xcam.xcam_control_set` `{module_name: "first_layer_inspector", control:
    false}`, answered 0; `xcam.first_layer_inspector` false.
  - "Enable AI monitoring of printing" off: `{module_name: "printing_monitor", control: false}`, answered 0;
    `xcam.printing_monitor` false.
  - "Store Sent Files on External Storage" on: `system.print_cache_set` `{config: true}`, answered 0; the summary's
    `print_cache` true.
  - "Print Status Snapshot" on: "Confirm Enable Print Status Snapshot" answered *Confirm*:
    `camera.ipcam_cap_pic_set` `{control: "enable"}`, answered 0; `ipcam.cap_pic` `"enable"`.
  - "Nozzle Clumping Detection" off: `{nozzle_blob_detect: false}`, answered 0; `print_options.nozzle_blob_detect`
    false.
  - "Exhaust" pressed on the selector: `{air_purification: 2}`, answered 0; `print_options.air_purification` 2;
    "Purify Air at Print End" still checked. "Internal Circulation": `{air_purification: 1}`, answered 0; 1. The
    selector's presses are checked by request and status only, since its halves are drawn.
  - "Purify Air at Print End" off: `{air_purification: 0}`, answered 0; `print_options.air_purification` 0. The
    selector no longer takes presses: "Exhaust" pressed, then once the printer has reported for 5 s, no
    `print.print_option` and `print_options.air_purification` still 0.
- Clumping flag: `flag {name: "support_nozzle_blob_detect", value: "false"}`: the open "Print Options" shows no
  "Nozzle Clumping Detection" once the printer's next manifest arrives; `value: "true"`: it shows again, unchecked.
- Door option: the printer's manifest says `support_door_check`, so "Print Options" shows "Open Door Detection",
  unchecked, while the summary's `door.config` reads 1, the printer's deployed setting (the app shows the setting it
  last sent, off at first). Its selector (the `SwitchBoard` named `open_door_mode`, 200 × 26) has "Notification" as its left half, pressed at
  (50, 13), and "Pause printing" as its right, at (150, 13); the dialog enables it as it opens with the option on.
  Each change is read in its request, its reply, `door.config` and the toggle:
  - "Open Door Detection" on: one `system.set_door_stat` `{config: 1}`, answered 0; `door.config` still 1; the
    toggle checked. The dialog closed with Escape and opened, so the selector takes presses.
  - "Pause printing": `{config: 2}`, answered 0; `door.config` 2. "Notification": `{config: 1}`, answered 0;
    `door.config` 1.
  - A refusal: `refuse_next {command: "system.set_door_stat", result: "-19", reason: "door sensor not ready"}`, then
    "Pause printing": answered -19 "door sensor not ready"; the app tells "The printer refused the command: door
    sensor not ready"; `door.config` still 1, the toggle still checked.
  - "Open Door Detection" off: `{config: 0}`, answered 0; `door.config` 0; the toggle unchecked.
  - `flag {name: "support_door_check", value: "false"}`: the open dialog, which refreshes itself every second, shows
    no "Open Door Detection" once the printer's next manifest arrives; `value: "true"`: it shows again, unchecked.
  - D reply followed by matching status: reopen Print Options. “Open Door Detection” is unchecked, `door.config` is 0 and both status error codes are 0. `reply_next {command: "system.set_door_stat", result: "0", err_code: "0x0300D002"}`, then press the toggle: one `system.set_door_stat {config: 1}`, answered 0 with `err_code` 50384898. The simulator did not execute the command: `door.config` remains 0 and both status error codes remain 0. One information dialog reads “Chamber temperature cannot be set while low-temperature filament is loaded.” Answer OK, close Print Options and immediately raise `idle_error {code: "0x0300D002"}`. Both status error codes read 50384898. No second information dialog, error window or `system.uiop` through the observation window. `clear_error`: both codes return to 0; `door.config` remains 0. Reopen Print Options: “Open Door Detection” is checked while simulator `door.config` remains 0.

**Not checked:**
- The error window's action buttons, and with them `print.buzzer_ctrl` and `print.auto_stop_ams_dry`: the app
  offers them only for codes its catalogue knows, and the bundled catalogue has no entry for `07008071`. `print.refresh_nozzle`
  is checked through *Printer Parts* in `test_opcp_multitool`.
- The command-specific temperature wording, including macOS’s modeless chamber warning: these scenarios exercise the generic catalogue path on Linux. The negative GUI checks cover the stated observation window, not transient windows.
- Duplicate delivery of the same reply sequence is not exercised by `reply_next`.
- The HMS rows and the firmware module list as the tab shows them: the rows' descriptions come from that catalogue,
  and the Update tab lists `ota` and Bambu's modules only (S12); `printer_status` stands for both.
- The build-plate detection: its label and text follow the detection type the printer reports.
- The AI detections under AI monitoring: OPCP gives them no signal.
- The half the purification selector shows: it is drawn, as the door selector's is.
- A printer that purifies only inside (`support_air_purification` 1): in `test_opcp_multitool`, on the 5T.
- A printer that does not purify (`support_air_purification` 0), and a level above the manifest's never being sent:
  the simulator has no such printer and the 5T's dialog cannot ask for outside; the unit test "An OPCP printer's
  clumping, air-printing and purification options follow its manifest" covers both.
- Whether the door option shows the printer's own setting: no status field reports it, so the option starts off in
  each app and shows what the app last set.
- The half the door selector shows, and that a refusal puts it back: it is drawn, and its labels too. The unit test
  "A refused door setting puts back the one an OPCP printer had" covers the setting a refusal puts back.
- The Wi-Fi signal: `printer_status` does not report it, and the tab draws it as an icon.

**Strength:** Strong — each reported change is checked exactly in `printer_status` and in what the tab shows, and
each command a dismissal or a switch sends by its payload, reply and effect on the printer.

## `test_opcp_controls`
`test_opcp_controls.py` · Python

**Tests:** The Device tab's controls on the idle 1T6: extrude refused cold by the app and once by the printer, the
nozzle, bed and chamber targets (the chamber's refused below 40 °C), jog with the home-first prompt, home, a jog the
printer refuses with its reason shown, extrude and retract, the fans the manifest offers, the lamp, motors off, a
command refused while the printer's firmware restarts, emergency stop and the G-code console. The speed control acts
only while printing and is in `test_opcp_print`; tool select is in `test_opcp_multitool`, and its absence without
`support_tool_select` is a unit case.

**Starts from:** Its own data folder and app, `start()` on the Klipper printer, the three checks, `connect()`.

**Leaves:** On the printer: heaters off, no axis homed, the aux and exhaust fans at 10 %.

**Decides by:** Exits 1 when a check prints FAIL or on an uncaught exception. The steps run in this order; each
reads `sent()` and `answer()` from its own mark, and waits 30 s for its state.
1. The deployed state.
2. Extrude cold: *Extrude*, the extruder column's down arrow, opens "Warning", "Please heat the nozzle to above
   170℃ before loading or unloading filament.", answered OK; `sent()` holds no `print.set_extrusion_length`.
3. Nozzle 200 typed in its target field and Enter pressed: one `print.set_nozzle_temp` `{extruder_index: 0,
   target_temp: 200}`, answered 0; `tools[0].temperature.target` and `temperatures.nozzles[0].target` 200; the
   current reaches 198 or more on both sides.
4. Bed 60: `print.set_bed_temp` `{temp: 60}`, answered 0; bed target 60, current 58 or more.
5. Chamber 35: `print.set_ctt` `{ctt_val: 35}`, answered -4 "targets below 40 °C turn chamber control off"; the app
   tells "When you set the chamber temperature below 40℃, the chamber temperature control will not be activated,
   and the target chamber temperature will automatically be set to 0℃." (see Reading back); `/status` `ctt` 0,
   chamber target 0. Chamber 45, answering OK to "If the chamber temperature exceeds 40℃, …" when it asks: `{ctt_val: 45}`, answered 0; `ctt` 45, chamber target 45, and within 60 s the current above
   24 *(fix in progress, S10)*.
6. Jog unhomed: X −10, the ring's outer left, opens "Confirm" (*Go Home*, *Close*); *Close*: `sent()` holds no
   `print.xyz_ctrl` and no `print.home`. Again, *Go Home*: `print.home` `{axes: "xyz"}`, answered 0 as soon as it was
   sent to the firmware; `/status` `home_state`, sampled every 0.1 s, reads `"homing"` and then `"idle"`;
   `printer_status` `homed_axes` `"xyz"` and `home_state` `"idle"`; the summary's position `[150, 150, 0]`.
7. Jog: X −10: `print.xyz_ctrl` `{axis: "X", dir: -1, distance: 10}`, answered 0, x 140. Y +10, the outer top:
   `{axis: "Y", dir: 1, distance: 10}` *(fix in progress: no Y/Z flip)*, answered 0, y 160. Z bed-up "10": `{axis:
   "Z", dir: -1, distance: 10}`, answered -19 "move to -10.0 mm is past the axis's range"; the app tells "The printer
   refused the command: move to -10.0 mm is past the axis's range"; z 0. Z bed-down "10": `{axis: "Z",
   dir: 1, distance: 10}`, answered 0, z 10.
8. Extrude hot: *Extrude*: `print.set_extrusion_length` `{extruder_index: 0, length: 10}`, answered 0; *Retract*:
   `{extruder_index: 0, length: -10}`, answered 0; no dialog opens. `refuse_next {command:
   "print.set_extrusion_length", result: "-19", reason: "the extruder is busy"}`, then *Extrude*: answered -19 "the
   extruder is busy"; the app tells "The printer refused the command: the extruder is busy".
9. Fans: the fan button opens the fan panel, whose fans are exactly "Parts", "Aux" and "Exhaust", as the manifest
   offers *(fix in progress, C6)*. Raising each once from off: `print.set_fan` `{fan_index: 1, speed: 10}`, then
   `{2, 10}`, then `{3, 10}`, each answered 0; `/status` `fan_gear` 26, then 6682, then 1710618; `fans` `{part: 10,
   aux: 0, chamber: 0}`, then `aux` 10, then `chamber` 10.
10. Lamp: *Lamp*: `system.ledctrl` `{led_node: "chamber_light", led_mode: "on"}` and `{led_node: "chamber_light2",
    led_mode: "on"}`, each answered 0; `lights_report` `chamber_light` and `chamber_light2` on, `work_light` off;
    `light` true. Again: both `"off"`; `light` false.
11. Motors off *(feature in progress)*: the *Motors off* button under the ring: `print.motors_off` `{}`, answered 0;
    `homed_axes` `""` on both sides. Home, the ring's centre: `print.home` `{axes: "xyz"}`; `homed_axes` `"xyz"`.
12. Firmware restarting: `firmware {value: "false"}`, then Home: `print.home` answered -6020 "printer firmware is
    not connected"; the app tells "The printer refused to home: printer firmware is not connected".
    `firmware {value: "true"}`: the summary's `firmware` true; `printer_status` `online` true, `state` `IDLE`, and
    `tools` and `temperatures.nozzles` as before the event: the tool block the printer withdrew is back.
13. Emergency stop *(feature in progress)*: with the nozzle at 200, the bed at 60, the chamber at 45 and the three
    fans at 10 %, the *Emergency stop* button in the Control header, which acts without asking:
    `print.emergency_stop` `{}`, answered 0. Once the summary reads `firmware` true again (the printer restarts its firmware for 4 s): `/status`
    nozzle and bed targets 0, `ctt` 0, `fan_gear` 1710592, `homed_axes` `""`; `printer_status` targets 0, `fans`
    `{part: 0, aux: 10, chamber: 10}`, `homed_axes` `""`, `state` `IDLE`.
14. Console *(feature in progress)*: *Console* in the Control header opens the window "G-code Console", with *Hide
    temperatures* and *Show source* on; a line is typed in its `console_input` and sent with *Send*, and its
    `console_output` shows it as "<time>  >   client <column padding><line>". `M115`: `print.gcode_line`
    `{param: "M115\n"}`, answered 0; the reply is a plain ack and adds nothing to the log. `M999`: `{param: "M999\n"}`,
    answered 0. `G1 X10` on the unhomed printer: answered -4 "Must home axis first", which the console shows as
    "<time>  !! <column padding>The printer refused the command: Must home axis first".

**Not checked:**
- What the printer prints, from status `console`: the deployed simulator reports none. How the entries are read is
  covered by unit cases (`[Console]` in `test_device_manager_integration.cpp`).
- The printer's own cold refusal ("nozzle too cold to extrude"): the app's check, at the same 170 °C, sends nothing
  below it; step 8's refusal stands for the printer refusing an extrusion.
- Where the head is, from the app: `printer_status` has no position, so jogs are read back on the printer only.
- Temperatures past reaching the target within 2 °C: they follow a curve.
- `ledctrl`'s timing fields and `xyz_ctrl`'s `mode`: no rule fixes them.
- Whether the chamber's heating-mode question opens at 45: it follows the app's switch temperature.
- What the emergency stop does to a job: no job runs here.
- What the app shows of the tools while the firmware is away: the printer's full report then carries no tool block,
  and the entry checks only that the tools are back.

**Strength:** Strong — every control is checked by its exact payload and reply, its effect on the printer and what
`printer_status` reads back, and each refusal by its reason as the person sees it.

## `test_opcp_filament`
`test_opcp_filament.py` · Python

**Tests:** The 1T6's unit on the Device tab: slots shown as the printer reports them filled, empty, unknown and
unconfigured; a slot edited through the slot dialog; a load and an unload; a tag read and re-read; the filament
backup and air-printing detection switches; drying refused
outside the unit's range, started, stopped, and cooling after it runs out; and a stalled change retried, then another
aborted.

**Starts from:** Its own data folder and app, `start()` on the Klipper printer, the three checks, `connect()`.

**Leaves:** On the printer: A6 PETG `00AE42FF`, A4 a tagged PLA `0000FFFF`, no filament in T0, filament backup
and air-printing detection off.

**Decides by:** Exits 1 when a check prints FAIL or on an uncaught exception. A slot is named by its label on the
tab, A1 to A6 for `slot_id` 0 to 5, and picked by that name (see Pressing controls). Every slot check reads unit
0's whole slot list, each slot not named as deployed; each step waits 30 s, a load or unload 60 s.
- The deployed state.
- Slot display:
  - `slot_set {ams_id: "0", slot_id: "4", type: "PETG", idx: "OFYPdQJh", color: "00AE42", tmin: "220", tmax:
    "260"}`: `slot_id` 4 `{type: "PETG", color: "00AE42FF", empty: false}`.
  - `slot_empty {ams_id: "0", slot_id: "1"}`: `slot_id` 1 empty. `slot_unknown {ams_id: "0", slot_id: "2"}`:
    `slot_id` 2 `{empty: false, type: ""}`.
  - `slot_configured {ams_id: "0", slot_id: "5", value: "false"}`: the slot ids are exactly 0 to 4.
  - `reset`: the deployed slots, and the session stays (`clients` unchanged).
- Empty slot: A5 picked, *Load* is disabled and nothing is sent *(fix in progress: empty slots take no load)*.
- Slot edit: A6 picked, its edit strip opens "AMS Materials Setting"; Generic PETG; colour `00AE42`, none of the
  colour picker's swatches (`control`s named by their hex), so typed as `00AE42FF` into the hex field (`{css:
  "#hexInput"}`) of the web dialog "Color Picker" that the picker's `panel` "Custom color picker" opens, and its *OK*
  (`{css: "#confirmBtn"}`) pressed; *Confirm*:
  `print.ams_filament_setting` `{ams_id: 0, slot_id: 5, tray_id: 5, tray_type: "PETG", tray_info_idx: "OFYPdQJh",
  tray_color: "00AE42FF", nozzle_temp_min: 220, nozzle_temp_max: 260}`, answered 0 with the same; `slot_id` 5
  `{type: "PETG", color: "00AE42FF", empty: false}`.
- Load: A3 (PETG, 230 to 260 ℃) picked, *Load*: `print.ams_change_filament` `{ams_id: 0, slot_id: 2,
  extruder_id: 0, curr_temp: 210, tar_temp: 245}`, answered 0. Sampled every 0.2 s, `/status` `ams_status` reads
  the steps 264, 258, 259, 260, 261, 263 in that order (a step may be missed, none out of order), then 0; the step
  panel's title "Filament loading..." shows while they run and hides after; `tools[0]` `{filament: true, slot: {0, 2}}`.
- Unload: *Unload*: `{ams_id: 0, slot_id: 255, extruder_id: 0, curr_temp: 210, tar_temp: 210}` (the app sends 210 for
  both hints of an unload), answered 0; steps 258, 259, 260, 264, then 0; `tools[0]` `{filament: false, slot: null}`.
- Tag: `rfid_insert {ams_id: "0", slot_id: "3", type: "PLA", idx: "OFDSrzZ8", color: "0000FF", tmin: "190", tmax:
  "230"}`: A4 reads `rfid_state` `"reading"`, then `{type: "PLA", color: "0000FFFF", rfid_state: "done"}`. A4's
  re-read control, pressed again while a press sends nothing within 3 s (the control ignores a press while it still
  plays the reading animation, which the tab stops at its own refresh, and nothing shows that):
  `print.ams_get_rfid` `{ams_id: 0, slot_id: 3}`, answered 0; `"reading"`, then `"done"`. The
  spool holder offers no re-read control: the tab has exactly unit A's six, so a seventh `{class: "AMSrefresh",
  index: 6}` is refused as past the 6 matches *(fix in progress: re-read only on units with a tag reader)*. The tagged
  slot's edit dialog, confirmed, sends no `print.ams_filament_setting`.
- Filament backup: the unit's settings icon opens the AMS settings window, where "AMS filament backup" reads
  checked. Off: `print.print_option` `{auto_switch_filament: false}`, answered 0; `print_options.auto_switch_filament`
  false; sampled every 0.5 s for 5 s, covering the switch's 3 s hold, it reads unchecked throughout.
- Air printing: the manifest says `support_air_print_detect`, so the same window shows "Air Printing Detection",
  checked as `print_options.air_print_detect` is. Off: `{air_print_detect: false}`, answered 0;
  `print_options.air_print_detect` false; sampled every 0.5 s for 5 s, covering the switch's 3 s hold, it reads
  unchecked throughout. `flag {name: "support_air_print_detect", value: "false"}`: the open window, which the Status
  page refreshes with each report, shows no "Air Printing Detection" once the printer's next manifest arrives;
  `value: "true"`: it shows again, unchecked.
- Drying: unit A's humidity icon opens "AMS Dryness Control", which shows the unit's humidity a moment after it
  opens, waited for. At 70 ℃ the window comes to read "Sim Box 6 maximum drying temperature is 65℃.", *Start* is
  disabled, and nothing is sent. 45 ℃ for 2 h, within both the unit's range (45 to 65 ℃) and Generic PLA's limit
  (its softening temperature, 45 ℃, as it has no drying data): typing disables *Start*, and the window enables it
  when it checks the values again at the unit's next report, waited for 30 s. *Start* shows the window's guide page
  (its tab "Guide Page" checked), whose own *Start* sends `print.ams_filament_drying` `{ams_id: 0, mode: 1, temp: 45,
  duration: 2}`, answered 0; `dry_status` 2 on both sides, `dry_minutes_left` 119 or 120; the
  window, opened again, reads "Drying" as its status, with its phase ("Drying-Heating" while the unit heats). *Stop*: `{ams_id: 0, mode: 0}`, answered 0; `dry_status` 0.
- Drying runs out: `speed {value: "20"}`, `unit_dry {ams_id: "0", minutes: "5"}`: `dry_status` 2; when its five
  minutes end with the unit above 40 °C, `dry_status` 3 while it cools, then 0, waited for 120 s; while it reads 3
  the window comes to offer no *Stop*, a moment after the printer reads 3 since it follows at its own refresh, and
  does not offer it again *(fix in progress, F15)*. Then `speed {value: "1"}`, so the changes below run long
  enough to stall.
- Stall retried: A2 (PLA) loaded into the empty T0: `{ams_id: 0, slot_id: 1, extruder_id: 0, curr_temp: -1,
  tar_temp: -1}`: with no slot in the current tool the app lacks one of the two records, so both hints are -1,
  which is OPCP 06's "no hint". While it runs, `change_stall`: `print_error` 117456993; `error_code`
  117456993; an error window holds "0700-4061". Escape: `system.uiop` with `err` `"07004061"`, answered 0;
  `error_code` 0. The step panel, opened by its title, *Retry*: `print.ams_control` `{param: "resume"}`, answered
  0; the change ends with `tools[0]` `{filament: true, slot: {0, 1}}`. *Unload*: `tools[0]` empty.
- Stall aborted: A3 loaded, `change_stall`: `error_code` 117456994, a window holding "0700-4062", closed with
  Escape (`err` `"07004062"`). The step panel, opened by its title, *Stop* *(fix in progress, F8)*:
  `print.ams_control` `{param: "abort"}`, answered 0; `ams_status` 0; `tools[0]` `{filament: false, slot: null}`; the
  step panel's title hidden.

**Not checked:**
- The step panel's step names and its tool caption, and the slots' colours as drawn: painted (F9 changes the
  caption).
- The edit's `setting_id` value (sent, but this test does not compare it).
- The AMS settings' tag-reading switches (`print.ams_user_setting`), the soft-temperature refusals and the inventory's `remain`: no
  control here changes them. `print.auto_stop_ams_dry`: only a catalogued error's action sends it.
- Drying's `filament`, `humidity`, `rotate_tray`, `cooling_temp` and `close_power_conflict` fields.

**Strength:** Strong — slot states are checked as whole lists, every command by its payload and reply, and each
change's steps by their order on the printer; the step panel's drawing is left to the eye.

## `test_opcp_multitool`
`test_opcp_multitool.py` · Python

**Tests:** The 5T: five tools with their nozzles and spool holders 255 to 251, tool select, unloads and loads from a
tool's own spool holder with that tool's `extruder_id`, a holder's filament set on a tool past T1, the fans a printer
without an aux fan offers, a print on two tools of a printer without a unit, and on the 5T AMS, whose unit feeds T0,
one mapped to a lane and a holder, the calibration steps only a multi-tool printer has, the nozzle rack's spares and a swap, and the purification at print end of a
printer that purifies only inside.

**Starts from:** Its own data folder and app; `Generic ToolChanger Printer` 0.4 installed, then `start(client,
printer="MyToolChanger 0.4 nozzle", process="0.20mm Standard @MyToolChanger", filaments=["Generic PLA
@MyToolChanger"] * 3, colours=["#F72323", "#26A69A", "#FFC107"])`; the three checks of the 5T and the 5T AMS, `connect()` to the 5T.

**Leaves:** On the 5T: `opcp_multitool.gcode.3mf` stored, the calibration finished, T3's holder PETG, T3 on the rack's
0.6 nozzle (id 6), the time scale 10. On the 5T AMS: `opcp_multitool.gcode.3mf` stored, its print stopped.

**Decides by:** Exits 1 when a check prints FAIL or on an uncaught exception. Each step waits 30 s, a load 60 s.
Tools are named as OPCP numbers them, T0 to T4; the tab's selector calls T*n* "Toolhead *n*+1". A spool holder is
picked as a person does: its tool's pane by the buttons "T1" to "T5" (T*n* is "T*n*+1"), then the holder, `{label: "Ext T<n>", class: "AMSLib"}`.
- The deployed state.
- Tool select: the tool selector, a choice of "Toolhead 1" to "Toolhead 5", set to "Toolhead 3":
  `print.select_extruder` `{extruder_index: 2}`, answered 0; `current_tool` 2.
- Holder unload and load: every tool starts loaded from its own holder. T2's holder (253), *Unload*:
  `print.ams_change_filament` `{ams_id: 253, slot_id: 255, extruder_id: 2, curr_temp: 210, tar_temp: 210}` (the
  app's hints of an unload), answered 0; `tools[2]` `{filament: false, slot: null}`. Picked again, its tool now
  empty: *Unload* disabled. *Load*: `{ams_id: 253, slot_id: 0, extruder_id: 2, curr_temp: 210, tar_temp: 210}`, both
  hints from the holder, answered 0. At
  `ams_status` 262 the step panel, opened by its title "Filament loading...", offers *Done* and *Retry* (and *Stop*);
  *Done*, pressed within the printer's 20 s wait for it: `print.ams_control` `{param: "done"}`, answered 0. Then
  every tool as deployed.
- The same on T4's holder (251, ASA): *Unload* `{ams_id: 251, slot_id: 255, extruder_id: 4, curr_temp: 210,
  tar_temp: 210}`; `tools[4]` empty; *Unload* disabled; *Load* `{ams_id: 251, slot_id: 0, extruder_id: 4, curr_temp:
  255, tar_temp: 255}`, the middle of the ASA's 240 to 270 ℃ as 210 is of T2's PLA's 190 to 230 ℃; *Done*; every tool as
  deployed.
- Fans: the fan panel's fans are exactly "Parts" and "Exhaust". Parts raised once: `print.set_fan` `{fan_index:
  1, speed: 10}`, answered 0; `fans.part` 10.
- Holder edit on a tool past T1: T3's holder (252, deployed Generic PLA) picked, its edit strip at (26, 62), the
  point `test_opcp_calibration` opens Ext T1's with, opens "AMS Materials Setting"; Generic PETG, *Confirm*: the press
  is not held by a dialog it opens (a check that took the printer for a Bambu two-nozzle one refused any filament
  here, PLA with the window "PLA is not supported by right extruder.") and "AMS Materials Setting" closes; one
  `print.ams_filament_setting` `{ams_id: 252, slot_id: 0, tray_type: "PETG", tray_info_idx: "OFYPdQJh"}` (Generic
  PETG's id, which the tool changer's preset inherits) is sent, answered 0; `/status` `vir_slot` 252 reads
  `tray_type` `"PETG"`.
- A print on two tools: two 20 mm cubes, the second on filament 3, saved as `opcp_multitool.3mf`, sliced;
  `print_start`. The 5T reports `support_nozzle_offset_calibration` 2, so "Send print job" lists, besides
  Timelapse, Auto Bed Leveling and Flow Dynamics Calibration, "Nozzle Offset Calibration",
  whose switch is one segment wider than Timelapse's: Auto, On and Off. Each option's switch is found as the
  `PrintOptionItem` named by its key and pressed at a segment's centre as in `test_opcp_print`: Timelapse *Off*,
  Auto Bed Leveling *Off*, Flow Dynamics
  Calibration *Off*, Nozzle Offset Calibration *On*. *Send*. The 5T has no unit, so the dialog maps nothing, as for a printer without
  an AMS (the printer then prints each filament on the tool its G-code names, which no step checks):
  `print.project_file`
  `{param: "Metadata/plate_1.gcode", file: "opcp_multitool.gcode.3mf", timelapse: false, auto_bed_leveling: 0,
  extrude_cali_flag: 0, nozzle_offset_cali: 1}` exactly, with no `filament_mapping` (an unmapped start, OPCP 06),
  answered 0. The printer's reports after the start, as its log holds them, set `stg_cur`, leaving out 0 and the
  idle values 255 and -1, to 39 (nozzle offset calibration) alone before `gcode_state` `RUNNING`. `state` reaches `RUNNING` within 60 s, the 20 s
  calibration running at time scale 1; the job panel's
  *Stop*, once enabled, opens the window "Cancel print", "Are you sure you want to stop this print?", *Yes*:
  `print.stop`, answered 0; `state` `FAILED`, `error_code` 50348044, and once the printer has reported for 5 s
  after it, no error window.
- Calibration steps: `speed {value: "10"}`; *Calibration* opens "Calibration" with "Bed leveling", "Vibration
  compensation", "Motor noise cancellation", "Nozzle offset calibration" and "Nozzle clumping detection Calibration"
  checked, "High-temperature Heatbed Calibration" unchecked, and no "Micro lidar calibration" (the dialog's message
  lists each step as "[x] name" or "[ ] name"). *Start Calibration*, which acts on mouse-down, so it is clicked at a
  point inside it: `print.calibration` `{option: 94}`, answered 0; `/status` `stg` `[13, 1, 3, 25, 39, 65]`; `state` `FINISH` within
  120 s.
- Nozzle rack: *Printer Parts* lists, besides the five tools' 0.4 nozzles ("Tool 1" to "Tool 5"), the spares 5
  (0.4), 6 (0.6) and 7 (0.2) as "Spare nozzle 1" to "Spare nozzle 3", in id order, read by name and diameter from
  the dialog's message *(fix in progress, F18 and F19)*. `nozzle_swap {tool: "3", nozzle: "6"}`: the summary's T3 `hnow` 6 and
  `spare_nozzles` ids 5, 3 and 7; `tools[3].nozzle` `{diameter: 0.6, type: "hardened_steel"}`, the other four
  tools' 0.4; *Printer Parts* shows T3's 0.6 and the spare 3 (0.4). Its *Refresh*: `print.refresh_nozzle` `{}`,
  answered 0; the printer's next report is a full snapshot (`push_status (full)` in the log); `tools[3].nozzle` still
  `{diameter: 0.6, type: "hardened_steel"}`.
- Purification inside only: the 5T's manifest says `support_air_purification` 1. *Print Options* opens "Print
  Options": "Purify Air at Print End" reads checked, as `print_options.air_purification` 1 is, and the dialog lists
  no `purify_air_mode`: the choice of where the air goes is not offered. The toggle off:
  `print.print_option` `{air_purification: 0}`, answered 0; `print_options.air_purification` 0. On:
  `{air_purification: 1}`, answered 0; 1.
- A mapped print, on the 5T AMS: `connect()` to it, which the Device tab then shows, and its deployed state. The
  project of the print on two tools sliced again, since selecting another printer clears the slice; `print_start`;
  Timelapse *Off*, Auto Bed Leveling *Off*, Flow Dynamics Calibration *Off*, Nozzle Offset Calibration *On*, pressed
  as in the print on two tools, so the step does not rest on the choices that send left; *Send*:
  `print.project_file` `{param: "Metadata/plate_1.gcode", file: "opcp_multitool.gcode.3mf", filament_mapping:
  [{filament_index: 0, ams_id: 0, slot_id: 0, extruder_id: 0}, {filament_index: 2, ams_id: 253, slot_id: 0,
  extruder_id: 2}], timelapse: false, auto_bed_leveling: 0, extrude_cali_flag: 0, nozzle_offset_cali: 1}` exactly, answered 0: filament 0 on lane A1,
  whose PLA `F72323FF` feeds T0, filament 2 on T2's holder, and filament 1, unused, left out with nothing
  renumbered. `state` `RUNNING` within 90 s; then stopped and checked as the print on two tools is.

**Not checked:**
- The 5T AMS's other controls, its unit's loads, drying and tags among them: `test_opcp_filament` covers them on the
  1T6's unit.
- The lamp: its toggle also sends `chamber_light2`, which the 5T lacks, and the refusal's notice is a known oddity
  of the shared lamp control.
- A tool switch refused while busy, and the switch's progress bits: no step makes it deterministic.
- More than 15 tools: the simulator has none.
- The load's hints with an empty current tool: both -1, no hint, which `test_opcp_filament` checks.
- The calibration's stage names as the dialog lists them: `test_opcp_calibration` reads them on the 1T6.

**Strength:** Strong — each tool's state is checked across all five tools, and every load, unload, switch, start
and calibration by its exact payload with its `extruder_id` or option bits.

## `test_opcp_print`
`test_opcp_print.py` · Python

**Tests:** A LAN print on the 1T6 from the Prepare page: the send with its free-space and timelapse-storage checks,
the upload of the plate's sliced project, its start by plate with a filament mapping onto a lane and the spool
holder, the start of a second plate by its own number, progress and layers following the
printer, pause and resume, the speed control, an error that pauses the job and one that fails it, stop with no error
raised, a print that needs the oldest timelapse deleted, a start the printer refuses, the print history, and the
print's own options: the dialog's rows as the printer's flags offer them, the options its start carries, the steps
they run as stages, and a timelapse recorded or not as the print's option says, whatever the printer's setting.

**Starts from:** Its own data folder and app, seeded with the preference `enable_high_low_temp_mixed_printing` on
(otherwise PLA and ABS on one plate refuse to slice: "Selected nozzle temperatures are incompatible…"); the three
checks with `reset {files: "true"}`, so the timelapse storage starts empty, `connect()`; `start(client,
filaments=["Generic PLA @System", "Generic ABS @System"], colours=["#F72323", "#E0E0E0"])` on the Klipper printer;
two 20 mm cubes, the second on filament 2, placed at x 100 and 150 mm (an arrange puts filaments of different
temperatures on plates of their own), saved as `opcp_print.3mf` in the test's temporary folder, sliced, and the
G-code exported beside it; the time scale `speed` set to the slice's estimated seconds divided by 120, at least 1,
so a print would run about two minutes, and checked below 100 (else the test fails, saying so), so that each
20 s step before a print gets its report.

**Leaves:** On the printer: `opcp_print.gcode.3mf`, `opcp_print_plate_2.gcode.3mf` and `opcp_print_plate_1.gcode.3mf`
stored, the failed print's timelapse video, the last print stopped (`FAILED`), the time scale raised.

**Decides by:** Exits 1 when a check prints FAIL or on an uncaught exception. Each step waits 30 s, a start 60 s.
- The deployed state.
- Job options: the 1T6 reports `support_timelapse`, `support_bed_leveling` 2, `support_pa_calibration` 2 and
  `support_nozzle_offset_calibration` 0. `print_start` opens "Send print job", which lists "Timelapse", "Auto Bed
  Leveling" and "Flow Dynamics Calibration", each with its switch, the `PrintOptionItem` named by the option's key
  (`timelapse`, `bed_leveling`, `flow_cali`; `nozzle_offset_cali` for Nozzle Offset Calibration), and no "Nozzle
  Offset Calibration". A switch is a row of drawn segments of one width from x 4, its `w` the
  segments times that width plus 8; Timelapse's always has two, On and Off. At level 2 the leveling and calibration
  switches each have three, Auto, On and Off, so each is one segment, (Timelapse's `w` − 8) / 2, wider than
  Timelapse's. A segment is pressed at its centre: x 4 + (its index + ½) × the width, y 14.
  - Level 1: `flag {name: "support_bed_leveling", value: "1"}` and `flag {name: "support_pa_calibration", value:
    "1"}`; once the printer has pushed its manifest again, the dialog closed and opened again (it lays out its
    options as it opens) shows both switches, each as wide as Timelapse's: On and Off. `value: "2"` each: opened
    again, each is one segment wider again.
  - No timelapse: `flag {name: "support_timelapse", value: "false"}`: opened again, the dialog shows no Timelapse
    option; `value: "true"`: it shows it. The dialog is then closed.
- Send: `print_start` opens "Send print job"; Timelapse set *On*, Auto Bed Leveling *Auto* and Flow Dynamics
  Calibration *On*, each pressed. The automatic mapping offers the tool's spool holder, so the ABS maps to it and
  *Send* is enabled. *Send*. Then, in this order, the app's own checks and the upload and start of OPCP 07's "A LAN
  print job":
  - `camera.ipcam_get_media_info` `{sub_command: "is_timelapse_storage_enough", total_layer: <the plate G-code's
    layer count>}`, answered 0 with `is_enough` true;
  - the connectivity check's upload, with no free-space request before it: the HTTP entries `POST /files/uploads`
    200, `PUT /files/uploads/<id>` 204 and `POST /files/uploads/<id>/commit` 201;
  - `files.space` `{}`, answered 0 with `free_bytes` above the stored project's size;
  - the project's upload: the same three HTTP entries with the same statuses;
  - `print.project_file` `{param: "Metadata/plate_1.gcode", file: "opcp_print.gcode.3mf", filament_mapping:
    [{filament_index: 0, ams_id: 0, slot_id: 0, extruder_id: 0}, {filament_index: 1, ams_id: 255, slot_id: 0,
    extruder_id: 0}], timelapse: true, auto_bed_leveling: 2, extrude_cali_flag: 1}` exactly, with no
    `nozzle_offset_cali`, answered 0, and no `print.gcode_file`.
  - the job's steps: the printer's reports after the start, as its log holds them, set `stg_cur`, leaving out 0 and
    the idle values 255 and -1, to 1 (bed leveling,
    run since the bed was not checked within the hour, the reset having cleared that), then 8 (flow dynamics
    calibration), before `gcode_state` `RUNNING`. Each step lasts 20 simulated seconds and the printer reports each
    stage change; the time scale here, below 100, keeps a step longer than one of its 200 ms ticks, so no stage
    goes unreported. A report the log cut fails the check.

  The dialog keeps each option's choice per printer model, so every later send from it carries `timelapse: true,
  auto_bed_leveling: 2, extrude_cali_flag: 1` again unless the step says otherwise.

  An HTTP entry holds the method, the path, the status and the reply's size, not what was uploaded, so the files
  are read on the printer: `/files?root=gcodes` lists `verify_job.gcode` of 16 bytes and `opcp_print.gcode.3mf`;
  `download()` of it has the listed size and is a ZIP archive holding `Metadata/plate_1.gcode` and no other
  `Metadata/plate_<N>.gcode`, and that entry equals the exported G-code byte for byte. `state` reaches `RUNNING` with
  `file` `"opcp_print.gcode.3mf"`, `print_type` `"local"` and `total_layers` the G-code's layer count, and `/status`
  `plate_idx` reads 1.
- Pause, once `percent` reaches 2: the job panel's Pause (`{label: "Pause", class: "ScalableButton"}`, like its
  Resume and Stop pressed once the tab has taken in the job and enabled it): `print.pause` `{param: ""}`, answered
  0; `state` `PAUSE`.
  Then `percent`, `remaining_seconds` and `layer` equal `/status` `print_percent`, `print_remain_time` × 60 and
  `layer_num`.
- Resume: `print.resume` `{param: ""}`, answered 0; `RUNNING`. Speed set to Sport: the speed control
  (`{label: "100%", class: "ImageSwitchButton"}`) opens a popup with a step bar, Silent to Ludicrous, a quarter of its
  width each; a press on the bar at Sport, beside the thumb, moves it one step: `print.print_speed` `{param: "3"}`,
  answered 0; `spd_lvl` 3, `spd_mag` 124; `speed` `{level: 3, percent: 124}`.
- Pause error: `pause_error {kind: "runout"}`: `state` `PAUSE`, `error_code` 117456897; an error window holds
  "0700-4001". Escape: `system.uiop` with `err` `"07004001"`, answered 0; the code stays while the job is paused.
  Resume: `RUNNING`, `error_code` 0.
- Stop: Stop opens the window "Cancel print", "Are you sure you want to stop this print?", *Yes*: `print.stop`,
  answered 0; `state` `FAILED`, `error_code` 50348044; once the printer has reported for 5 s after it, no error
  window and no `system.uiop` since the stop. Within 60 s `/files?root=timelapse` lists one video of the stopped
  print (with its picture, a `.jpg` of the same name).
- Low timelapse storage: `clear_job`; `timelapse_storage {total_kb: <the KB the timelapse root's files take, the
  video and its picture, + the plate's layer count − 1>}`, so a new video fits only once the old one goes. `print_start`, *Send*: `camera.ipcam_get_media_info`
  answered with `is_enough` false and `file_count` 1; "Storage Space Not Enough" opens and is answered "Delete and
  Print": `camera.ipcam_delete_oldest_timelapse` `{total_layer: <the layer count>}`, answered 0, then the uploads,
  `files.space` and `print.project_file` as above, with `timelapse: true, auto_bed_leveling: 2, extrude_cali_flag:
  1`; `/files?root=timelapse` is empty; `RUNNING`. Then
  `timelapse_storage {total_kb: "1048576"}`, the storage as the printer starts, so the starts below have room.
- Fail error, once `percent` reaches 2: `fail_error {kind: "thermal"}`: `state` `FAILED`, `error_code` 50348097; an
  error window holds "0300-4041". Escape: `system.uiop` with `err` `"03004041"`; the code stays on the failed job.
  `clear_job`: `IDLE`, `error_code` still 50348097 (a job cleared takes only the cancel code with it).
  `clear_error`: `error_code` 0, and no error window opens.
- Refused start, of a second plate: `plate_add`, a third cube imported (`project_import`) and moved onto it
  (`object_transform {plate: 1}`), on filament 1; `plate_slice {plates: 1}`; `refuse_next {command:
  "print.project_file", result: "-19", reason: "the bed is not clear"}`; `print_start {plates: 1}`, *Send*: the
  send dialog names a single plate of a project with several `<project>_plate_<N>`, so `print.project_file`
  `{param: "Metadata/plate_2.gcode", file: "opcp_print_plate_2.gcode.3mf", timelapse: true, auto_bed_leveling: 2,
  extrude_cali_flag: 1}`, answered -19 "the bed is not clear";
  `download()` of `opcp_print_plate_2.gcode.3mf` holds `Metadata/plate_2.gcode` and no other
  `Metadata/plate_<N>.gcode`: a plate's job keeps its own number; the app tells "The printer did not
  start the print: the bed is not clear" in its information dialog; `state` `IDLE`.
- History: the Storage tab's *History* shows the data view `print_history` and sends `info.get_print_history`,
  answered with `jobs`, newest first, `{file_name: "opcp_print.gcode.3mf", status: "failed"}` then `{file_name:
  "opcp_print.gcode.3mf", status: "cancelled"}`, and `stats` `{total_prints: 2, completed: 0, cancelled: 1, failed: 1}`;
  the view's rows, named by file, read in their Result column "Failed" then "Canceled". Typing `opcp_print` in the
  `history_filter` field and pressing *Apply* sends `info.get_print_history` with `filter: "opcp_print"`, `limit` 50
  and no `offset`, and keeps the two rows while the simulator's reply matches.
- No timelapse: `/status` `ipcam.timelapse` reads `"enable"`, the printer's setting. Plate 1 sliced again
  (`plate_slice {plates: 0}`), since adding the second plate cleared its slice; `print_start {plates: 0}`,
  Timelapse *Off*, Auto Bed Leveling *Off*, Flow Dynamics Calibration *Off*, *Send*: no
  `camera.ipcam_get_media_info` before the uploads (the print records no timelapse, so its storage is not
  checked); `print.project_file` `{param: "Metadata/plate_1.gcode", file: "opcp_print_plate_1.gcode.3mf",
  filament_mapping: <as in Send>, timelapse: false, auto_bed_leveling: 0, extrude_cali_flag: 0}` exactly (the
  project now has two plates, so the dialog names the plate's job after it), answered 0; the reports after it set no `stg_cur` 1 or 8 before `RUNNING`. Stop, *Yes*: `FAILED`; 60 s
  after the stop, the time Stop allows its video, `/files?root=timelapse` lists the same files as before the
  print.

**Not checked:**
- Skip objects: in `test_opcp_skip`.
- The segment each option shows: it is drawn. The start's fields stand for it.
- Nozzle Offset Calibration: in `test_opcp_multitool`, on the 5T, which offers it.
- A start refused for an option: the agent writes an option only while the latest manifest offers it at the value
  chosen, so the dialog cannot send one; the refused start above shows how a refusal is told, and the unit test "a
  print from the send dialog carries the job options the manifest offers" covers the gate.
- The mapping as the dialog draws it (painted), and the job's picture (`thumbnail_url`): pictures.
- The remaining time as text, and how the tab rounds it.
- History deletion: the sweep leaves `support_print_history_delete` off; the unit tests cover the three request
  forms, the reply state and paging, partial `failed` replies and the manifest gate, not the GUI controls.

**Strength:** Strong — the start, every job command, the mapping onto a lane and the spool holder and the
timelapse-storage exchange are checked by payload and reply, the job's state and progress on both sides, the upload
by its requests and its bytes, and the print history on both sides.

## `test_opcp_files`
`test_opcp_files.py` · Python

**Tests:** The Storage tab on the 1T6: the stored projects and G-code with their metadata and thumbnails, the plate
number a project sent for one plate keeps, a print of a stored project by its plate and its stage text after it
finishes, the plate picker for a project with several, a plain G-code started the legacy way, a project whose
plates cannot be read or that holds none, a `.3mf` offered no print, the timelapse it records, downloads that equal the printer's files, a
listing read newest first and page by page, delete, a new folder, moving a file into it and out, browsing into it,
and removing it.

**Starts from:** Its own data folder and app; `start()` on the Klipper printer, then `preferences_set
{download_path: <the test's temporary folder>}` (after it, since `start()` puts the preferences back); the three
checks with `reset {files: "true"}`, `connect()`. Three stored files. The cube imported on plate 0, then `plate_add`
and a second cube imported (`project_import`) and moved onto plate 1 (`object_transform {plate: 1}`), each plate
sliced on its own (`plate_slice {plates: 0}`, then `{plates: 1}`), since after Slice all the preview shows every
plate, which offers no one-plate send. Saved as `opcp_files_a.3mf` and sent for plate 1 alone with
`printer_send {plates: 1}`: the send dialog names a single plate of a project with several `<project>_plate_<N>`,
so it is stored as `opcp_files_a_plate_2.gcode.3mf`. Then saved as `opcp_files_b.3mf` and sent with `printer_send
{plates: "all"}`, stored as `opcp_files_b.gcode.3mf`. Each send goes through the "Send to Printer storage" dialog's
*Send*, after which `app_state.notifications` holds "The file <name> has been sent to the printer's storage
space…", naming the file as stored. The third, `opcp_files_c.gcode`, is plate 0's G-code from `project_export
{format: "gcode", plates: 0}`, stored through the printer's file API with `upload()` (`POST /files/uploads`, the
`PUT` and the commit, with the access code), the way another client stores a plain G-code, since the app stores
only projects. The time scale `speed` is then set as in `test_opcp_print`, from
the cube's estimate.

**Leaves:** On the printer: `opcp_files_a_plate_2.gcode.3mf`, `opcp_files_c.gcode` and a finished job.

**Decides by:** Exits 1 when a check prints FAIL or on an uncaught exception. Each step waits 30 s. The printer's
storage is read with `/files?root=gcodes` and `?root=timelapse`; the cards are rows of the tab's card list named
after their files, noted with their actions ("actions: Delete | Print | Download | Move" for a model, "folder,
actions: Open | Delete folder" for a folder), and an action is pressed as `widget_click {row, column}`. A downloaded
model's card offers "Open Folder" where it offered *Download*.
- The deployed state; `/files?root=gcodes` lists exactly `opcp_files_a_plate_2.gcode.3mf`, `opcp_files_b.gcode.3mf`,
  `opcp_files_c.gcode` and `verify_job.gcode`. `download()` of `opcp_files_a_plate_2.gcode.3mf` is a ZIP archive whose only
  `Metadata/plate_<N>.gcode` is `Metadata/plate_2.gcode`: a project sent for one plate keeps that plate's number.
  `opcp_files_b.gcode.3mf` holds exactly `Metadata/plate_1.gcode` and `Metadata/plate_2.gcode`.
- Model view: the Storage tab's *Model*: `files.list` `{root: "gcodes", path: "", sort: "modified", order: "desc"}`
  with no `offset`, answered with `entries` named exactly `opcp_files_a_plate_2.gcode.3mf`, `opcp_files_b.gcode.3mf` and
  `opcp_files_c.gcode` (`verify_job.gcode` is hidden), each `modified` no later than the one before it, and `total`
  3; the tab's rows are those three; one `files.metadata` of each, answered 0, with `plates` `[2]` for
  `opcp_files_a_plate_2.gcode.3mf`, `[1, 2]` for `opcp_files_b.gcode.3mf` and no `plates` for `opcp_files_c.gcode`;
  `http()` holds, for each, `GET /files/download?root=gcodes&path=<name>&part=thumbnail` answered 200.
- Pages: `files_list_limit {n: "2"}`, then *Refresh*: two `files.list` requests, the first with no `offset`,
  answered with two entries, `total` 3 and `truncated` true, the second with `offset` 2, answered with the third
  entry and `truncated` false, both newest first as above; the tab's rows are the three files, and once `app_wait
  {for: "idle"}` returns no dialog or notification says the list is cut short. `files_list_limit {n: "0"}`,
  *Refresh*: one request, answered with the three entries, `total` 3 and `truncated` false; three rows.
- Print from storage: the `opcp_files_a_plate_2.gcode.3mf` row's *Print*: a `files.metadata` `{path:
  "opcp_files_a_plate_2.gcode.3mf"}`, answered with `plates` `[2]`; "Print file": "Do you want to print the file
  'opcp_files_a_plate_2.gcode.3mf' from printer?" *Yes*: `camera.ipcam_get_media_info` `{sub_command:
  "is_timelapse_storage_enough", total_layer: 0}` (a stored file's layer count is not known), answered 0, then
  `print.project_file` `{param: "Metadata/plate_2.gcode", file: "opcp_files_a_plate_2.gcode.3mf"}` with no
  `filament_mapping`, answered 0; `RUNNING`, and `/status` `plate_idx` reads 2. Once `percent` reaches 5, `speed {value: "1"}`, so the 180 simulated seconds of purification that follow
  last long enough to read, then `finish`: `state` `FINISH`.
- Stage text: the finished print starts the chamber's purification: `/status` `stg` `[66]`, `stage_code` 66, and
  the job panel's stage text (a `wxStaticText`) reads "Purifying the chamber air". Pressing it opens "Purifying the
  chamber air" with
  "The printer is purifying the chamber air after the print. Stop the purification now?", answered OK: `sent()`
  holds one `print.close_air_filt` `{}`, answered 0; then `stg` `[]`, `stage_code` 255, the stage text `""`.
- Plate picker: `refuse_next {command: "print.project_file", result: "-19", reason: "the bed is not clear"}`, so the
  printer starts no second job and records no second video. The `opcp_files_b.gcode.3mf` row's *Print*: a
  `files.metadata` answered with `plates` `[1, 2]`; "Print file" asks "Which plate of 'opcp_files_b.gcode.3mf' do
  you want to print?" with the read-only combo `plate`, "Plate 1" selected; its options, which `widget_set_value`
  of "Plate 3" refuses and lists in the error's `options`, are exactly "Plate 1" and "Plate 2". "Plate 2", *OK*:
  `camera.ipcam_get_media_info` answered 0, then `print.project_file` `{param: "Metadata/plate_2.gcode", file:
  "opcp_files_b.gcode.3mf"}`, answered -19 "the bed is not clear"; the app tells "The printer did not start the
  print: the bed is not clear"; `state` stays `FINISH`. The same again with `refuse_next` armed again and "Plate 1"
  picked: `{param: "Metadata/plate_1.gcode", file: "opcp_files_b.gcode.3mf"}`, answered -19. *Print* a third time
  and the picker answered *Cancel*: a `files.metadata`, and once the printer has reported for 5 s, no
  `camera.ipcam_get_media_info`, `print.project_file` or `print.gcode_file`.
- Plain G-code: `refuse_next {command: "print.gcode_file", result: "-19", reason: "the bed is not clear"}`. The
  `opcp_files_c.gcode` row's *Print* sends no `files.metadata`; "Print file": "Do you want to print the file
  'opcp_files_c.gcode' from printer?" *Yes*: `camera.ipcam_get_media_info` answered 0, then `print.gcode_file`
  `{param: "opcp_files_c.gcode"}` with no `file`, answered -19 "the bed is not clear"; the app tells "The printer did
  not start the print: the bed is not clear"; `state` stays `FINISH`.
- Unreadable plates: `refuse_next {command: "files.metadata", result: "-19", reason: "busy"}`; the
  `opcp_files_b.gcode.3mf` row's *Print*: its `files.metadata` answered -19; "Print file" says "Failed to fetch
  model information from printer."; once the printer has reported for 5 s, no `camera.ipcam_get_media_info`,
  `print.project_file` or `print.gcode_file`.
- No plate: the project of `project_export {format: "3mf"}`, holding no sliced plate, stored with `upload()` as
  `opcp_files_d.gcode.3mf` and as `opcp_files_d.3mf`; *Refresh*: both rows, the `.3mf` card noted "actions: Delete |
  Download | Move", with no *Print*. The `.gcode.3mf` row's *Print*: `files.metadata` answered 0 with `plates` `[]`;
  "Print file" says "This project holds no sliced plate to print."; once the printer has reported for 5 s, no
  `camera.ipcam_get_media_info`, `print.project_file` or `print.gcode_file`. Each `opcp_files_d` row's *Delete*,
  *Yes*: `files.delete` answered 0; the rows are the three files again.
- Timelapse view: *Timelapse*: `files.list` `{root: "timelapse", sort: "modified", order: "desc"}` answered with one
  entry matching `\d{4}-\d\d-\d\d_\d\d-\d\d-\d\d_opcp_files_a_plate_2\.mp4`, waited for 60 s while the printer encodes it, and
  `/files?root=timelapse` lists that video (and its picture, a `.jpg` of the same name). Its *Download*: `http()`
  holds `GET /files/download?root=timelapse&path=<its name>` answered 206 (the app asks for a range), and the file in
  the download folder equals `download()` of it.
- Download from the Model view: the `opcp_files_a_plate_2.gcode.3mf` row's *Download*: the file lands in the download folder
  and equals `download()`.
- Refused delete with a D notice: `reply_next {command: "files.delete", result: "-19", err_code: "0x0300D001"}`. Delete `opcp_files_b.gcode.3mf`, answering the same confirmation below. One `files.delete {root: "gcodes", path: "opcp_files_b.gcode.3mf"}`, answered −19 with `err_code` 50384897. One notice reads “The chamber is too hot for the selected filament.” followed by a newline and “Command failed: -19”. After the listing refreshes, `/files` still lists the three stored files and `verify_job.gcode`; the Model view sends a subsequent `files.list` request for `gcodes`, answered 0 with the three named entries `opcp_files_a_plate_2.gcode.3mf`, `opcp_files_b.gcode.3mf` and `opcp_files_c.gcode`, and lists the three cards. Both status error codes remain 0. The ordinary successful delete follows.
- Delete: the `opcp_files_b.gcode.3mf` row's *Delete*, "Delete file": "Do you want to delete the file
  'opcp_files_b.gcode.3mf' from printer?" *Yes*: `files.delete` `{root: "gcodes", path:
  "opcp_files_b.gcode.3mf"}`, answered 0; `/files?root=gcodes` no longer lists it, and the tab's rows are
  `opcp_files_a_plate_2.gcode.3mf` and `opcp_files_c.gcode`.
- Folders: *New folder* opens "New folder", whose path field is the `TextInput` named `printer_path`; `opcp_dir`,
  *OK*: `files.mkdir` `{root: "gcodes", path: "opcp_dir"}`, answered 0; the folder's card. The project's *Move*
  opens "Move file" with the same field; `opcp_dir/opcp_files_a_plate_2.gcode.3mf`, *OK*: `files.move` `{root: "gcodes",
  path: "opcp_files_a_plate_2.gcode.3mf", to: "opcp_dir/opcp_files_a_plate_2.gcode.3mf"}`, answered 0; `/files` lists `opcp_dir` as
  a folder holding it. The folder's *Open*: `files.list` `{root: "gcodes", path: "opcp_dir"}` answered with exactly
  `opcp_dir/opcp_files_a_plate_2.gcode.3mf`; the tab's one row, and its path bar reads "/opcp_dir". With
  `refuse_next {command: "print.project_file", result: "-19", reason: "the bed is not clear"}`, its *Print*:
  `files.metadata` `{path: "opcp_dir/opcp_files_a_plate_2.gcode.3mf"}` answered with `plates` `[2]`; *Yes*:
  `camera.ipcam_get_media_info` answered 0, then `print.project_file` `{param: "Metadata/plate_2.gcode", file:
  "opcp_dir/opcp_files_a_plate_2.gcode.3mf"}`, answered -19, told as above. Moved back the same way
  (`to: "opcp_files_a_plate_2.gcode.3mf"`), *Up*: the folder and the two files; the folder's *Delete folder*, "Delete
  folder": "Do you want to delete the folder 'opcp_dir' from the printer? Only an empty folder can be deleted."
  *Yes*: `files.rmdir` `{root: "gcodes", path: "opcp_dir"}`, answered 0; `/files` lists `opcp_files_a_plate_2.gcode.3mf`,
  `opcp_files_c.gcode` and `verify_job.gcode` and no folder.
- Timelapse delete: the video's *Delete*, *Yes*: `files.delete` `{root: "timelapse", path: <its name>}`, answered
  0; `/files?root=timelapse` is empty, its picture gone with it, and so is the view.

**Not checked:**
- The thumbnails as drawn: pictures; their requests are checked.
- The free-space text of the Timelapse view, as the tab formats it.
- The plate's picture a project's thumbnail shows: a picture; its request is checked.
- *Print all* from the Prepare page (`print_start {plates: "all"}`): its archive is the one *Send all* stores, which
  this test checks, and its start is a one-plate start's, which `test_opcp_print` checks.
- The notice for a listing cut short: the simulator answers every page. The unit tests cover a printer that ignores
  the offset, a later page that fails and the most entries a listing reads (5000).
- `filter`: the app sends none.
- Batch `paths` on `files.metadata` and `files.delete`: the sweep leaves `support_files_batch` off, so the app
  sends one `path` per request; the unit tests cover the `paths` requests, result/deferred/failed replies, limit
  splitting and the manifest gate.

**Strength:** Strong — every file command is checked by payload and reply, the printer's storage after each, every
download by its bytes, and the tab's cards by their names.

## `test_opcp_skip`
`test_opcp_skip.py` · Python

**Tests:** Skipping objects of a print on the 1T6: the job panel's skip button for a sliced project the printer runs
while its manifest says it can skip, the dialog listing the job's plate's objects from the project it reads off the
printer, its retry after a failed read, a skip of one object by its `identify_id` and the printer's list of skipped
objects shown back, a refused skip of two, the button gone with the flag, skipping every object, which stops the
print, a plate that labels no objects, whose objects the dialog lists but does not skip, and no button for a plain
G-code job, and a project without a pick picture, whose objects the dialog still lists.

**Starts from:** Its own data folder and app; the three checks with `reset {files: "true"}`, `connect()`;
`start(client)` on the Klipper printer, whose process profile turns `exclude_object` on, so a plate's G-code labels
its objects. A 20 mm cube on plate 0, then `plate_add` and four cubes imported (`project_import`), moved onto plate 1
(`object_transform {plate: 1}`) and arranged there (`object_arrange {plates: 1}`); saved as `opcp_skip.3mf` in the
test's temporary folder; `plate_slice {plates: 1}`; the time scale `speed` set to plate 1's estimated seconds divided
by 600, at least 1, so a print would run about ten minutes, longer than the steps on it take. MCP's plate index 1 is
the project's second plate, OPCP's plate 2.

**Leaves:** On the printer: `opcp_skip_plate_2.gcode.3mf`, `opcp_skip_plain.gcode` and `opcp_skip_nopick.gcode.3mf`
stored, the stopped prints' timelapse videos, a stopped job, the time scale raised. It needs the simulator at
1cbbed6 or later, for `http_fail_next`.

**Decides by:** Exits 1 when a check prints FAIL or on an uncaught exception. Each step waits 30 s. The dialog's
read of the job is two `http()` entries: `GET /files/project_file?file_rel_path=Metadata%2Fslice_info.config`, then
the same for `Metadata%2Fpick_2.png`, each answered 200. A project's objects are read from `download()` of the
stored `.gcode.3mf`: the `plate` element of its
`Metadata/slice_info.config` whose `index` is 2, its `label_object_enabled` and its `object` elements, each
`identify_id` and `name`; a one-plate project lists that plate alone, so a dialog reading another plate would list
nothing. The job panel's skip button is the `Button` named `part_skip`, which acts on mouse-down, so it is clicked at
a point inside it: `widget_list` names it by its tooltip,
"Parts Skip", while its label is empty, and by its label, the skipped count "(<n>)", once objects are skipped. The
skip dialog "Skip Objects" lists *Select All*, then one check box per object, in ascending `identify_id`; `widget_list`
lists each check box unnamed, followed by the label beside it, which names it here, and a check box is ticked by its
ref. Its confirmation is a second window titled "Skip Objects", the topmost, which
`dialog_answer` without a title answers.
- The deployed state.
- Print: `print_start {plates: 1}`, *Send*: `print.project_file` `{param: "Metadata/plate_2.gcode", file:
  "opcp_skip_plate_2.gcode.3mf"}` answered 0; `state` `RUNNING`; `/status` `plate_idx` 2 and `s_obj` `[]`. The
  project's plate 2 has `label_object_enabled` "true" and four objects.
- Button: on the Status page the skip button shows, enabled, named "Parts Skip".
- Dialog: the button pressed opens "Skip Objects": its read of the job, as above; besides *Select All*, unticked,
  the dialog's check boxes are named exactly the four objects' names, none ticked. Closed.
- Retry: `http_fail_next {route: "/files/project_file", status: "503"}`, which fails the route's next request once;
  the button pressed opens "Skip Objects": its read of the slice info answered 503, no read of the pick picture, and
  the dialog shows "Load skipping objects information failed. Please try again."; its *Retry*: the read of the job,
  as above, and the four objects listed. Closed.
- Skip one: the dialog again (a second read of both files, nothing kept from the first), the
  second object ticked, *Skip*: the confirmation says "Skipping 1 object." and "This action cannot be undone.
  Continue?"; *Continue*: `print.skip_objects` `{obj_list: [<its identify_id>]}`, answered 0; both windows close;
  `/status` `s_obj` `[<that id>]`, and the button is named "(1)". The dialog again: that object's check box ticked
  and disabled, the others neither; closed.
- Refused: `refuse_next {command: "print.skip_objects", result: "-19", reason: "the object is printing"}`; the
  dialog, the third and fourth objects ticked, *Skip*: "Skipping 2 objects."; *Continue*: `print.skip_objects`
  `{obj_list: [<their ids>]}` answered -19; the app tells "The printer refused the command: the object is
  printing", and once that is answered both windows have closed. The refusal comes back within milliseconds, so its
  notice can open while the skip dialog, already hidden, is still returning from its modal loop, and `app_state`
  lists that dialog until the notice is answered; this step therefore checks the windows closed after the notice,
  not before it. `s_obj` stays `[<the first id>]`, and within 30 s the button is named "(1)" again.
- Flag: `flag {name: "support_skip_objects", value: "false"}`: once `/manifest` has it false, the button is hidden
  within 30 s, in a reading of the Status page that lists the job panel's *Pause*. `value: "true"`: shown again.
- Skip all: the dialog, the first, third and fourth objects ticked (the second already is), *Skip*: "Skipping all
  objects." and "The printing job will be stopped. Continue?"; *Continue*: `print.stop`, answered 0, and once the
  printer has reported for 5 s, no `print.skip_objects`; `state` `FAILED`.
- No labels: `clear_job`; once `state` is `IDLE` the button is hidden, since the printer names no job file.
  `settings_set {type: "process", values: {exclude_object: false}}`, `plate_slice {plates: 1}`, `print_start {plates:
  1}`, *Send*: `print.project_file` answered 0, `RUNNING`; the stored project's plate 2 has `label_object_enabled`
  "false" and the same four names. The button shows; the dialog lists the four objects; the first ticked, *Skip*:
  the press does not reply `blocked_by_dialog` (a press that opens the confirmation would), `app_state.dialogs`
  holds exactly one "Skip Objects" at every reading until the printer has reported for 5 s, and no
  `print.skip_objects` was sent. Closed; the job panel's *Stop*, "Cancel print" *Yes*: `print.stop`
  answered 0.
- Plain G-code: `clear_job`; plate 1's G-code (`project_export {format: "gcode", plates: 1}`) stored with `upload()`
  as `opcp_skip_plain.gcode`; the Storage tab's *Model*, its row's *Print*, "Print file" *Yes*: `print.gcode_file`
  `{param: "opcp_skip_plain.gcode"}` answered 0. On the Status page, once `printer_status` reads `RUNNING` with
  `file` `"opcp_skip_plain.gcode"` and the job panel's *Pause* is enabled, the skip button is not shown at any
  reading through 5 s of the printer's reports. *Stop*, *Yes*: `print.stop` answered 0.
- No picture: `clear_job`; `download()` of `opcp_skip_plate_2.gcode.3mf` rewritten without `Metadata/pick_2.png`,
  every other entry unchanged, stored with `upload()` as `opcp_skip_nopick.gcode.3mf`; the Storage tab's *Model*, its
  row's *Print*: `files.metadata` answered with `plates` `[2]`; "Print file" *Yes*: `print.project_file` `{param:
  "Metadata/plate_2.gcode", file: "opcp_skip_nopick.gcode.3mf"}` answered 0; `RUNNING`. On the Status page the
  button shows; the dialog: the slice info's GET answered 200 and the pick picture's answered 404, then *Select
  All*, unticked, and the four objects' names listed. Closed; *Stop*, *Yes*: `print.stop` answered 0.

**Not checked:**
- The plate's picture in the dialog and picking objects on it: painted. The objects are picked by their check boxes.
- The count the button shows for the 5 reports after a *Continue*, the dialog's own (skipped and ticked), before the
  printer's list replaces it: it lasts seconds at the test's time scale. After *Skip all* the job stops before those
  reports pass, so the next job's button may show that count for its first 5 reports; no step reads it then.
- The skip dialog of a Bambu printer: the H2C simulator check covers the shared code it uses.
- A plate sliced for a G-code flavour that labels no objects with `exclude_object` on, which still says
  `label_object_enabled` true: the test printer is Klipper.

**Strength:** Strong — the gate on both its conditions, the objects the dialog shows against the project's own
list for the job's plate, every skip and stop by payload and reply, and the printer's skipped list.

## `test_opcp_camera`
`test_opcp_camera.py` · Python

**Tests:** The 1T6's camera on the Device tab: the stream playing, a camera mounted turned and shown upright, and
the camera settings' recording, withdrawn when the printer has no storage, and resolution.

**Starts from:** Its own data folder and app, `start()` on the Klipper printer, the three checks, `connect()`.

**Leaves:** On the printer: recording off, 1080p, the camera mounted turned 180°.

**Decides by:** Exits 1 when a check prints FAIL or on an uncaught exception. Each step waits 30 s.
- The deployed state.
- Stream: the camera view's play button, the unlabelled button after the panel's "Camera" title: the view's status
  reads "Playing..."; `until()`, 30 s, a capture of the view (`window_screenshot` of `{class: "wxMediaCtrl3"}`,
  decoded with the standard library and compared by mean gray difference) differs from one taken before play.
- Orientation: `camera_orientation {rotation: "180"}`: `/status` `ipcam.rotation` 180; within 30 s a capture of
  the view differs from the upright capture by less than a tenth of how much the upright capture differs from itself
  turned 180°: the app turns the frames back upright.
- Recording: the "Camera Setting" icon (`{class: "CameraItem"}`, pressed at (19, 12)) opens the camera settings
  popup, whose "Auto-record Monitoring" reads unchecked. Each read closes the popup and opens it anew, as it fills
  itself in when it opens. `sdcard {value: "false"}`: the switch is not offered. `sdcard {value: "true"}`: offered
  again. On, the switch's `widget_click`: `camera.ipcam_record_set` `{control: "enable"}`, answered 0; `ipcam.ipcam_record` `"enable"`; sampled every 0.5 s
  for 5 s, covering the switch's 3 s hold, it reads checked throughout, and again when reopened. Off: `{control:
  "disable"}`, answered 0; `"disable"`.
- Resolution: "720p" reads checked; "1080p" picked by its label (the radio itself acts on mouse-down):
  `camera.ipcam_resolution_set` `{resolution: "1080p"}`, answered 0; `ipcam.resolution` `"1080p"`; once the printer
  has sent six reports after it (its clock read 30 s on, the idle report period being 5 s), the settings reopened
  still read 1080p.

**Not checked:**
- The camera settings' Timelapse switch and `camera.ipcam_timelapse`: not exercised by this test.
- What the frames show: pictures are compared only with each other.
- *Go Live*, the custom camera source and *Liveview Retry*: an OPCP printer reports no virtual camera, and the other
  two are the app's own settings.
- The Cloud's WebRTC playback.

**Strength:** Partial — the camera commands are checked exactly on both sides; the stream and its orientation only by
comparing captures.

## `test_opcp_calibration`
`test_opcp_calibration.py` · Python

**Tests:** The 1T6's calibrations and firmware update: the Calibration dialog's steps as `print.calibration`'s option
bits and the system job followed to its end; the pressure-advance history table's add, edit and delete; a
pressure-advance and a flow-ratio calibration followed, their results keyed by the slot and the first saved; each
*Auto-Calibration* offered as the manifest's flag says; the saved entry picked for a slot in its settings, then the
default again; a firmware update offered, confirmed and followed to success, then one that fails; and, on the 5T, a
pressure-advance entry made by hand for a tool past T2 with the dialog's tool picker, edited and deleted, each request
naming that tool and its own nozzle, and the window's list for that tool read back; the whole table read in one
request after each change, and a tool's choice of entries following its nozzle swaps with no new read; and a table
too large for one reply read once per nozzle diameter.

**Starts from:** Its own data folder and app, `start()` on the Klipper printer; the three checks on both printers,
the 1T6 and the 5T, so that neither is in use and both start reset; `connect()` to the 1T6, and to the 5T in its
step; the time scale `speed` 10, then 4 for the update, so each stage lasts long enough to be sampled. It locks
`opcp-sim-1t6` and `opcp-sim-5t`.

**Leaves:** On the 1T6: firmware `1.2.0-sim` with `1.3.0-sim` still offered, the automatic pressure-advance result in
its table, slot A1 on the default entry (`cali_idx` -1), the time scale 4. On the 5T: T4 on the rack's spare nozzle 5
and T4's old nozzle among the spares, T1 on the rack's 0.6 spare (nozzle 6), the entry `opcp_t1_06` in its table,
and the printer answering a whole read again (`pa_table_too_large` off); the app reads that printer by diameter
until its table next changes.

**Decides by:** Exits 1 when a check prints FAIL or on an uncaught exception. Each step waits 30 s, a calibration
or an update 120 s.
- The deployed state.
- Calibration dialog: *Calibration* opens "Calibration" with "Micro lidar calibration", "Bed leveling", "Vibration
  compensation" and "Motor noise cancellation" checked, "High-temperature Heatbed Calibration" unchecked, and no
  "Nozzle offset calibration" or "Nozzle clumping detection Calibration" (read from the dialog's message, a step a
  line "[x] name" or "[ ] name"). The heatbed step ticked (its `CheckBox` toggle, the fifth), *Start Calibration*,
  clicked at a point inside it since it acts on mouse-down: `print.calibration` `{option: 47}`, answered 0. `/status` `stg` `[13, 12, 1, 3, 25, 40]`,
  `print_type` `"system"`, `subtask_name` `"auto_cali_for_user"`; sampled every 0.5 s, `stage_code` reads a
  subsequence of those six in order; the dialog's stage list (a `list` whose rows are the stage names, the current
  noted "current") lists "Homing toolhead", "Calibrating Micro Lidar", "Auto bed leveling", "Vibration
  compensation", "Motor noise cancellation" and "High temperature auto bed leveling"; then `state` `FINISH` and the
  dialog's button reads "Completed".
- History: the Flow Dynamics page's *Manage Result* opens "Flow Dynamics Calibration Result": it reads the whole
  table, `print.extrusion_cali_get` `{filament_id: ""}` with no other field, answered with an empty `filaments`. *New*
  opens "New Flow Dynamic Calibration"; the name `opcp_pa`, Generic PLA, the nozzle "Standard" (without a nozzle
  the dialog refuses with "The nozzle must be selected.") and k 0.025, *OK*:
  `print.extrusion_cali_set` whose one entry has `name` `"opcp_pa"`, `filament_id` `"OFDSrzZ8"`, `k_value` 0.025 (the
  app writes it as text, `"0.025000"`, so it is compared as a number) and `cali_idx` -1 *(fix in progress, C3)*,
  answered 0; the app reads the table again *(fix in progress, C4)* and lists `opcp_pa` with 0.025. The row's *Edit*
  opens "Edit Flow Dynamics Calibration"; 0.030, *Save*: an entry with the `cali_idx` the printer's table gave the
  row, answered 0; the row reads 0.030. The row's *Delete*, which asks nothing: `print.extrusion_cali_del` with that
  `cali_idx`, answered 0; no row.
  `cali_version` rises by one with each set and delete, counted from its read at the scenario's start: the counter
  only moves on, a reset included, so no value is fixed. The table's *Edit* and *Delete* are pressed once enabled:
  they are disabled while the window reads the table again after a change.
- Offered by the manifest: the Flow Dynamics page shows *Auto-Calibration*, *Manage Result* and *Manual
  Calibration* (each a `CaliPageButton`). `flag {name: "support_pa_calibration", value: "false"}`: within 30 s the
  page shows no *Auto-Calibration* and still the other two; `value: "true"`: *Auto-Calibration* shows again. The
  same on the Flow ratio page with `support_flow_ratio_calibration`, which shows *Manual Calibration* and no *Manage
  Result* throughout. The app follows the pushed manifest without asking: `sent()` holds no `pushing.pushall`,
  `info.get_capabilities`, `print.extrusion_cali` or `print.flowrate_cali` from the step's start to its end.
- Pressure advance: the Calibration tab's Flow Dynamics page offers *Auto-Calibration* (a `CaliPageButton`), which
  shows the slots as radio buttons in lane order; once *Calibrate* shows enabled, A1's ticked, *Calibrate* (pressed
  by the ref of the shown one, as each wizard has its own): within 10 s of the press, `print.extrusion_cali` with
  `nozzle_diameter` `"0.4"` and one `filaments` entry `{ams_id: 0, slot_id: 0, extruder_id: 0, filament_id:
  "OFDSrzZ8"}`, answered 0; `stg` `[13, 7, 8]`, `subtask_name` `"auto_filament_cali"`, then `FINISH`;
  `print.extrusion_cali_get_result` `{nozzle_diameter: "0.4"}` answered with one result for `{ams_id: 0, slot_id:
  0}` whose `k_value` is 0.012 to 0.028; *Next*, once enabled, shows the result page, a grid titled "A1" whose
  "Factor K" field holds that value. *Finish*: `print.extrusion_cali_set` whose one entry is `{ams_id: 0, slot_id:
  0}` with that `k_value` and `cali_idx` -1, answered 0, and the app tells "Flow Dynamics Calibration result has been
  saved to the printer." in a dialog titled "Orca Slicer info".
- A slot's entry: the app reads the whole table again after the save, in a `print.extrusion_cali_get`
  `{filament_id: ""}` with no `nozzle_diameter`, `extruder_id` or `nozzle_id`, whichever view sees the new
  `cali_version` first; from the save on, no `print.extrusion_cali_get` names a `nozzle_diameter`. Its answer, each
  entry with its own `nozzle_diameter` "0.4", holds the saved entry, its `name` and `cali_idx`, for `filament_id`
  `"OFDSrzZ8"`. The Device tab's A1 edit strip opens "AMS
  Materials Setting", whose *PA Profile* choice (a `ComboBox`) lists exactly "Default" and that name, on "Default"
  (`/status` A1's `cali_idx` -1). The name picked (`widget_set_value`), *Confirm*: first one
  `print.ams_filament_setting` for `{ams_id: 0, slot_id: 0}` with `tray_type` `"PLA"`, answered 0, as for every
  slot without a tag; then one `print.extrusion_cali_sel` `{ams_id: 0, slot_id: 0, cali_idx: <the entry's>,
  filament_id: "OFDSrzZ8", nozzle_diameter: "0.4"}`, answered 0; `/status` A1's `cali_idx` that index, and A1
  still PLA `F72323FF`. The dialog, closed and opened again until it does, within 30 s, reads the name: the slot
  keeps what the dialog set for the printer's next 3 reports, about 15 s while idle, and the app takes the
  printer's `cali_idx` only after them. "Default", *Confirm*: the same two, the second with `cali_idx` -1, each
  answered 0; A1's `cali_idx` -1, still PLA `F72323FF`; the dialog, opened again the same way, reads "Default".
- Flow ratio: the same through the Flow ratio page's *Auto-Calibration*: within 10 s of the *Calibrate* press,
  `print.flowrate_cali` (its one `filaments` entry as above); `stg` `[13, 7, 19]`, `subtask_name` `"abs_flowcalib_cali"`, `FINISH`;
  `print.flowrate_get_result`'s one result for `{0, 0}`, a `flow_ratio` of 0.5 to 1.5, shown in the grid titled "A1"
  as its "Flow Ratio"; not saved, which would write a filament preset.
- Update: `speed {value: "4"}`; `firmware_offer {version: "1.2.0-sim"}`: the Update tab's version reads
  "1.1.0-sim->1.2.0-sim" and *Update firmware* is enabled; pressed, it opens the window "Update firmware" ("Are you
  sure you want to update? …"), whose *Confirm*: `upgrade.upgrade_confirm` `{src_id: 1}`, answered 0. Sampled every 0.5 s,
  `upgrade_state.status` reads `DOWNLOADING`, `FLASHING`, `UPGRADE_SUCCESS`, `IDLE` in that order, and the tab
  "Updating", then "Update successful"; `sent()` then holds an `info.get_version`, and `firmware`'s `ota` reads
  `1.2.0-sim`.
- Failed update: `firmware_offer {version: "1.3.0-sim", fail: "true"}`, confirmed the same way: `status` reaches
  `UPGRADE_FAIL` with `err_code` 83935248, the tab reads "Update failed", then `IDLE`; `ota` still `1.2.0-sim`.
- Another tool's entry, on the 5T: its deployed tools all carry a 0.4 hardened-steel nozzle of standard flow
  (`DEPLOYED`). `connect()` to the 5T, which the Device tab then shows; the Calibration tab's wizards go back to
  their first page for it. T4 (tool id 4, past T2; the Device tab's "T5") is then given a nozzle that differs from
  T0's: `nozzle_swap {tool: "4", nozzle: "5"}`, the rack's spare 5, a 0.4 high-flow nozzle (`HH01`); the summary's
  T4 `hnow` 5, T0's still 0. The Flow Dynamics page's *Manage Result* opens "Flow Dynamics Calibration Result",
  which shows one button per tool, "T1" to "T5", starts on the printer's current tool and lists only the chosen
  tool's entries; it reads the whole table as it opens and again as it shows its first tool, each
  `print.extrusion_cali_get` `{filament_id: ""}` with no other field, answered with an empty `filaments`.
  - Create: *New* opens "New Flow Dynamic Calibration", whose *Extruder* choice (a `ComboBox`) lists the tools as
    the Device tab labels them, "T1" to "T5". The name `opcp_t4`, Generic PLA, *Extruder* "T5" (set with
    `widget_set_value`, which fires the choice's event): the dialog fills *Nozzle* "High Flow" and *Nozzle
    Diameter* "0.4 mm" from T4's own nozzle, checked. k 0.025, *OK*: one `print.extrusion_cali_set` whose entry has
    `name` `"opcp_t4"`, `extruder_id` 4 and `nozzle_id` `"HH00-0.4"`, the app's form for a 0.4 high-flow nozzle,
    which differs from the `"HS00-0.4"` a standard-flow entry carries (the 1T6's T0 entries above); answered 0. The app reads the table again; the printer's answer gives the entry its `cali_idx`,
    with `extruder_id` 4 and that `nozzle_id`.
  - Read back: the window's button "T5" (`widget_click {label: "T5", class: "Button", within}`) lists the row
    `opcp_t4` with 0.025.
  - Edit: the row's *Edit*, 0.030, *Save*: one `print.extrusion_cali_set` whose entry has that `cali_idx`,
    `extruder_id` 4 and `nozzle_id` `"HH00-0.4"`, answered 0; the row reads 0.030.
  - Delete: the row's *Delete*: one `print.extrusion_cali_del` with that `cali_idx`, `extruder_id` 4 and `nozzle_id`
    `"HH00-0.4"`, answered 0; the window, still on T4, lists no `opcp_t4`, and the `print.extrusion_cali_get` the
    app sends after the delete is answered with no entry of that `cali_idx` or name.
  - From the step's start to its end the log holds no `print.extrusion_cali_set` or `print.extrusion_cali_del`
    naming `extruder_id` 0 or `nozzle_id` `"HS00-0.4"`; the 5T's `cali_version` rises by three, counted from its
    read at the step's start.
- A swapped nozzle, on the 5T: T1's spool holder (`Ext T1`, slot 254) holds Generic TPU `"OFgbpcy9"`, a filament
  the tool changer's presets offer (T2's holder holds Generic PLA Matte, which they do not). Its slot dialog ("AMS
  Materials Setting") is opened on the Status page by the "T2" pane button, then `{label: "Ext T1", class:
  "AMSLib"}`, then its edit strip at (26, 62) as A1's; its *PA Profile* options are read as A1's. Each swap below is
  made with the Status page showing, and its 5 s window starts once `printer_status` `tools[1].nozzle.diameter`
  shows the new diameter, so the app has seen it.
  - Swap: `nozzle_swap {tool: "1", nozzle: "6"}`, the rack's 0.6 spare: `/status` `device.nozzle` gives T1 0.6;
    `cali_version` stays as it was, and once the printer has reported for 5 s, no `print.extrusion_cali_get`.
  - An entry for it: *Manage Result*, *New*: the name `opcp_t1_06`, Generic TPU, *Extruder* "T2", which fills
    *Nozzle Diameter* "0.6 mm"; k 0.025, *OK*: one `print.extrusion_cali_set` whose entry has `extruder_id` 1 and
    `nozzle_id` `"HS00-0.6"`, answered 0. From *OK* on, every `print.extrusion_cali_get`, at least one, is
    `{filament_id: ""}` with no other field, and each is answered with exactly one entry, `opcp_t1_06`: `extruder_id`
    1, `nozzle_diameter` "0.6", `nozzle_id` `"HS00-0.6"`, `filament_id` `"OFgbpcy9"` (T4's entry is deleted, so
    nothing else is in the table). The window, its tool button "T2" pressed, still on its *Nozzle Diameter* "0.4
    mm", lists no row once its tip reads "No History Result" (the tip and the list are set in the same pass after
    the read the press starts); set to "0.6 mm" (`widget_set_value` on the window's only `ComboBox`, under the label "Nozzle Diameter"), it lists
    exactly `opcp_t1_06` with 0.025. The window closed.
  - The holder's dialog lists exactly "Default" and `opcp_t1_06`. Closed.
  - `nozzle_swap {tool: "1", nozzle: "1"}`, T1's own 0.4 back: once the printer has reported for 5 s, no
    `print.extrusion_cali_get`; the dialog opened again lists "Default" alone. `nozzle_swap {tool: "1", nozzle:
    "6"}` again: no read either, and the dialog lists `opcp_t1_06` again.
- A table too large, on the 5T: `pa_table_too_large {value: "true"}`, so the printer answers a read of the whole
  table -1 and still answers one narrowed to a diameter. *Manage Result*, "T2", "0.6 mm": the window lists
  `opcp_t1_06`; its row's *Edit*, 0.026, *Save*: one `print.extrusion_cali_set`, answered 0. From the edit on, at
  least one whole read `{filament_id: ""}` alone, each answered -1, and after the first of them narrowed reads, each
  `{filament_id: "", nozzle_diameter: <d>}` with no other field and answered 0, whose diameters are, as a set,
  exactly "0.2", "0.4" and "0.6" (each whole read answered -1 repeats them); the holder's dialog still lists
  `opcp_t1_06`. Then `pa_table_too_large {value: "false"}`.

**Not checked:**
- The calibration entries' temperatures, `setting_id` and flow ratio fields: the app derives them from presets.
- The exact `k_value`: the simulator draws it within ±0.008 of its type's base; the check holds it to that range
  and to the value the page shows.
- An entry picked for a spool holder past T0: the slot dialog gives it the same request as A1's; the step "A
  swapped nozzle" checks the choice it offers.
- A diameter fitted later while the table is read by diameter: the simulator's rack holds no diameter its tools
  have not listed; the unit tests cover it.
- *Manage Result*'s *Nozzle Diameter* does not follow the tool picked: a person picks both, as the step "An entry for
  it" does.
- Forced updates: the prompt sends the same confirm, and the print dialog's refusal under one
  is the print dialog's.
- The retry after a failed update (C11).
- Tools other than T0, T1 and T4 on the 5T, and the 5T's automatic calibrations: the 1T6 covers those.

**Strength:** Partial — each command's option bits and payload are checked exactly and each job followed through its
stages on both sides, and the dialog's stages read by name, but the calibration results are held to a range.
