# GUI automation tools

The design of this area's sweep tests. The rules every entry follows and the grades are in
[TESTS.md](../TESTS.md).

Five tests:

- `test_gui_tools` drives the app's own menus, rows, popups and web dialogs with the generic GUI tools.
- `test_search_popups` opens, types into and closes the settings search and the object list's search, two popups
  that close themselves unless the pointer is over them.
- `test_canvas_toolbar` drives the 3D views' own round buttons, sliders and menus, which ImGui draws, by the refs
  `widget_list` gives them, and the Preview's view state `app_state` and `view_set` give.
- `test_recording` makes and encodes recordings. What it can check depends on the machine's
  ffmpeg, and it says so in its output, so its verdict is kept apart from the others'.
- `test_call_forms` checks the forms a call takes: the names and values agents send, and a call with exactly an
  action's arguments doing what a person's pick does. Part of that needs the Design tab, which every app the sweep
  launches has.

Each runs in its job's app after the tests before it; `test_search_popups` runs in the serial phase, since it moves
the system pointer.

## `test_gui_tools`
`test_gui_tools.py` · Python

**Tests:** The generic GUI tools on the app's own widgets, as an agent drives any of them: context menus and a
button's menu listed and run by path without being shown, a person's own menu left open right after a call and drawn in
the main window's screenshot, the Edit
menu's items, the rows of the object list, of Compare presets and of the parameter table, the print button's popup, a
drop-down list, and Orca's web dialogs (the preset bundle dialog with the Export dialog above it, the colour picker
over the filament picker, the setup wizard and its pages' navigation, the Flushing volumes dialog), with the web view
`webview_run_javascript` runs in while they are open. Every menu item, row and page element the test runs or clicks is
checked by what it does to the project, the selection, the camera or the settings; a menu's listing is checked by the
items it holds.

**Starts from:** `start(c)`, the Generic Klipper Printer, compared with `{printer: KLIPPER, process: KLIPPER_STD,
filaments: [GENERIC_PLA]}`, on which every scenario runs. The web dialogs scenario starts with `start(c,
filaments=["Bambu PLA Basic @System"])`, and the drop-down list with `start(c)` again and the printer's
`support_multi_bed_types` turned on (see there). Before the first scenario the test reads back the baseline's settings
its checks depend on: the window at 1600 × 900 (`app_state.window.size`), since `E`'s pixel and the canvas captures
follow the window's size; the 3D view's labels off (`app_state.view.labels`), which the menus scenario turns on and
off; and `use_printer_agents` false (`preferences_get`), under which a printer without a print host gives the print
button's popup its two items. Three scenarios set more of their start: the dialog's rows turn Compare presets'
transfer checkbox off, the drop-down list sets the plate type, and the web dialogs scenario takes the wizard card's
printer out (see each). The login region the web dialogs scenario reads is the one stored setting no tool can set
(`preferences_set` refuses `region`, since changing it signs out of the cloud account); no test changes it, so the
scenario checks it is `""`. A plugin an earlier test left adds web views of its own (`test_web_ui`'s fixture adds a
page among the main window's tabs, whose web view is made only when shown), so the web dialogs scenario's script
with no modal open reads the reply's URL to know it ran in the Home page. Measured with the fixture installed: the
Home page answers, and `widget_list` lists its web view alone.

**Leaves:** The drop-down list's project and printer: the Klipper printer with `support_multi_bed_types` on as an
unsaved edit, `0.20mm Standard @MyKlipper` and one `Generic PLA @System` slot; the project saved as
`OUT/plate_type.3mf` and changed since, its plate type `Cool Plate`, which the app also stores for the printer. The
next `start()` discards the edit and the project, and the sidebar then stores the printer's default plate type, `High
Temp Plate`, again. The auto-answer rules for "Uniform scale" and "per-object setting mode". The Generic Marlin Printer
not installed, when an earlier test had installed it. The print button's mode, `Export G-code file`, which the app
keeps only while Remember last print action is on, and Compare presets' transfer checkbox on, which the app keeps
until it closes. The recent projects and the last folder opened, naming the projects it saved in its own output
folder. What the baseline lists the next `start()` resets, and no test reads the rest as it finds it, so the test
restores nothing.

**Reads:** `objects()` gives each object from `object_list` as its name, the plate it is on, its parts, each part as
its name and `type` (`part`, `modifier`, `negative`, ...), and whether its first instance is printable. `selection()` gives
`app_state.selection` as `{objects, parts}`, or empty. `menu(reply)` gives a reply's `popup_menu` as `{items,
checked, disabled}`, an absent list read as `[]`. `rows(target)` parses `widget_list`'s tree into rows, each with
its label path, its value, and whether it is selected or checked. `dialogs()` gives the titles of
`app_state.dialogs`, `windows()` the titles `window_list` lists, `colours()` each `filament_list` row's `colour`,
joined by `;`, `project_file(path)` the JSON of a saved project's `Metadata/project_settings.config`, and
`canvas_png(name)` the file `window_screenshot {target: "canvas", include_image: false, save_path: OUT/<name>.png}`
writes. `OUT` is the test's output folder: the folder `--out` names, else a new temporary folder. Every scenario
starts with `project_new {discard_changes: true, preset_changes: "discard"}` in the Prepare view and the
auto-answer rules for "Uniform scale" and "per-object setting mode" (OK) registered, and checks that `dialogs()` is
`[]` and `plate_list` gives one unnamed plate, current.

In the tables an object is written as its name, a colon, and its parts as name and type joined by `+`: `Cube: Cube
part + Generic-Cylinder modifier`. "As after N" means the state written out at step N, compared whole again.

**Scenario: menus of the 3D view and of a button**

It starts with the one filament slot `start()` leaves, the cube of the Add Cube action (`action_run`) and the iso
view (`view_set {camera: "iso"}`). The start is checked: `objects()` is `Cube: Cube part`, printable;
`app_state.presets.filaments` has 1 entry; `app_state.view.labels` is false. `C` is `mouse_gesture {action: "click",
button: "right", at: {object: 0, point: [6, -6, 12.5]}}`, a point on the cube's top away from the diagonal its two
top triangles share: the Add Cube action's cube is a tenth of the bed's longer side, 25 mm on the Klipper printer's
250 mm bed, unless a person saved a cube size of their own in its dialog (`primitive_size`), which no test does. `E` is the same right click at the canvas pixel (1000, 150), empty space
above the bed. After each `C` and `E`, and after step 19's listing, the test waits for `app_wait {for: "idle"}`, so
that a check that a listing changed nothing comes after anything the call set off.

`OBJECT` is the set of menu items the object menu must list: `Add Part>Cube`, `Add Negative Part>Cylinder`, `Add
Modifier>Cylinder`, `Add Support Blocker>Cube`, `Add Support Enforcer>Cube`, `Delete`, `Printable` and `Auto Drop`.
`DEFAULT` is the empty space's whole menu, in order: `Add Primitive>Cube`, `Add Primitive>Cylinder`, `Add
Primitive>Sphere`, `Add Primitive>Cone`, `Add Primitive>Disc`, `Add Primitive>Torus`, `Add Primitive>Text`, `Add
Primitive>SVG`, the ten handy models `Add Handy models>Orca Cube`, `>OrcaSliced Combo`, `>Orca Badge`, `>Orca
Tolerance Test`, `>3DBenchy`, `>Cali Cat`, `>Autodesk FDM Test`, `>Voron Cube`, `>Stanford Bunny`, `>Orca String
Hell`, then `Add Models`, `Paste` and `Show Labels`.

| # | Step | Objects after | Also checked |
|---|---|---|---|
| 1 | `C` | `Cube: Cube part`, printable | `menu()`'s items hold `OBJECT` and not `Add Primitive>Cube` or `Assemble`; `checked` is exactly `[Printable, Auto Drop]`; `dialogs()` `[]`: listing a menu runs nothing |
| 2 | `C` with `popup_item: "add modifier>cylinder"` | `Cube: Cube part + Generic-Cylinder modifier` | reply `ran` is `Add Modifier>Cylinder`: the path is matched ignoring case and named as the menu shows it |
| 3 | `action_run` Undo | `Cube: Cube part` | the menu item's command is one undo step |
| 4 | `action_run` Redo | as after 2 | |
| 5 | `widget_click {target: {menu: "Edit>Undo"}}` | `Cube: Cube part` | reply `clicked` is `Edit>Undo` (its label alone, though macOS shows the key after it) |
| 6 | `widget_click {target: {menu: "Edit>Redo"}}` | as after 2 | reply `clicked` is `Edit>Redo` |
| 7 | `C` with `popup_item: "Printable"` | as after 2, not printable | reply `ran` is `Printable` |
| 8 | `C` | as after 7 | `checked` is exactly `[Auto Drop]`: the listing reads the check item's state |
| 9 | `C` with `popup_item: "Printable"` | as after 2, printable | |
| 10 | `C` with `popup_item: "Add Modifier"` | as after 9 | refused, saying `Add Modifier` is a submenu; its details list `Add Modifier>Cylinder` |
| 11 | `C` with `popup_item: "Add Modifier>Pyramid"` | as after 9 | refused, saying the menu has no item `Add Modifier>Pyramid` |
| 12 | `object_select {none: true}`, then `E` | as after 9 | `selection()` empty after the select; the menu's items exactly `DEFAULT`, no `checked`, `disabled` exactly `[Paste]`: the clipboard is empty |
| 13 | `canvas_png("labels_off")`, then `E` with `popup_item: "Show Labels"`, then `canvas_png("labels_on")` | as after 9 | `app_state.view.labels` true; `labels_on.png` differs from `labels_off.png`: the 3D view draws the cube's label |
| 14 | `E` | as after 9 | `checked` exactly `[Show Labels]` |
| 15 | `E` with `popup_item: "Show Labels"`, then `canvas_png("labels_off_again")` | as after 9 | `app_state.view.labels` false; `labels_off_again.png` differs from `labels_on.png`: the label is gone again |
| 16 | `E` with `popup_item: "Add Primitive>Cylinder"` | as after 9, then `Cylinder: Cylinder part` | `app_state.objects` 2 |
| 17 | `widget_click {target: {label: "Add one filament"}}` | as after 16 | `app_state.presets.filaments` has 2 entries |
| 18 | `filament_set_colour {filament_slot: 1, colour: "#FF0000"}` and `{filament_slot: 2, colour: "#0000FF"}` | as after 16 | `colours()` `#FF0000;#0000FF` |
| 19 | `widget_click` of filament 1's `Click to edit preset` button, by the ref of the first button of that name `widget_list {target: "main"}` lists with a position and a size | as after 16 | items exactly `Edit`, `Merge with>Generic PLA`, `Decompose Color`, `Delete`, `Generic PLA` being the filament of slot 2 as the selector names it (Add one filament copies the last slot's, `PresetBundle::set_num_filaments`); `dialogs()` `[]`; `app_state.tab` `prepare` |
| 20 | the same with `popup_item: "Delete"` | as after 16 | reply `ran` `Delete`; `app_state.presets.filaments` has 1 entry and `colours()` is `#0000FF`: the slot whose button was clicked is the one deleted |
| 21 | `object_select {all: true}`, then `C` | as after 16 | `selection()` objects `[0, 1]` after the select; the items hold `Assemble`, `Align/Distribute>Align left (-X)` and `Delete`, and not `Add Part>Cube`: the menu is the multi-selection's, not one object's |
| 22 | `C` with `popup_item: "Delete"` | none | reply `ran` `Delete`: the multi-selection's Delete removes both objects; `app_state.objects` 0, `closed_menus` `[]`, `dialogs()` `[]` |

**Scenario: a person's menu right after a call** (Windows)

A menu that a call opens is taken instead of shown. One that a person opens is shown, also right after a call. The
scenario runs on the empty project with the iso view (`view_set {camera: "iso"}`), so that the menu is the empty
space's.

It runs only when named, `test_gui_tools.py --only "a person's menu"`, and a run without it, as the sweep's, prints
SKIP with the reason: the system shows these menus over every window on the desktop, also those of other apps, so they
would disturb whoever works there. Run it after a change to the app's idle handlers, to how the inspector takes menus
or to how captures read popups, with no other test showing menus at the same time. An app on a desktop the
screen does not show disturbs nobody; the test has to be started on that desktop too, since it finds and clicks only
the windows of its own desktop.

`P` is a person's right click at `E`'s pixel, sent through Windows and not by a call: `WM_RBUTTONDOWN` and
`WM_RBUTTONUP` posted to the 3D view's window, the app's visible window whose class starts with `wxGLCanvas`. It moves
no pointer, so other tests can run beside it. `shown()` is whether the app has a visible window of the system's menu
class, `#32768`. `close()` sends `WM_CANCELMODE` to the window that owns the menu (`GetGUIThreadInfo`), which closes
it, and waits up to 30 s for `shown()` to be false. The scenario ends with `close()` also when a step fails, since
`start()` closes no menu.

`person(call)` makes the call and then `P`, and holds when `shown()` comes true less than 1 s after the call was sent
and is still true after `app_state` is called three times. The 1 s is the app's own limit (`kMenuWindowGrace`): it
takes no menu that opens later than that after a call, so only a menu shown sooner proves that the call's hold ended
with the call. An attempt that does not hold is closed and made again until one holds or 30 s pass. On a busy machine
a menu can come too late to prove anything, a click can come before the app's first idle after the call, which counts
as the call's, and another app that comes to the front closes the menu.

`elsewhere()` is a person's right click at another place while a menu is open, which closes that menu and opens one
there. With a person's menu open it calls `app_state`, then posts `WM_CANCELMODE` to the menu's owner and the click at
pixel `{x: 900, y: 200}` of the view together, so that the app has no idle in between. It holds when a menu whose
window is at another place than the first one's is shown less than 1 s after the call was sent, and is still shown
after one more `app_state`. An attempt with no menu open first waits 1 s without a call and opens one with `P`.
Attempts repeat as for `person(call)`.

`no_menu.png` is the main window's screenshot, `window_screenshot {target: "main", include_image: false, save_path:
OUT/no_menu.png, overwrite: true}`, taken before step 1 once `app_wait {for: "idle"}` returns. `pictured()` is whether
the same call to `OUT/person_menu.png` draws the menu shown. An attempt with no menu shown opens one with `P` for the
next, 0.5 s later. Else it reads the menu's rectangle (`GetWindowRect`) less the main window's client origin
(`ClientToScreen`), scaled by the picture's width over the client area's and cut at the picture's edges, as a menu can
reach past the window. It holds when the menu is still shown at that place after the picture, at least 90 % of the
rectangle's pixels differ from `no_menu.png`'s, and no one colour fills 98 % of it, as a menu left undrawn would.
Attempts repeat for up to 30 s, since another app that comes to the front closes the menu.

Which way the capture reads the menu depends on the desktop: from the screen on the one the screen shows, and from the
menu itself on another one, such as an app started out of sight with `CreateDesktop` runs on. The scenario prints which
one it ran on, and a change to either way needs a run on its desktop. The harness starts the app only on the desktop
shown.

| # | Step | Checked after |
|---|---|---|
| 1 | `person(app_state)` | holds within 30 s: a call that only reads leaves the next menu to the person |
| 2 | `pictured()` | holds within 30 s: a screenshot draws in a menu, a window of its own, where it shows |
| 3 | `elsewhere()` | holds within 30 s: a call made while a person's menu is open leaves the next menu to the person too |
| 4 | `close()` | no menu is shown |
| 5 | `E` | the reply's menu is `DEFAULT` with `Paste` disabled, and `shown()` is false: the click of a call still lists its menu unseen |
| 6 | `person(E)`, `E` made without its wait for idle | holds within 30 s: a call that took a menu leaves the next one to the person |
| 7 | `close()`, then `app_state` | no menu is shown; `dialogs` `[]` |

On other systems the scenario prints SKIP with the reason: the test has no way there to click in one app without
moving the pointer the other tests share.

**Scenario: rows of the object list**

It starts with the Add Cube action's cube and the sidebar's Global/Objects switch on Objects (`widget_set_value
{target: {class: "SwitchButton", label: "Process"}, value: true}`). The start is checked: `objects()` is `Cube: Cube
part`, printable, on plate 0.

| # | Step | Checked after |
|---|---|---|
| 1 | `widget_list {target: "main", query: "row"}` | `rows()` holds the object list's `Plate 1` and, one level under it, `Cube` |
| 2 | `widget_click {target: {gltoolbar: "addplate"}}` | `plate_list` has 2 plates; `app_state.plates.current` 1 |
| 3 | `widget_click {target: {row: "Plate 1"}}` | reply `selected` `["Plate 1"]`; `app_state.plates.current` 0 |
| 4 | `widget_click {target: {row: "Plate 2"}}` | reply `selected` `["Plate 2"]`; current 1 |
| 5 | `widget_click {target: {row: "Plate 1"}}` | current 0 |
| 6 | `object_select {none: true}`, then `widget_click {target: {row: "Cube"}}` | `selection()` empty after the select; reply `selected` `["Plate 1>Cube"]`; `selection()` objects `[0]`, no parts |
| 7 | `view_set {look_at: [0, 0, 0], zoom: 1}` | `app_state.camera` `look_at` `[0, 0, 0]`, `zoom` 1 |
| 8 | `widget_click {target: {row: "Plate 1>Cube"}, double: true}` | reply `selected` `["Plate 1>Cube"]`; `app_state.camera.look_at` is the centre of the cube's `bbox` from `object_list` to 0.01 mm, and `zoom` above 1: a double click frames the object |
| 9 | `widget_click {target: {row: "Cube"}, button: "right"}` | `menu()`'s items hold `OBJECT`, `checked` exactly `[Printable, Auto Drop]`: the row's menu is the object's |
| 10 | the same with `popup_item: "Add Modifier>Cylinder"` | reply `ran` `Add Modifier>Cylinder`; `objects()` `Cube: Cube part + Generic-Cylinder modifier` |
| 11 | `widget_click {target: {row: "Cube>Generic-Cylinder"}}` | reply `selected` `["Plate 1>Cube>Generic-Cylinder"]`; `selection()` parts `[[0, 1]]` |
| 12 | `widget_click {target: {row: "Cube>Cube"}, modifiers: ["ctrl"]}` | reply `selected` `["Plate 1>Cube>Cube", "Plate 1>Cube>Generic-Cylinder"]`; `selection()` objects `[0]`, no parts: the two rows select every part of the cube, which the 3D view takes as the whole cube |
| 13 | `widget_click {target: {row: "Cube>Generic-Cylinder"}}` | `selection()` parts `[[0, 1]]`: a right click keeps a selection it is in, so the part is clicked alone first |
| 14 | the same with `button: "right", popup_item: "Change Type>Negative Part"` | reply `ran` `Change Type>Negative Part`; `objects()` `Cube: Cube part + Generic-Cylinder negative` |
| 15 | `widget_click {target: {row: "Plate 1>Cube", column: "Printable"}}` | `objects()` as after 14, not printable |
| 16 | `plate_slice` | plate 0's outcome `empty`, and `plate_list` gives it `sliced` false: the column did what Printable is for |
| 17 | `project_save {path: OUT/rows.3mf}`, `project_new`, `project_open` of the file | `objects()` is `[]` after the new project, then as after 15: the part's type and the printable flag are kept in the project file |
| 18 | `widget_click {target: {row: "Plate 1>Cube", column: "Printable"}}` | `objects()` as after 14, printable |
| 19 | `plate_slice` | plate 0's outcome `ok`; `plate_list` gives it `sliced` true |
| 20 | `app_state` | `dialogs` `[]`, `closed_menus` `[]` |

**Scenario: a dialog's rows, a table and a popup**

It starts with the Add Cube action's cube, the Objects switch on, and a cylinder modifier added from the cube row's
menu as in the rows scenario. The start is checked: `objects()` is `Cube: Cube part + Generic-Cylinder modifier`,
`app_state.presets.process` is `0.20mm Standard @MyKlipper`, and `windows()` holds no `Compare presets`. `SIDE` is
the labels of the main window's side buttons, as `widget_list {target: "main", query: "SideButton", include_menus:
false}` lists them: `Slice plate`, its unlabelled arrow, the print button, its unlabelled arrow. `TRANSFER` is the
locator `{label: "Transfer values from left to right", within: "Compare presets"}`, the window's transfer checkbox,
which the window shows once its two presets differ and keeps while the app runs, as the app makes the window once
and hides it on closing; each opening turns it off before reading the rows, so that they read as the window shows
them without it.

| # | Step | Checked after |
|---|---|---|
| 1 | `widget_click {target: {label: "Compare presets"}}` | `windows()` holds `Compare presets`; `dialogs()` `[]`, as it is modeless |
| 2 | `widget_set_value {target: {class: "PresetComboBox", within: "Compare presets", index: 5}, value: "0.12mm Fine @MyKlipper"}`, then `widget_set_value {target: TRANSFER, value: false}` | `rows()` of the window hold the header row `"0.20mm Standard @MyKlipper" vs "0.12mm Fine @MyKlipper"` and, under it, `Quality>Layer height>Layer height` with the value `0.2 \| 0.12`: both presets' values |
| 3 | `widget_click {target: {row: "Quality>Layer height>Layer height", within: "Compare presets"}}` | reply `clicked` holds that path; `rows()` read the row as selected |
| 4 | `keyboard_press {target: {class: "DiffPresetDialog"}, keys: "Escape"}` | `windows()` holds no `Compare presets`; `app_state.presets.process` is still `0.20mm Standard @MyKlipper` and `preset_list` marks no process preset modified: comparing changed nothing |
| 5 | steps 1 to 3 again, then `widget_set_value {target: TRANSFER, value: true}`; then `widget_set_value {value: false}` on each option row `rows()` reads checked, and `widget_set_value {target: {row: "Quality>Layer height>Layer height", within: "Compare presets"}, value: true}` | after the checkbox, `rows()` read every option row checked, as each row's toggle starts on; at the end, the layer height row alone of the option rows reads checked, and the bottom shell layers row (3 against 5) reads unchecked |
| 6 | once `widget_list` of the window lists the `Transfer` button enabled, waited up to 30 s, `widget_click {target: {label: "Transfer", within: "Compare presets"}}` | the wait is met; `windows()` holds no `Compare presets`; `app_state.presets.process` is `0.12mm Fine @MyKlipper` and `preset_list` marks it modified; `settings_get` of the process gives `layer_height` `"0.2"`, the left preset's value, and `bottom_shell_layers` `"5"`, the right preset's own: only the checked row was transferred |
| 7 | `object_select {objects: [0]}`, then `widget_click {target: {row: "Plate 1>Cube"}, button: "right", popup_item: "Edit in Parameter Table"}` | `selection()` objects `[0]`, no parts, after the select; the click replies `blocked_by_dialog`; `dialogs()` `["Object/Part Settings"]` |
| 8 | `widget_list {target: "dialog"}` | the table's rows are `Cube` twice (the object, then its part) and `Generic-Cylinder` once |
| 9 | `widget_click {target: {row: "Generic-Cylinder", within: "Object/Part Settings", column: "Wall loops"}}` | `selection()` parts `[[0, 1]]`: a cell's click selects its part, as the table tells the object list; the click's result has `column` `Wall loops`, read from its reply or, when it replies `blocked_by_dialog`, from its job once step 10 has closed the dialog |
| 10 | `dialog_answer {dialog: {title: "Object/Part Settings"}, button: "close"}` | reply `closed` true; the step 7 job ends without an error; `dialogs()` `[]` |
| 11 | `widget_click {target: {class: "SideButton", index: 3}}`, the print button's arrow | `widget_list {target: "popup"}` lists the popup and exactly its buttons `Print` and `Export G-code file`, in order |
| 12 | `widget_click {target: {class: "SideButton", label: "Print"}}` | reply `clicked` `Print`; `widget_list {target: "popup"}` lists no node; `SIDE` is `Slice plate`, none, `Print`, none: the print button shows the mode picked; `dialogs()` `[]` |
| 13 | step 11 again, then `widget_click {target: {class: "SideButton", label: "Export G-code file"}}` | the popup as at 11, then no popup node; `SIDE` is `Slice plate`, none, `Export G-code file`, none: each pick changes the button from the other's label, whichever it showed at the start; `dialogs()` `[]` |
| 14 | `app_state` | `dialogs` `[]`, `closed_menus` `[]` |

**Scenario: Orca's own web dialogs**

It starts with `start(c, filaments=["Bambu PLA Basic @System"])`, compared with `{printer: KLIPPER, process:
KLIPPER_STD, filaments: ["Bambu PLA Basic @System"]}`: the Orca Filament Library's Bambu PLA Basic, which suits any
printer. A filament whose name starts with `Bambu` opens Orca's own filament picker (`PresetComboBoxes.cpp`), which
finds the library's filament id `OFoiVqVM` under Bambu's `GFA00` (`FilamentColorCodeQuery::GetFilaInfoMap`). Slot 1's
colour is the `#26A69A` `start()` gives it. When `preset_list {type: "printer"}` offers `MyMarlin 0.4 nozzle`, the
Generic Marlin Printer whose wizard card step 25 ticks, the scenario takes it out first (`printer_uninstall {models:
[{vendor: "Custom", model: "Generic Marlin Printer"}]}`), so that the card starts unticked; no test installs it. The start is checked: `app_state.presets.filaments` is `["Bambu PLA Basic
@System"]`, `colours()` is `#26A69A`, `preferences_get` gives `region` as `""`, the selected printer is `MyKlipper
0.4 nozzle`, and `preset_list {type: "printer"}` offers no `MyMarlin 0.4 nozzle`. `HOME` is the ref of the first web
view `widget_list {target: "main", query: "webview"}` lists on the Home tab; `BUNDLE_VIEW` is the locator `{class:
"webview", within: "Preset Bundle"}`, the bundle dialog's web view; `HEX` is the locator `{web: "Hex color", within:
"Color Picker"}`; `WIZARD` is `within: "Setup Wizard"`. The Klipper printer offers Flushing volumes in its sidebar
once it has a second filament, as its single extruder multi-material is on.

| # | Step | Checked after |
|---|---|---|
| 1 | `view_set {tab: "home"}`, then `webview_run_javascript {code: "1 + 1"}` | `widget_list {target: "main", query: "webview"}` lists a web view, `HOME`; the script replies `result` 2 with a `url` holding `web/homepage/index.html`: with no modal open and no target, it runs in the one web view shown |
| 2 | `action_run` Preset Bundle | `blocked_by_dialog`; `dialogs()` `["Preset Bundle"]`; its page lists the elements named `#refresh_btn` and `#close_btn` and the text `Version` and `Update` of its top list's header |
| 3 | `webview_run_javascript {code: "1", target: HOME}` | refused with "modal dialog is open": a web view behind the modal takes no script |
| 4 | `webview_run_javascript {code: "document.title"}` | `result` `Preset Bundle`: with no target, the topmost modal's page |
| 5 | `webview_run_javascript {code: "!!document.getElementById('close_btn')", target: BUNDLE_VIEW}` | `result` true: the topmost modal's web view by locator |
| 6 | `webview_run_javascript {code: "SendWXMessage(JSON.stringify({command: 'export_page'}))"}`, the message the page's Export sends | `dialogs()` `["Preset Bundle", "Export Preset Bundle"]` within 30 s; then the test waits up to 30 s for `widget_list {target: "dialog", query: "webview"}` to list the Export dialog's web view at `ExportPresetDialog`, as it shows `about:blank` until its first navigation starts |
| 7 | `webview_run_javascript {code: "1", target: BUNDLE_VIEW}` | refused with "is under": a dialog under the topmost takes no script |
| 8 | `webview_run_javascript {code: "1"}` | the reply's `url` holds `ExportPresetDialog`: with no target, the topmost of the two |
| 9 | `dialog_answer {button: "close"}` | `dialogs()` `["Preset Bundle"]` within 30 s |
| 10 | `widget_click {target: {css: "#close_btn", within: "Preset Bundle"}}` | reply `closed` true with no `dialogs`, none being left under it: a page that closes its dialog is told by the close, where a click whose page does not answer is refused after the call's 10 s; the step 2 job ends without an error; `dialogs()` `[]` |
| 11 | `view_set {tab: "prepare"}`, then `widget_click {target: {label: "1", class: "wxBitmapButton"}}`, slot 1's colour | `blocked_by_dialog`; `dialogs()` `["Select Filament"]`; the dialog lists `#26A69A`, the slot's colour |
| 12 | `widget_click {target: {label: "+ More Colors", within: "Select Filament"}}` | `blocked_by_dialog`; `dialogs()` `["Select Filament", "Color Picker"]`, the picker on top |
| 13 | `widget_set_value {target: HEX, value: "FF0000"}` | reply `value` `FF0000FF`; `HEX`'s field lists `FF0000FF` |
| 14 | `mouse_gesture {target: {css: "#spectrum", within: "Color Picker"}, action: "drag", x: 20, y: 20, to: [200, 100], steps: 6}` | reply `done` `drag`; `HEX`'s field lists eight hex digits other than `FF0000FF`: the drag picked another colour |
| 15 | `widget_set_value {target: HEX, value: "3366CC"}` | reply `value` `3366CCFF`; `HEX`'s field lists `3366CCFF` |
| 16 | `widget_click {target: {web: "OK", within: "Color Picker"}}` | reply `closed` true and `dialogs` `["Select Filament"]`; the step 12 job ends without an error; the dialog lists `#3366CC` and no `#26A69A` |
| 17 | `dialog_answer {dialog: {title: "Select Filament"}, button: "cancel"}` | the step 11 job ends without an error; `dialogs()` `[]`; `colours()` `#26A69A`: a cancelled pick changes nothing |
| 18 | steps 11 (its click), 12, 15 and 16 again, then `dialog_answer {dialog: {title: "Select Filament"}, button: "ok"}` | `dialogs()` `[]`; `colours()` `#3366CC`: the colour the picker returned is slot 1's |
| 19 | `project_save {path: OUT/colour.3mf}` | `project_file()` of it gives `filament_colour` `["#3366CC"]` |
| 20 | `action_run` Setup Wizard | `blocked_by_dialog`; `dialogs()` `["Setup Wizard"]`; its page lists `Europe` within 30 s |
| 21 | `widget_click {target: {web: "Europe", WIZARD}}` | reply `checked` true; `widget_list` of the wizard lists `Europe` checked |
| 22 | `widget_click` by the ref `widget_list {target: "dialog"}` gives the page's `Next` button | reply `navigated` true with a `url` holding `/guide/21/`, the printer page |
| 23 | once `webview_run_javascript {code: "location.pathname"}` holds `/guide/21/`, waited up to 30 s, `widget_click` by the step 22 ref again | refused with "page changed": a ref from before the page navigated is stale |
| 24 | `webview_run_javascript {code: "location.reload(); 1"}` | reply `navigated` true: a reload at the same URL is told as a navigation |
| 25 | once the page lists the card, waited up to 30 s, `widget_click {target: {web: "Nozzle 0.4 Marlin", kind: "button", WIZARD}}`, the Generic Marlin Printer's card | reply `checked` true; `widget_list` of the wizard lists that card checked |
| 26 | `dialog_answer {dialog: {title: "Setup Wizard"}, button: "close"}` | reply `closed` true; the step 20 job ends; `dialogs()` `[]`; `region` still `""`, the selected printer still `MyKlipper 0.4 nozzle`, and `preset_list` still offers no `MyMarlin 0.4 nozzle`: closing the wizard keeps neither choice |
| 27 | `widget_click {target: {label: "Add one filament"}}`, then `widget_click {target: {label: "Flushing volumes"}}` | `dialogs()` `["Flushing volumes for filament change"]` within 30 s; then the test waits up to 30 s for the dialog's web view to be listed at `WipingDialog.html`, as at step 6 |
| 28 | `webview_run_javascript {code: "typeof document.title"}` | `result` `string`, and the reply's `url` holds `web/flush/WipingDialog.html`, the page the dialog loads |
| 29 | `dialog_answer {button: "close"}` | the step 27 click's job ends without an error; `dialogs()` `[]` |

**Scenario: a drop-down list**

The list is the plate type's, which the sidebar shows only for a Bambu Lab printer or one with
`support_multi_bed_types` (`Sidebar::update_all_preset_comboboxes`); without it the Klipper printer has one plate
type, its default `High Temp Plate`. The scenario runs last and starts with `start(c)`, compared with `{printer:
KLIPPER, process: KLIPPER_STD, filaments: [GENERIC_PLA]}`; then `settings_set {type: "printer", values:
{support_multi_bed_types: "1"}}`, an unsaved edit of the printer that the next `start()` discards; the sidebar's
Global/Objects switch on Global, as `start()` leaves it, so that the sidebar shows one plate type list; and the plate
type set with `project_set_settings {values: {curr_bed_type: "Cool Plate"}}`, since the plate type the switch finds is
stored state (see **To settle**). The start is checked: the project's `curr_bed_type` is `Cool Plate`.

| # | Step | Checked after |
|---|---|---|
| 1 | `widget_click {target: {class: "ComboBox", label: "Smooth Cool Plate"}}` | the popup's rows are exactly, in order, `Cool Plate (SuperTack)`, `Smooth Cool Plate`, `Textured Cool Plate`, `Engineering Plate`, `Smooth High Temp Plate`, `Textured PEI Plate`: the order of the filament settings' bed temperatures |
| 2 | `widget_click {target: {row: "Textured PEI Plate"}}` | reply `clicked` `Textured PEI Plate`; the project's `curr_bed_type` `Textured PEI Plate`, and `plate_list` gives plate 0 that type |
| 3 | `project_save {path: OUT/plate_type.3mf}` | `project_file()` of it gives `curr_bed_type` `Textured PEI Plate`: the pick is kept in the project file |
| 4 | `widget_set_value {target: {class: "ComboBox", label: "Textured PEI Plate"}, value: "Smooth Cool Plate"}` | `curr_bed_type` `Cool Plate` |
| 5 | `app_state` | `dialogs` `[]`, `closed_menus` `[]` |

**To settle in review:**
- The object menu's `checked` for a new cube (menus, step 1; rows, step 9): `Printable` and `Auto Drop`, as an
  instance is printable and an object's `auto_drop` starts true (`Model.hpp`); Flush Options' check items show only
  when the plate holds two filaments. The object menu (`create_extra_object_menu()`) has no `Assemble`, which the
  multi-selection menu adds while only objects are selected (`can_merge_to_multipart_object()`).
- The empty space's menu `DEFAULT` (menus, step 12), from `create_default_menu()` and `handy_models()` in
  `GUI_Factories.cpp`, with labels off, as the start sets them. Writing it whole makes a new handy model a change to
  this entry.
- Filament 1's `Click to edit preset` button (menus, step 19) is the first of that name with a position and a size in
  `widget_list`. The printer's button of that name comes first in the listing but is hidden until the pointer is over
  its panel, and on Windows and macOS `{label: "Click to edit preset", index: 0}` still names it, as the locator's
  index counts it (its menu is `Edit preset` and `Add/Remove presets`); only on Linux is index 0 filament 1's. So the test names the button by the ref of the first one shown. Its menu is
  `create_filament_action_menu()`'s. The Klipper printer is a single-extruder multi-material printer
  (`single_extruder_multi_material` 1 in `fdm_klipper_common`), so the button opens that menu, and its `Merge with`
  and `Delete` items are there, as on a Bambu Lab printer (`Sidebar::should_show_SEMM_buttons`); `Merge with` names
  the other slot by its preset's alias, the name before ` @`.
- A call that opens a dialog the start's rules answer (the Add Cube action's size dialog, Add Modifier's tip) is
  followed to its end through that dialog, not judged by its first reply: under load the reply is at times
  `blocked_by_dialog` for a dialog whose rule has queued its press but not yet made it. The test passes with or
  without that; a reply that waits on a dialog no rule answers still fails the call after 60 s.
- Two part rows that select every part of the object (rows, step 12) make the 3D view's selection the whole object:
  `Selection::update_type()` switches to the instance mode when every part of the one instance is selected (on
  `main` since 1555904beff), and `app_state.selection` lists `parts` only for a selection of parts. So `selection()`
  reads objects `[0]` with no parts, while the reply's `selected` lists both rows.
- A plate whose only object is not printable slices to `empty` (rows, step 16): `classify_plates()` gives `empty` to a
  plate without printable instances. If the slice is refused instead, the step asserts that refusal's code.
- Compare presets (dialog rows, steps 2 to 4): the row value `0.2 | 0.12` (the cells after the label, joined) and the
  header row's label. Index 5 is the process preset's right-hand combo, the printer's and filament's coming first and
  the SLA material's being hidden. Escape closes the window: a wx dialog's Escape presses its `wxID_CANCEL` button,
  which `DiffPresetDialog` has (its `DialogButtons` Cancel), and that button's handler hides the dialog.
- Compare presets' Transfer (dialog rows, steps 5 and 6): the checkbox "Transfer values from left to right" shows the
  rows' toggle column and the Transfer button, which is enabled while a row is selected and the process preset has no
  unsaved changes, a state the dialog sets as the app idles (`wxEVT_UPDATE_UI`), so a click right after the row toggles
  can find the button still disabled, and the step waits for it; Transfer hides the dialog and the process tab's
  `transfer_options()` selects the right-hand preset and gives it the toggled rows' left-hand values
  (`MainFrame::make_diff_dialog()`, `Tab.cpp`). A row's toggle starts on (`ModelNode::m_toggle`) and is set as a row's
  checkbox, which `widget_set_value` takes. The two presets' values come from the Custom vendor's profiles:
  `layer_height` 0.2 against 0.12, `bottom_shell_layers` 3 (`fdm_process_common`) against 5 (`0.12mm Fine @MyKlipper`).
- The print button's popup (dialog rows, steps 11 to 13): a printer of another vendor than Bambu Lab, with
  `use_printer_agents` off, offers `Print` and `Export G-code file`, and `Export plate sliced file` only when the
  printer takes a G-code 3MF (`use_3mf`), which the Klipper printer does not (`MainFrame::available_print_actions`).
  The test picks `Print` and then `Export G-code file`, so that each pick changes the label the other left, whatever
  the button showed first; picking `Print` sends nothing, and the button is disabled until a slice.
- The plate type is kept per printer (drop-down list, start): every pick, and every plate type the sidebar sets,
  is stored in the app config under the printer (`Plater::priv::on_select_bed_type`, which
  `set_bed_type_accord_combox` runs too), and while the printer supports several plate types the sidebar takes the
  stored one when it shows the printer (`Sidebar::update_all_preset_comboboxes`). The Klipper printer's saved preset
  has `support_multi_bed_types` off, so the sidebar sets and stores its default, `High Temp Plate`, whenever it shows
  the printer: at launch, and when `start()` discards the switch. Turning the switch on then finds `High Temp Plate`,
  also after a run killed between steps 2 and 4, whose `Textured PEI Plate` the next launch overwrites (measured).
  The start still sets the plate type it needs rather than relying on that.
  `project_set_settings` sets the list as a pick does. In the Objects mode the sidebar can show the plate's own `Bed
  type` list too; on Global the list the locator names is the only one. With `support_multi_bed_types` on, the
  Klipper printer's list offers the six plate types step 1 reads, the ones `project_get_settings` gives as
  `curr_bed_type`'s `offered`.
- A cell's click in the parameter table selects its part in the object list (dialog rows, step 9), as the table's
  cell selection calls the object list's `select_items()`. The table lists an object's row and, for an object of
  more than one part, a row per part (`construct_object_configs()`). The table then builds the part's settings
  beside it, and when that outlasts the reply's time the click replies `blocked_by_dialog` and its job ends once the
  dialog closes: measured in Expert mode on the app's first build of those settings, and under load in Advanced
  mode. So the click's result is read at its end; the selection is read before the close.
- A double click frames at once (rows, step 8): the camera's target is set to the selection's box centre in the
  click's own handling (`Camera::zoom_to_box()`).
- The Select Filament dialog shows `#26A69A` as hex, not a colour name (web dialogs, step 11), as that colour has no
  Bambu colour code; and its OK stores the picked colour as `#3366CC`, in capitals (step 18).
- The login region reads `""` (web dialogs, start and step 26): a new data folder stores none, no tool can set it,
  and no test finishes the wizard, which is what stores one.
- The wizard card `Nozzle 0.4 Marlin` (web dialogs, step 25) is the Generic Marlin Printer's: the printer page names a
  Custom printer by the second word of its model and lists its nozzles (`CreatePrinterBlock` in
  `web/guide/21/common.js`); the Klipper printer's card, installed, reads `Nozzle 0.4 · 0.2 · 0.6 · 0.8 Klipper` and
  starts checked.
- The preset bundle page (web dialogs, step 2), from `PresetBundleDialog/index.html`: the Refresh button and the
  Close element by their ids, and the top list's column headings as text; its auto-update switch is commented out of
  the page, and its bundle lists, which hold what the data folder holds, are not read.
- The web view a script runs in (web dialogs, steps 1 to 9 and 28): `webview_run_javascript` without a target takes
  the topmost modal's web view, else the only one shown (`default_webview()` in `Tools/GuiTools.cpp`), and refuses a web
  view in a dialog under the topmost, or behind a modal, before it runs (`guard_page()`); no dialog is named there.
  The Flushing volumes dialog (steps 27 to 29) runs that same code as step 4; it stays as the one web dialog here
  whose web view the app makes with `wxWebView::New` (`WipingDialog`), where the bundle dialogs' come from
  `WebViewHostDialog`'s `WebView::CreateWebView`.
- The Export dialog's title, `Export Preset Bundle` (web dialogs, step 6), is the one
  `ExportPresetBundleDialog::create_webview()` sets; the Flushing volumes dialog's is `Flushing volumes for filament
  change` (`WipingDialog`).
- Two labels' captures differ (menus, steps 13 and 15): the object's label is drawn into the 3D view, which the
  canvas capture holds, so turning it on or off changes the picture's bytes.

**Not checked:**
- The refusals of a disabled menu item, an input that opened no menu, a bad column, a row without a checkbox and a
  locator that names two rows: unit tests in `tests/slic3rutils/test_mcp_results.cpp` cover them on built menus and
  lists.
- The object menu and the multi-selection menu whole: they hold items that depend on the object, the selection and
  the slots (Edit Text, cut info, Change Filament, Flush Options, Fix Model), so only the sets named are fixed.
- The menu items only listed, not run (the other add submenus, `Auto Drop`, the handy models, `Add Models`): the
  commands behind them are other tests' (`test_speed_dial` runs one handy model's action, and `object_add_primitive`
  is run throughout the objects tests).
- A person's menu in the sweep, which leaves that scenario out, and on macOS and Linux, where it can't run. The same
  code decides it on every system: the app's idle handler, `UiInspector::on_idle()` and `UiInspector::on_menu()`.
- Which menu `P` opens: only that one is shown. Step 5 lists the menu of the same pixel.
- What the picture of a person's menu shows: a menu drawn wrong but over its whole rectangle, or past it, passes. Nor
  how a tooltip, a native combo box's list or a web page's drop-down list is drawn, nor a recording of any of them, nor what a
  capture does when WebView2 hangs.
- How often a person's menu is taken: one attempt that holds passes, so a menu that is taken now and then does too.
- A menu that a call's queued work opens after the call has returned, which is closed unseen: the unit test "a menu
  opened while a call acts on the UI is listed, run by its path or closed unseen, never shown" covers it.
- What the labels show: the canvas captures are compared with each other only, so a label drawn wrong but drawn
  passes.
- `closed_menus` is checked empty with no control: a call fills it only when it opens a second menu, which the unit
  test "a menu opened while a call acts on the UI is listed, run by its path or closed unseen, never shown" covers.
  Each `closed_menus` `[]` is of the menus closed since the scenario's start (`menus_left()`): the list keeps the
  app's run's last three, and an earlier test in the same app can leave one there.
- Editing a parameter table cell: `widget_set_value` sets no table cell, so the GUI tools cannot edit the table.
- Compare presets' transfer to presets of other types, or of more than one value.
- What the print button does in the mode picked: `test_files` exports the sliced file through `project_export`. The
  popup of a Bambu Lab printer (Print plate, Send, Export plate sliced file and the rest): only the Klipper printer's
  two items are checked.
- The plate type lists of other printers: only the Klipper printer's, with `support_multi_bed_types` on, is read.
- Finishing the wizard, which installs printers and filaments: the install tests own installs. What the reloaded
  printer page holds beyond the card step 25 ticks.
- The printers other tests installed: the printer list is read for the one printer the wizard's card names.
- Closing a dialog from its page by a script (`webview_run_javascript` clicking `#close_btn`): it takes the branch
  step 10's click takes. Both tools follow their page call with `observe_page()` (`Tools/GuiTools.cpp`), which replies
  `closed` once the dialog leaves the modal stack, so step 10 covers it.
- How soon the page's Close is told (web dialogs, step 10): the web view's destruction ends the click's wait for its
  page (`PageCalls` in `WebPages.cpp`), and without that the click is refused after its 10 s, so the reply's `closed`
  stands for the promptness and no time is measured; on Windows the click replies in 0.1 to 0.15 s.
- The waits for the Export and Flushing volumes dialogs' web views to leave `about:blank` (steps 6 and 27), for the
  printer page's URL (step 23) and for its card (step 25) have no check of their own: one that runs out its 30 s ends
  the scenario with a failure naming what it waited for.
- The filament step 27 adds: only that the Flushing volumes button opened its dialog.
- A script with no target and no modal while a plugin's page is shown: the Home tab is the one shown.
- The colour the spectrum drag picks: the page works it out from the canvas's layout, so only "another valid colour"
  is checked.
- How menus, rows and dialogs look, but for a person's menu (step 2 there): nothing else is shown and captured.

**Strength:** Strong — every menu item, row and page element it runs is checked by its effect on the project, the
selection, the camera or the settings, and every script by the page it ran in or the refusal's words; only the
spectrum drag's colour is checked as another valid colour.

## `test_canvas_toolbar`
`test_canvas_toolbar.py` · Python

**Tests:** The ImGui controls of the 3D views that `widget_list` lists by the names their code gives them: the canvas
toolbar's buttons and its menu in Prepare and in the Preview, the Preview's own toolbar and menu, and the layers and
moves sliders with the values they show. Each menu item reads as a checkbox whose state is the eye beside it, a greyed
one reads `[disabled]`, and the two popups list under their names. Each control is clicked by its ref, or by a locator
with the popup's name as its `window`, and the click is read back through `app_state.view` or `app_state.preview`,
and the item's state through a second listing. It also checks `view_set`'s `one_layer`, `moves`, `idex_toolhead` and
`belt_raw_gcode` and what `app_state` reads of them, that a `view_set` refused for one field changes none, and that
`one_layer` and `moves` are refused for an unsliced plate while the Preview still holds another plate's toolpaths,
and a `moves` past an int's range is refused; and `app_notify`, with the Preview menu drawn over the notification it
shows, the notification closed by its `Close` button, and the level an open notification keeps, with the text
`app_state` keeps for it, when the same text but for its spaces is shown again.

**Starts from:** `start(c)`, the Generic Klipper Printer, compared with `{printer: KLIPPER, process: KLIPPER_STD,
filaments: [GENERIC_PLA]}`: neither IDEX nor a belt printer. It reads back the baseline's values its checks depend on:
the window at 1600 × 900 (`app_state.window.size`), where nothing covers the toolbars and menus; and `app_state.view`'s
gridlines, axes, navigator and the G-code window on, labels, overhangs, outline and wireframe off, projection
`perspective`, `one_layer` false and `idex_toolhead` true; and the preferences `preview_reduced_detail_mode` `off` and
`preview_dim_previous_layers` false (`preferences_get`), a new folder's, which the Preview menu's dragging items and
Dim lower layers show. The Preview scenario starts with `start(c)` again, adds the Add Cube action's cube with the
"Uniform scale" auto-answer rule (OK) registered, deselects it (`object_select {none: true}`), since a selected
object's info notification stays as long as it is selected, and slices it with `plate_slice`.

**Leaves:** Prepare shown, with the one plate, whose Preview is at layers 1 to 60 of the cube's 125; one layer mode
off, the section view off and its panel closed, with no menu and no notification of its own open: each scenario closes its menus
with a click on empty canvas. The display switches as the baseline has them, each one the test turns off turned on
again. The "Uniform scale" auto-answer rule, which the next `start()` clears.

**Reads:** `windows(c)` parses `widget_list {target: "main", include_menus: false, include_web: false}` into its
`imgui_window` nodes, in order, each with its label and its `imgui` items, in order; an item as its name (else its
label), its class, its value, and whether it is `[checked]`, `[unchecked]` (`checked` None for neither) and
`[disabled]`, with its ref. `items(c, window)` gives the items of the one window with that label, or None when no
window has it. `view(c)` is `app_state.view`, `preview(c)` is `app_state.preview`. `CANVAS_MENU` is the canvas menu's
items in order: `3D Navigator`, `Zoom button`, `Axes`, `Gridlines`, `Overhangs`, `Outline`, `Wireframe`, `X-Ray`,
`Realistic View`, `Perspective`, `Focus mode`, `Center of mass`, `Labels`. `FIXED` is the items whose state the
baseline fixes, with it: `3D Navigator`, `Axes`, `Gridlines` and `Perspective` checked; `Overhangs`, `Outline`,
`Wireframe` and `Labels` unchecked. `NOTICE` is the text `Canvas toolbar test notice`, which nothing else shows. `notices(c)` gives the `text` and
`level` of each `app_state.notifications` entry whose text is `NOTICE`. `SPACED` is `NOTICE` with its first space
doubled. `panel(c)` is whether any window of `windows(c)`
lists `Follow camera`, the section view panel's checkbox. `windows(c)` also gives each window's
rectangle and its texts. `CLOSE` is `mouse_gesture {action: "click", x: 800, y: 150}` on the canvas shown,
empty space above the bed: a pixel given as `x`/`y` is not refused for the open popup, as a point given as `at` is.

**Scenario: Prepare's toolbar and menu**

| # | Step | Checked after |
|---|---|---|
| 1 | `windows(c)` | `items(c, "Canvas Toolbar")` holds `Section view` (button, unchecked) and `Canvas menu` (button), in that order, with `Zoom to fit` between them or absent; `items(c, "Canvas menu")` None |
| 2 | `widget_click` of `Canvas menu` by its ref | `items(c, "Canvas menu")` is `CANVAS_MENU` in order, each a `checkbox`, none disabled; `FIXED` holds; `Zoom button` checked exactly when step 1 listed `Zoom to fit` |
| 3 | `widget_click` of `Gridlines` by its ref | `view(c).gridlines` false; the menu still open, `Gridlines` unchecked, the rest of `FIXED` as after 2 |
| 4 | `widget_set_value {target: <Gridlines' ref>, value: true}` | reply `checked` true; `view(c).gridlines` true; `Gridlines` checked |
| 5 | `widget_click {target: {imgui: "Axes", window: "Canvas menu"}}` | `view(c).axes` false; `Axes` unchecked: the popup's name finds its items |
| 6 | `widget_set_value {target: {imgui: "Axes", window: "Canvas menu"}, value: true}` | reply `checked` true; `view(c).axes` true; `FIXED` holds |
| 7 | `CLOSE` | `items(c, "Canvas menu")` None |
| 8 | `widget_set_value {target: <Section view's ref>, value: true}` | reply `checked` true; `Section view` checked; `panel(c)` true; `view(c).section.on` true: the click that opens the panel turns the cut on |
| 9 | `view_set {section: {on: false}}` | `view(c).section.on` false; `Section view` checked and `panel(c)` true: turning the cut off leaves the panel open |
| 10 | `view_set {section: {on: true}}` | `view(c).section.on` true; `Section view` checked; `panel(c)` true |
| 11 | `widget_set_value {target: <Section view's ref>, value: false}` | reply `checked` false; `Section view` unchecked; `panel(c)` false; `view(c).section.on` true: closing the panel keeps the cut |
| 12 | `view_set {section: {on: false}}` | `view(c).section.on` false; `Section view` unchecked; `panel(c)` false |
| 13 | `view_set {idex_toolhead: false}` | reply `idex_toolhead` false; `view(c).idex_toolhead` false |
| 14 | `view_set {idex_toolhead: true}` | reply `idex_toolhead` true; `view(c).idex_toolhead` true |
| 15 | `view_set {tab: "prepare", belt_raw_gcode: true}` | refused with "for a belt printer's G-code"; `view(c).belt_raw_gcode` None; `app_state.tab` `prepare` |
| 16 | `view_set {tab: "prepare", one_layer: true}`, with nothing sliced | refused with "need the Preview's toolpaths"; `view(c).one_layer` false |

**Scenario: the Preview's toolbar, sliders and menus**

It starts with the cube sliced, the Preview shown (`view_set {tab: "preview"}`) and `app_wait {for: "idle"}`, so that
the Preview has loaded the toolpaths, and every layer shown (`view_set {layer_range: [1, 125]}`), since a new slice can
keep the range an earlier one showed. The start is checked:
`preview(c).layer_count` 125 (the 25 mm cube at 0.2 mm layers) and `layers` [1, 125]; `view(c).one_layer` false.

| # | Step | Checked after |
|---|---|---|
| 1 | `windows(c)` | `items(c, "Preview Toolbar")` is `One layer mode` (button, unchecked), `Preview menu` (button); `items(c, "Layers slider")` is `Layers` (slider) = `1-125`; `items(c, "Moves slider")` is `Moves` (slider) whose value is `preview(c).moves[0]` written as a number; `preview(c).moves[0]` is `moves[1] - 1`, `moves[1]` above 1: the slider is at the top layer's last move |
| 2 | `view_set {layer: 100}`, then `widget_click` of `One layer mode` by its ref | `view(c).one_layer` true; `preview(c).layers` [100, 100]; `One layer mode` checked; `Layers` = `100-100`: the mode shows the top layer of the range a person picked |
| 3 | `view_set {one_layer: false}` | reply `one_layer` false; `view(c).one_layer` false; `preview(c).layers` [1, 125]; `One layer mode` unchecked; `Layers` = `1-125` |
| 4 | `view_set {moves: 0}` | reply `moves` [0, n] with n `preview(c).moves[1]`; `preview(c).moves` [0, n]; `Moves` = `0` |
| 5 | `view_set {moves: n}`, then `view_set {layer: 60, moves: 0}`, then `view_set {belt_raw_gcode: false, moves: 0}` | the first refused with "past the top layer's last move", the second with "Give moves in a call without layer", the third with "Give moves in a call without belt_raw_gcode", which only its words tell from the refusal for a printer without a belt; `preview(c).layers` [1, 125] and `moves` [0, n]: a refused call changes neither |
| 6 | `view_set {layer: 60}`, then `windows(c)` | `preview(c).layers` [1, 60]; `moves[0]` is `moves[1] - 1`, and `Moves` shows `moves[0]`: a new top layer starts at its last move |
| 7 | `widget_click` of `Preview menu` by its ref | `items(c, "Preview menu")` is `Solid model while dragging`, `Shell only while dragging`, `Dim lower layers`, `G-code window`, each a `checkbox`, none disabled; `G-code window` checked; `Dim lower layers` and both dragging items unchecked |
| 8 | `widget_click` of `G-code window` by its ref | `view(c).gcode_window` false; the menu still open, `G-code window` unchecked |
| 9 | `widget_set_value {target: <G-code window's ref>, value: true}` | reply `checked` true; `view(c).gcode_window` true |
| 10 | `CLOSE`, then `widget_click` of `Canvas menu` by its ref | `items(c, "Preview menu")` None; `items(c, "Canvas menu")` is `CANVAS_MENU`, with `Overhangs`, `Outline`, `Wireframe`, `X-Ray`, `Focus mode` and `Labels` disabled and the rest not; `FIXED` holds |
| 11 | `widget_click` of `Overhangs` by its ref | refused with "is disabled"; `view(c).overhangs` false |
| 12 | `view_set {belt_raw_gcode: true}` | refused with "for a belt printer's G-code"; `view(c).belt_raw_gcode` None |
| 13 | `CLOSE` | `items(c, "Canvas menu")` None |
| 14 | `until()` `windows(c)` lists no notification window (`!!Ntfctn<n>`), for up to 30 s, then `app_notify {text: NOTICE, level: "warning"}` | reply `shown` NOTICE, `level` `warning`; `notices(c)` exactly `[{text: NOTICE, level: "warning"}]`; `windows(c)` has one window labelled `!!Ntfctn<n>` whose texts hold NOTICE, and its items hold `Close` (button) |
| 15 | `widget_click` of `Preview menu` by its ref | `items(c, "Preview menu")` as after 7; the centre of `Dim lower layers` lies inside the notification's window: the menu opens over the notification, which is the lowest of the stack once the others have gone |
| 16 | `widget_click` of `Dim lower layers` by its ref | not refused, so no window covers the item where the click lands; `preferences_get` gives `preview_dim_previous_layers` true; `Dim lower layers` checked |
| 17 | `widget_set_value {target: <Dim lower layers' ref>, value: false}` | reply `checked` false; `preview_dim_previous_layers` false |
| 18 | `widget_set_value {target: <Solid model while dragging's ref>, value: true}` | reply `checked` true: the call returns the state the item takes once its queued change has run; `preferences_get` gives `preview_reduced_detail_mode` `solid`; the item checked |
| 19 | `widget_set_value {target: <Solid model while dragging's ref>, value: false}`, then `CLOSE` | reply `checked` false; `preview_reduced_detail_mode` `off`; the item unchecked; `items(c, "Preview menu")` None |
| 20 | `widget_click {target: {imgui_name: "Close", window: "!!Ntfctn<n>"}}` | `notices(c)` `[]`, waited for with `until()` for up to 30 s |
| 21 | `app_notify {text: " "}`, then `app_notify {text: "\t\r\n"}` | both refused with "text is empty"; `notices(c)` `[]` |
| 22 | `view_set {one_layer: true}` with, in turn, `legend: {"No such feature": false}`, `layer_range: [1]` and `layer_z: 1000` | refused with "Unknown legend item", "layer_range must be [first, last]" and "is above the top layer"; after each, `view(c).one_layer` false and `preview(c).layers` [1, 60]: a call refused for one field changes none, though `one_layer` comes first among the changes |
| 23 | `app_notify {text: NOTICE, level: "warning"}`, then `app_notify {text: SPACED, level: "error"}`, then `widget_click {target: {imgui_name: "Close", window: <its window>}}` | the second reply `shown` NOTICE, `level` `warning`; before the click, `notices(c)` exactly `[{text: NOTICE, level: "warning"}]` and no `app_state.notifications` entry has the text SPACED: the open notification, whose text matches but for the spaces, keeps its level and `app_state` its first text, which the reply gives, and one `!!Ntfctn<n>` window's texts hold SPACED, the text shown last, which is the window the click names; then `notices(c)` `[]`, waited for with `until()` for up to 30 s |
| 24 | `view_set {moves: 4294967296}` | refused with "past the top layer's last move"; `preview(c).moves[0]` is `moves[1] - 1`, where step 6 left it: a count past an int's range is refused, not wrapped to 0 |
| 25 | `view_set {tab: "prepare"}`, `plate_add`, which selects the new plate, then `view_set {tab: "prepare", moves: 0}` and `view_set {tab: "prepare", one_layer: true}`, then `plate_select {plate: 0}` and `plate_delete {plate: 1}` | after `plate_add`, `app_state.plates` count 2, current 1; both refused with the code `no_layers`, and `preview(c)` None; at the end, `app_state.plates` count 1, current 0, `preview(c).layers` [1, 60], `preview(c).moves[0]` is `moves[1] - 1` and `view(c).one_layer` false: plate 0's toolpaths, which the Preview still holds, are left alone. `tab: "prepare"` keeps the Preview from loading plate 1, which would drop plate 0's toolpaths |

**Decides by:** Exits 1 when a check prints FAIL or on an uncaught exception. A listing is read after each step's call
returns: `widget_list` draws the canvas first, so it lists what the step left. Each refusal is asserted by its words,
and step 25's by their code.

**Not checked:**
- The items whose state the baseline does not fix: `X-Ray`, `Realistic View`, `Focus mode` and `Center of mass`, and
  `Zoom button` beyond matching the toolbar.
- That the move count after step 6 is layer 60's: `view_set` leaves the slider at the old top layer's last move until
  the canvas draws, and both counts satisfy `moves[0] = moves[1] - 1`; a cube's layers have about the same moves.
- One layer mode turned on with the whole range shown, which goes to a middle layer the slider remembers from the load.
- What the buttons do beyond their state: `Zoom to fit`'s camera, the controls in the section view's panel, where the
  cut lies, and the wheel, right click and middle click on the `Section view` icon (`test_slice_preview` and
  `test_set_view_camera` set the section and camera through `view_set`).
- `Shell only while dragging`, which changes the same preference as `Solid model while dragging` by the same code.
- A `widget_set_value` whose item never takes the state asked for, refused with "after a click", nor that such a
  call, refused, is left out of a recording: every item here takes the state asked for.
- The other refusals that come before `one_layer`: `time_mode: "silent"` on a print without a silent-mode estimate,
  which depends on the printer's estimates, and "Unknown view_type", which the schema's enum refuses first.
- That step 18's reply comes from a second read and not a wait: both pass it. Nor a dragging item clicked while other
  events wait in the app's queue, whose read waits for them: nothing here fills the queue.
- The toolbars' and menus' window names in a translated app: the test runs in English, where the shown titles and
  the names are the same.
- `Show raw G-code` and `Toolhead`, the items a belt and an IDEX printer add, and `belt_raw_gcode` set: they need those
  printers installed and sliced. `idex_toolhead` is read here through `app_state` only: the View menu's Show IDEX/IQEX
  Toolhead takes its check mark when the menu opens, so a listing of the closed menu can show an old one.
- The sliders dragged: `mouse_gesture` drives them, as before; here their values are read and `moves` is set.
- Dark mode, where the same items draw with other icons.
- Where the notification stack puts a notification above others: step 14 waits for the others to go, so the one it
  shows is the lowest.
- `app_notify`'s `info` and `error` levels: an info notification fades about 10 s after it shows, which only a wait
  could check, and an error one differs only in how it looks and where the stack puts it.

**Strength:** Strong. Every click is read back through `app_state` and a second listing, and every value the
baseline fixes is checked exactly. The moves counts are the slicer's and are held to properties.

## `test_recording`
`test_recording.py` · Python

**Tests:** `recording_start`, `recording_stop` and `recording_encode`: a recording made while the GUI is driven, its
report and its file; a recording a nested `replay_run` starts and never stops, which the replay's end closes;
overlays and the time limit; and encoding asked for at the start, run as a job by the stop, deleting or keeping the
`.mkv`. The recordings are read back from their files, and every encode is checked when the machine has an ffmpeg
with the encoder it needs.

**Starts from:** `start(c)`, the Generic Klipper Printer, compared with `{printer: KLIPPER, process: KLIPPER_STD,
filaments: [GENERIC_PLA]}`: nothing it records is a Bambu Lab printer's own, and its G-code check reads this printer's
layer marks. Then it reads back the baseline's window size, 1600 × 900 (`app_state.window.size`), since the click at
(300, 200) that must land on empty space is placed in it; the sidebar is on Global, the baseline's, so it shows the
process fields the first scenario sets. The recordings' sizes are measured from captures of the same run, so they
follow whatever size the window has. Recordings go to the test's output folder `OUT`, and ffmpeg is found from the
environment, not the data folder: the app keeps no folder or encoder setting there that a check reads.

**Leaves:** The Klipper printer with `0.20mm Standard @MyKlipper` and, as an unsaved change, the layer height 0.16
the first scenario set, which each scenario's `project_new` keeps and the next `start()` discards; the encode
scenario's empty project; no recording running. Not the window, whose placement the app stores only when it closes
itself, and the runner ends it. The last folder opened, the handy models' folder of the import. Nothing else in the
data folder: its recordings, replay and G-code are in `OUT`.

**Reads:** `recording()` gives `app_state.recording`, or none. `mkv(path)` reads a Matroska file the way the app
writes it: its codec id, its video's pixel width and height, its default frame duration, its number of blocks
(frames) and its duration. `mp4(path)` reads an MP4's first sample entry (`hvc1` for H.265, `avc1` for H.264) and
its movie header's duration. `fitted(w, h)` is the video size the app makes of a `w` × `h` capture: scaled down so
its longer side is at most 1920, then each side rounded down to even (`video_size()`). `capture(target)` is the
`width` and `height` `window_screenshot {target, include_image: false}` reports. `ffmpeg()` finds ffmpeg as the app
does: `ORCA_FFMPEG` when set, else `ffmpeg` on `PATH`, else on macOS `/opt/homebrew/bin`, `/usr/local/bin` and
`/opt/local/bin`; then it lists the encoders that ffmpeg has (`-hide_banner -encoders`). Every scenario starts with
`project_new {discard_changes: true}` in the Prepare view, checks that `recording()` is none and `plate_list` gives
one unnamed plate, current, and records into the test's output folder `OUT`.

**Without ffmpeg.** What `ffmpeg()` finds decides each encode. A direct `recording_encode` with the encoder runs its
checks; with ffmpeg but not the encoder it must be refused, saying ffmpeg has no `libx265` (or `libx264`) encoder;
with no ffmpeg it must be refused with the reason the app gives: ffmpeg was not found, or, with `ORCA_FFMPEG` set to
something that is not a file, that `ORCA_FFMPEG` names it. An encode asked for at the start is refused at the start
only when ffmpeg is missing; with ffmpeg but not the encoder, the start and stop succeed and the encode job ends
with the encoder's error. A refusal or an error is checked like any other result, and the file checks the encode
would have had are printed as `SKIP <check>: <why>`, never passed silently. The test's last line names what it could
encode: `encodes checked: h265 yes, h264 no (ffmpeg has no libx264)`. The test's checks gain `skip(name, why)` for
this, in a subclass of `Checks` the test holds; see **To settle**.

**Scenario: a recording while the GUI is driven**

`MAIN` is `fitted(capture("main"))`, read before step 1.

| # | Step | Checked after |
|---|---|---|
| 1 | `recording_start {save_path: OUT/session.mkv, overwrite: true, captions: true, pointer: true}` | reply `path` `OUT/session.mkv`, `target` `main`, `fps` 10, `captions` true, `pointer` true, `max_seconds` 3600, `width` and `height` `MAIN`; `recording()` has that `path` and `target` `main` |
| 2 | `project_import` of `OrcaCube_v2.drc` | reply `added` 1; `object_list` total 1; `app_state.selection` objects `[0]`, as an import selects what it adds |
| 3 | `mouse_gesture {action: "click", x: 300, y: 200}` | `app_state.selection` empty: a click on empty space deselects |
| 4 | `mouse_gesture {action: "click", at: {object: 0, spot: "top"}}` | `app_state.selection` objects `[0]` |
| 5 | `widget_set_value {target: {option: "layer_height"}, value: "0.16"}`, a field of the sidebar on Global | `settings_get` of the process gives `layer_height` `"0.16"` |
| 6 | `keyboard_press {target: {option: "initial_layer_print_height"}, keys: "ctrl+a", text: "0.24"}`, then `keys: "Return"` | the first reply is exactly `{sent: "ctrl+a", to: "TextInput", typed: "0.24"}`; once `app_wait {for: "idle"}` holds, `initial_layer_print_height` is still `"0.2"`: typed keys reach ImGui fields and key handlers, not a native text field |
| 7 | `action_run` Preferences, then `dialog_answer {dialog: {title: "Preferences"}, button: "close"}` | the first replied `blocked_by_dialog` with `Preferences`; its job ends without an error; `app_state.dialogs` `[]` |
| 8 | `plate_slice`, then `project_export {path: OUT/session.gcode, overwrite: true}` | plate 0's outcome `ok`; the G-code's config block holds `; layer_height = 0.16` and `; initial_layer_print_height = 0.2`, and its first two distinct `;Z:` values are 0.2 and 0.36: the value set shaped the layers printed, and the keys typed did not |
| 9 | `recording_stop {silent: true}` | reply `ended` `stopped`, `path` `OUT/session.mkv`, `frames` and `written` at least 5, `failed` 0, `seconds` above 1, `capture_ms` above 0, `width` and `height` `MAIN`, `size_bytes` the file's size; `recording()` none. `mkv()`: codec `V_MJPEG`, `MAIN`, default frame duration 100 ms, `written` blocks or one more (the last frame held to the end), duration within 0.1 s of `seconds` |
| 10 | `recording_encode {save_path: OUT/session.mp4, overwrite: true, keep_raw_video_file: true}` | with libx265: reply `path` `OUT/session.mp4`, `source` `OUT/session.mkv`, `codec` `h265`, `encoder` `libx265`, `raw_video_file_deleted` false, `size_bytes` the file's size; `mp4()`: `hvc1`, duration within 0.3 s of step 9's `seconds`; `OUT/session.mkv` is still there. Without: refused as above; no `OUT/session.mp4`, and `OUT/session.mkv` is still there |

**Scenario: a recording a replay starts**

`CANVAS` is `fitted(capture("canvas"))`, read before step 1 in the Prepare view.

| # | Step | Checked after |
|---|---|---|
| 1 | `replay_run` of a replay whose steps are `recording_start {target: "canvas", fps: 5, save_path: OUT/inner.mkv, overwrite: true}` (with the expects `/target` `canvas` and `/fps` 5), `view_set {camera: "iso"}` and a `mouse_gesture` drag from (400, 300) to (500, 340) | reply `passed` true, no `unfinished_recording`; `recording()` none: the recording ended with the replay |
| 2 | `recording_stop {silent: true}` | reply `ended` `run_ended`, `path` `OUT/inner.mkv`, `written` at least 1, `failed` 0, `width` and `height` `CANVAS`; `mkv()`: `CANVAS`, default frame duration 200 ms (5 fps), `written` blocks or one more |
| 3 | `recording_stop {silent: true}` | refused, `No recording is running`: an ended recording is reported once; `recording()` none |
| 4 | `recording_encode {overwrite: true, codec: "h264"}` | with libx264: reply `path` `OUT/inner.mp4`, `source` `OUT/inner.mkv` (the session's last finished recording), `encoder` `libx264`, `raw_video_file_deleted` true; `OUT/inner.mkv` is gone and `mp4()` gives `avc1`. Without: refused as above; no `OUT/inner.mp4`, and `OUT/inner.mkv` is still there |
| 5 | `recording_start {save_path: OUT/inner.mkv, overwrite: true}` | it starts: reply `captions` false and `pointer` false, by default; `recording()` has `OUT/inner.mkv`: the replay's end released the file |
| 6 | `recording_stop {silent: true}` | `ended` `stopped`; `recording()` none |

**Scenario: overlays and the time limit**

| # | Step | Checked after |
|---|---|---|
| 1 | `recording_start {save_path: OUT/plain.mkv, overwrite: true, pointer: true}` | reply `captions` false, `pointer` true; `recording()` has `OUT/plain.mkv` |
| 2 | `recording_stop {silent: true}` | `ended` `stopped`; `recording()` none |
| 3 | `recording_start {save_path: OUT/plain.mkv, overwrite: true, captions: true}` | reply `captions` true, `pointer` false; `recording()` has `OUT/plain.mkv` |
| 4 | `recording_stop {silent: true}` | `ended` `stopped`; `recording()` none |
| 5 | `recording_start {save_path: OUT/short.mkv, overwrite: true, max_seconds: 2}` | reply `max_seconds` 2; `recording()` has `OUT/short.mkv` |
| 6 | wait up to 30 s for `recording()` to be none | the recording ended on its own; a wait that runs out fails |
| 7 | `recording_stop {silent: true}` | reply `ended` `max_seconds` and `seconds` at least 2: the limit is what ended it, once it was reached; `mkv()`'s duration within 0.1 s of `seconds` |
| 8 | `recording_start {save_path: OUT/wrong.avi}` | refused, saying `save_path must end with .mkv`; `recording()` none; no `OUT/wrong.avi` |

The default limit of an hour is step 1 of the first scenario (`max_seconds` 3600).

**Scenario: an encode asked for at the start**

| # | Step | Checked after |
|---|---|---|
| 1 | `recording_start {save_path: OUT/encoded.mkv, overwrite: true, encode: true, encode_preset: "compatible", crf: 30}` | reply `encode` is `{codec: h264, crf: 30, speed: medium, profile: high, keep_raw_video_file: false}`; `recording()` has `OUT/encoded.mkv`. With no ffmpeg: refused, saying `Cannot encode: ` and the reason above, `recording()` none and no `OUT/encoded.mkv`; the rest of the scenario is printed as `SKIP` |
| 2 | `recording_stop {silent: true}` | reply `path` `OUT/encoded.mkv`, `ended` `stopped`, and an `encode`: either `status` `running` with a `job`, or the encode's own result or error when it finished first; `recording()` none |
| 3 | `app_wait {for: "job", job}` when step 2 gave a job; otherwise step 2's `encode` is the result checked | with libx264: the result has `path` `OUT/encoded.mp4`, `encoder` `libx264`, `raw_video_file_deleted` true; `OUT/encoded.mkv` is gone, `mp4()` gives `avc1` and a duration within 0.3 s of step 2's `seconds`. With ffmpeg but not libx264: the result is an error saying ffmpeg has no `libx264` encoder; `OUT/encoded.mkv` is still there and there is no `OUT/encoded.mp4` |
| 4 | `recording_start {save_path: OUT/kept.mkv, overwrite: true, encode: true, encode_preset: "compatible", keep_raw_video_file: true}` | reply `encode.keep_raw_video_file` true; `recording()` has `OUT/kept.mkv` |
| 5 | `recording_stop {silent: true}` | an `encode`, a job or a result as in step 2; `recording()` none |
| 6 | `app_wait {for: "job", job}` when step 5 gave a job; otherwise step 5's `encode` is the result checked | with libx264: `raw_video_file_deleted` false; `OUT/kept.mkv` and `OUT/kept.mp4` both there, `mp4()` `avc1`. With ffmpeg but not libx264: the same error; `OUT/kept.mkv` is still there and there is no `OUT/kept.mp4` |

**To settle in review:**
- How a missing ffmpeg shows in the sweep. The proposal: `Checks.skip(name, why)` prints `SKIP <name>: <why>` and
  counts it, and `run_sweep.py` adds the count of a passing test's `SKIP` lines to its result line (`passed, 9
  skipped`), so a sweep on a machine without ffmpeg says so without reading the log. The other choice is an
  environment variable that turns the encode `SKIP`s into failures on a machine that must have ffmpeg. Either is a
  change to the harness, not to the app. Until it is settled, `skip()` lives in the test's own subclass of `Checks`,
  and a skipped check is not counted among the checks.
- Typed keys leave a setting's field as it was (first scenario, step 6): `keyboard_press` sends key events to the
  field's `TextInput`, which a native text control does not take as typing; its description says typing reaches
  ImGui fields and key handlers and sends a widget's text field to `widget_set_value` (`Tools/GuiTools.cpp`, this
  branch's d64e10f4dd). The step stays as the recording's typed caption, and step 8 shows that the first layer kept
  its 0.2 mm while the layer height set by `widget_set_value` took effect.
- A recording's first frame is the size `window_screenshot` captures of the same target (`MAIN`, `CANVAS`): both
  capture the window, or the 3D view, in physical pixels; the recorder then fits the capture with `video_size()`.
- The file holds `written` blocks or one more (first scenario, step 9): closing the sink writes the last frame again
  at the end time when the recording ran past it.
- A recording that reached its limit is reported by the next `recording_stop` with `ended` `max_seconds` (overlays,
  step 7), as `recording_stop`'s description says; the reason is set when the timer ends it, before the stop.
- The stop's `encode` (encode, steps 2 and 5) is nearly always `running` with a job, with or without the encoder: the
  stop starts the encode with no reply budget. `McpCore` checks for a finished job before the budget, so an encode
  that ended first comes back as its result or error, and the test takes either.
- The `seconds` an encode reports and the MP4's duration: within 0.3 s of the recording's, as the encode keeps the
  frames' timing; the tolerance is a proposal.
- The Klipper printer's G-code holds the config block after the moves and marks each layer with `;Z:<z>` (first
  scenario, step 8); `GCode.cpp` writes the block before the moves and `; Z_HEIGHT: <z>` for a Bambu Lab printer
  only. Its own layer-change G-code writes the height as `;<z>` without `Z:`, so the `;Z:` lines are the app's marks
  alone. `0.20mm Standard @MyKlipper`'s first layer is 0.2 mm (`fdm_process_common` of the Custom vendor).

**Not checked:**
- The frames' pixels: the captions and the pointer are drawn into MJPEG frames that the sweep's Python cannot decode
  without an image library. Their drawing is unit-tested in `tests/slic3rutils/test_mcp_recording.cpp` ("the caption
  is centred at the bottom with its spans in their roles' colours", "the pointer's ring leaves what it circles
  uncovered").
- The exact number of frames and the capture time: they depend on the machine's speed, so `frames`, `written` and
  `capture_ms` have lower bounds, and the file is checked to agree with the report.
- How soon after its limit a recording ends (overlays, step 7): the recorder's timer ends it at its first tick past
  the limit, which a loaded machine delays, so `seconds` has a lower bound only and the wait for the end lasts up to
  30 s; a recording that ran on past its limit but ended within those 30 s would pass.
- The person's forms: the Start Recording dialog, which `test_speed_dial`'s setup drives to point its folder at its
  output folder, and the Stop Recording action, which no test runs as an action.
- What `speed`, `profile` and `crf` do to the MP4: the ffmpeg command lines are unit-tested ("the ffmpeg command takes
  the speed and profile, and main10 encodes 10 bits").
- `job_cancel` of an encode, a write error and the size limit: the sink's unit tests cover write errors.
- A recording ending when a script ends or the server is turned off: only a replay's end is tested.

**Strength:** Strong — each recording's report is checked against its file, and each encode against its MP4, where an
ffmpeg with the encoder is present; frame counts and capture times have lower bounds, and the frames' pixels are left
to the unit tests.

## `test_call_forms`
`test_call_forms.py` · Python

**Tests:** The forms a call takes. Names and value shapes agents send in place of the schema's (a lone path for
`paths`, `object` and a string index for `objects`, `action` and an action's short name for `id`, a camera direction
as `view_set`'s `canvas`, `key` for `keys`, `plate` as a string, legend rows in another case or with `_`, a gizmo by
its toolbar title in any case, `app_wait` with no condition, `project_export` without `format`), each shown by what
the call did; `settings_list` leaving meta out of a whole listing. And a call with exactly an action's arguments
doing what a person's pick does: `calibration_generate_test {test}` asking in the test's dialog where `silent` asks
nothing, View: Top turning the camera of the view shown, Deselect All closing the open gizmo too, Go to layer
through `action_run`, and `plate_slice {preview: true}`.

**Starts from:** `start(c)`, the Generic Klipper Printer, compared with `{printer: KLIPPER, process: KLIPPER_STD,
filaments: [GENERIC_PLA]}`: no form it checks is a Bambu Lab printer's own. It sets no other stored setting: no step
clicks the canvas at a pixel, reads a field's text or captures a picture, and the Preview's legend rows it reads are
listed whatever view type the Preview last showed, which the app keeps in the data folder.

**Leaves:** The Klipper printer with `0.20mm Standard @MyKlipper` and its filament unmodified, since the shown-view
scenario's opening `project_new` discards what the silent calibration changed. That scenario's project, its 20 mm cube
sliced and shown in the Preview, and the auto-answer rule for the restore prompt, which the next `start()` replaces
and clears. The last folder opened, the handy models' folder of the imports. It saves no project; the G-code and STL
it exports are in `OUT`.

**Reads:** `objects()` gives each object from `object_list` as its name, plate, first instance's `offset` and
`bbox`. `selection()` gives `app_state.selection` as `{objects, parts}`, or empty. `camera()` gives
`app_state.camera`'s `elevation`, `azimuth`, `look_at` and `zoom`. `legend()` gives `plate_slice_stats {include:
["view"]}`'s `view.legend`. `modified()` gives the printer, process and filament presets `preset_list` marks
modified. `stl(path)` reads a binary STL's triangle count and size. Every scenario starts with `project_new
{discard_changes: true, preset_changes: "discard"}` in the Prepare view, an auto-answer rule for the restore prompt
(No) registered, and checks that `objects()` is `[]`, `app_state.dialogs` `[]` and `plate_list` one unnamed plate,
current. `CUBE` is `resources/handy_models/OrcaCube_v2.drc`; `OUT` is the test's output folder.

**Scenario: names and values agents send**

| # | Step | Checked after |
|---|---|---|
| 1 | `project_import {paths: CUBE}`, a lone path | reply `added` 1; `objects()` names `[OrcaCube_v2.drc]` |
| 2 | `project_import {paths: [CUBE]}` | names `[OrcaCube_v2.drc, OrcaCube_v2.drc]` |
| 3 | `object_select {objects: [0]}` | `selection()` objects `[0]` |
| 4 | `object_select {object: "1"}` | `selection()` objects `[1]` |
| 5 | `object_rename {name: "renamed"}` | reply `ran` `object_rename`; names `[OrcaCube_v2.drc, renamed]`: the selected object was renamed |
| 6 | `action_run {action: "view_top"}` | reply `ran` `orca_command:view_top:orca`; `camera()` elevation 90 to 0.1° |
| 7 | `view_set {canvas: "front"}` | reply `camera` `front`; `camera()` elevation 0 and azimuth -90, to 0.1° |
| 8 | `object_transform {object: 0, position: [100, 110, 0]}`, the same for object 1 | both `offset`s x 100 and y 110 to 0.01 mm: the two objects overlap |
| 9 | `object_select {objects: [0]}`, then `keyboard_press {key: "Escape", target: {name: "OrcaSceneCanvas"}}` | `selection()` objects `[0]` after the select, then empty: the key reached the 3D view as `keys` |
| 10 | `action_run` Preferences | reply `blocked_by_dialog`; `app_state.dialogs` `["Preferences"]` |
| 11 | a second client calls `app_wait {}`; this client waits (up to 30 s) until `replay_export`'s `left_out_running` is `[{tool: "app_wait"}]`, waits one second, reads `replay_export` and `app_state` again, then calls `dialog_answer {dialog: {title: "Preferences"}, button: "close"}` | a second after the wait was first seen unfinished, `left_out_running` is still `[{tool: "app_wait"}]` and `app_state.dialogs` still `["Preferences"]`: with no condition the wait does not return while a dialog is open. After the answer, the wait replies `satisfied` true with `waited_ms` at least 1000, `replay_export` has no `left_out_running`, and `app_state.dialogs` is `[]`. The two replies' order is not checked |
| 12 | `object_select {objects: [0]}`, then `widget_click {target: {gizmo: "Support Painting"}}` | `selection()` objects `[0]` after the select; reply `gizmo` `FdmSupports`, `active` true; `app_state.gizmo.name` `FdmSupports` |
| 13 | `widget_click {target: {gizmo: "support painting"}}` | reply `active` false; `app_state.gizmo` null |
| 14 | `object_arrange {plate: "0"}` | both objects on plate 0, their `bbox` footprints apart and inside plate 0's rectangle (`origin` and `size` from `plate_list`) |
| 15 | `plate_slice {plate: "0"}` | reply `plates` is one plate, its `index` 0 and `outcome` `ok`; `plate_list` gives plate 0 `sliced` true |
| 16 | `view_set {tab: "preview", legend: {sparse_infill: false, Travel: false, "Prime tower": false, Pauses: false}}` | reply `legend` exactly `{"Sparse infill": false, "travel": false}`: rows this print lacks are left out, not refused; `legend()` gives `features["Sparse infill"]` false and `options["travel"]` false |
| 17 | `view_set {legend: {"Sparse infill": true, travel: true}}` | `legend()` gives both true |
| 18 | `view_set {tab: "prepare"}`, then `project_export {path: OUT/forms.gcode, overwrite: true}` | `app_state.tab` `prepare`; reply `export` `ok`; the file starts with `; HEADER_BLOCK_START`: the format came from the path |
| 19 | `project_export {path: OUT/forms.stl, overwrite: true}` | reply `objects` lists objects 0 and 1, by their `index`, and `bytes` is the file's size; `stl()`: its triangle count is the sum of the two objects' parts' `triangles` from `object_list`, and its size 84 + 50 × that count |
| 20 | `settings_list {type: "process", limit: 5}` | 5 items, each with a `value` and none with `meta` |
| 21 | `settings_get {type: "process", keys: ["wall_loops"]}` | `items[0].meta.type` `int` |

**Scenario: a test's dialog, asked or silent**

The start also checks that `app_state.project.name` is `Untitled` and `modified()` is empty.

| # | Step | Checked after |
|---|---|---|
| 1 | `calibration_generate_test {test: "temperature"}` | reply `status` `blocked_by_dialog`; `app_state.dialogs` `["Temperature calibration"]` |
| 2 | `dialog_answer {dialog: {title: "Temperature calibration"}, button: "cancel"}` | the step 1 job ends without an error; `app_state.dialogs` `[]`; `objects()` `[]`, `project.name` `Untitled`, `project.dirty` false and `modified()` empty: Cancel changes nothing |
| 3 | `calibration_generate_test {test: "temperature", silent: true, discard_changes: true, preset_changes: "discard"}` | reply `test` `temperature`, `names` `[temp_tower_block]`; `objects()` names `[temp_tower_block]`; `project.name` `Nozzle temperature test`; `app_state.dialogs` `[]`: silent asks nothing |

**Scenario: the shown view's camera and selection, and a slice shown in the Preview**

It starts with `CUBE` imported and sized to 20 mm (`object_transform {object: 0, size: [20, 20, 20]}`). The start
is checked: `objects()` is one object, on plate 0, `bbox.size` `[20, 20, 20]` to 0.01 mm.

| # | Step | Checked after |
|---|---|---|
| 1 | `view_set {tab: "prepare", camera: "front"}` | `app_state.tab` `prepare`; `camera()` elevation 0 to 0.1° |
| 2 | `view_set {tab: "design", camera: "front"}` | reply `camera_state.elevation` 0 to 0.1°; `app_state.tab` `design`, `camera()` elevation 0 |
| 3 | `action_run {id: "view_top"}` | reply `ran` `orca_command:view_top:orca` and `camera_state.elevation` 90 to 0.1°; `app_state.tab` `design`, `camera()` elevation 90 |
| 4 | `view_set {tab: "prepare"}` | `app_state.tab` `prepare`; `camera()` elevation 0: View: Top turned the Design tab's camera, the view shown, and not the Prepare view's |
| 5 | `object_select {objects: [0]}`, then `widget_click {target: {gizmo: "Support Painting"}}` | `selection()` objects `[0]`; `app_state.gizmo.name` `FdmSupports` |
| 6 | `action_run {id: "deselect_all"}` | reply `ran` `orca_command:deselect_all:orca`, `empty` true, `canvas` `3d`; `selection()` empty and `app_state.gizmo` null: Deselect All closes the open gizmo too |
| 7 | `plate_slice {preview: true}` | reply `status` `done`, plate 0's outcome `ok`; `app_state.tab` `preview`; `plate_list` gives plate 0 `sliced` true |
| 8 | `action_run {id: "go_to_layer", args: {percent: 50}}` | `plate_slice_stats {include: ["view"]}` gives `view.layer_count` 100 and `view.layers` `[1, 51]`: the top of the shown range moves to layer round(0.5 × 99) + 1 and its bottom stays |

**To settle in review:**
- Escape in the 3D view clears the selection (names, step 9): the canvas's key handling deselects all on Escape.
- Two clients' calls run at once (names, step 11): `app_wait` waits off the UI thread, so `dialog_answer` from
  another client goes through while it waits, as `test_web_ui`'s second client's calls do during a dialog's close.
  `app_wait` runs inline and makes no job, but it is journaled (`wait.journal`) from the moment `McpCore` admits it,
  so `replay_export` lists it under `left_out_running` until it replies (`Journal::to_replay()`); the Preferences
  action's call, which replied `blocked_by_dialog`, is kept in the replay and is not listed there. The journal is the
  app's, every client's calls in it, so the list is that one wait only while no call an earlier test made still runs:
  `start()` closes the dialogs such a call could wait on and waits for the jobs to end.
- An imported `.drc` keeps its extension in its object's name (names, step 1), while the temperature calibration
  loads `temp_tower_block` from a `.3mf`.
- The Design tab's camera is its own (shown view, step 4): `test_set_view_camera` finds the Design zoom apart from
  the Prepare view's, so View: Top there leaves the Prepare view's elevation at 0.
- A new project is named `Untitled` (dialog, start and step 2), the name the Plater gives a project without a file.
- The temperature dialog's Cancel ends its job without an error (dialog, step 2); the reply's fields are not fixed.
- Deselect All closes the open gizmo (shown view, step 6), as `object_select`'s description says of `none`, which the
  action's arguments are.
- The 20 mm object slices to 100 layers at `0.20mm Standard @MyKlipper`'s 0.2 mm first and other layers, and Go to
  layer 50 % shows layers 1 to 51 (shown view, step 8): `show_layer_percent()` takes the top to `lround(0.5 × 99) + 1`.
- The exported G-code's first line is `; HEADER_BLOCK_START` (names, step 18): the Klipper printer has no file start
  G-code and no BTT thumbnail, either of which would come first (`GCode.cpp`).

**Not checked:**
- The normaliser's rules on their own (aliases, value forms, enum moves, the window pairs): unit tests in
  `tests/automation/test_mcp_protocol.cpp`. This test shows only that the forms work on the real schemas.
- Go to tab through `action_run`: `test_speed_dial` checks its effect and its journal step. The Slice and Preview
  action's effect, and Deselect All's clearing of the selection alone, are read by no test through the actions;
  `test_slice_preview` reads its slices made through `plate_slice`. Speed Dial picks of View: Top, Deselect All and
  Go to layer: `test_person_forms`.
- The silent calibration's parameters and preset changes: `test_presets`' calibration scenarios. A calibration
  dialog's OK: `test_speed_dial`'s `calib_retraction`.
- That a legend row a print lacks is never shown: no print here has a prime tower or a pause, so the reply's lack of
  `Prime tower` and `Pauses` has no control. An unknown row's refusal is `test_slice_preview`'s (a legend row clicked, step 11).
- Deselect All while the Design tab or the assemble view is shown.
- The G-code's content beyond its first line: names, step 18, checks only which format the path chose.

**Strength:** Strong — each form is shown by what the call did to the project, the view or the reply, not by the call
going through.

## `test_search_popups`
`test_search_popups.py` · Python

**Tests:** The two search popups of the sidebar, driven with the generic GUI tools as a person uses them: the settings
search, which the process preset's search icon opens in place of its preset row, and the object list's search, which
opens when its field takes the focus. On Windows each closes itself as it opens unless the system pointer is over the
field or the panel it opened from (`SearchDialog::Dismiss()`, `SearchObjectDialog::Dismiss()`), so a click must leave
its pointer there until what the click queued has run (mcp-server.md, GUI automation). The test checks that
`widget_click` opens each and it stays open, that `widget_list` lists it and its field, the sidebar's field named by
its hint, that a screenshot of the main window shows it, that `widget_set_value` types into its field while it stays
open and changes what it shows, and that `keyboard_press` Escape sent to the popup closes it and puts the sidebar back
as it was. The system pointer is parked away from the sidebar first, so a Windows run tests the click's own pointer
and not the real one.

**Starts from:** `start(c)`, compared with `{printer: KLIPPER, process: KLIPPER_STD, filaments: [GENERIC_PLA]}`;
`start()` leaves the sidebar on Global, the Prepare view and the main window 1600 × 900. Then, as `test_speed_dial_open`
does, `window_set {position}` places the main window at the top left of the primary display's work area (`x` and `y` of
the primary one in `app_state.displays`), and `park_pointer()` moves the system pointer to (0, 0) and reads it back
there; (0, 0) is then the window's top bar or outside it, never the sidebar. On a native Wayland display, which takes
no position and where an app neither moves nor reads the pointer, both are left out and print SKIP; every other check
still runs, since the popups close there by the focus (`focus_left_popup()`), not by the pointer. The test runs
exclusive in the sweep, since it moves the pointer.

**Leaves:** The second scenario's project, its two objects from the Orca Cube handy model, and the sidebar on Objects,
which the next `start()` replaces and resets. The settings search's field keeps its last text, hidden, until the
search next opens and clears it. The main window at the top left of the primary display's work area, which
`start()` does not move back, and the system pointer at (0, 0). Nothing in the data folder.

**Reads:** `popups()` gives the popups `widget_list {target: "popup"}` lists, its nodes of kind `popup` (the walk also
lists what each holds), each as its class and its `@x,y wxh` box. `node(text, kind)` gives the one shown node of
`widget_list {target: "main", query: text}` whose kind and label are those, as its ref, value, flags and box, or none;
`combo()` the one `TabPresetComboBox`; `canvas()` the `OrcaSceneCanvas`. `shot(name)` writes `window_screenshot {target:
"main", include_image: false, save_path: OUT/<name>.png}` and decodes it (8-bit RGB or RGBA, rows defiltered).
`box(a, b)` is the bounding box of the pixels that differ between two such pictures within `CROP`, or none. `CROP` is
the columns left of the 3D view's left edge or of the open popup's right edge, whichever is further right (the popup's
screen box less the window's `x`, which overshoots by the window's border): the sidebar and the popup, apart from
the 3D view, where notifications and the arranged objects of the tests before may still change. Boxes from
`widget_list` are in the app's units and pictures in pixels: each box is multiplied by `SCALE`, the first picture's
width over the main window's `width` in `window_list`, rounded to a quarter: 1 on Windows, where wx's units are the
screen's pixels, and the display's scale on macOS and GTK, where they are logical. `FIELD_S` is the settings search's field and
`FIELD_O` the object search's: on Windows and macOS the sidebar's field, `{label: "Search in preset"}` and `{label:
"Search plate, object and part."}`, named by their hints; on Linux, where GTK puts the field inside the popup, the ref
of the one `TextInput` `widget_list {target: "popup"}` lists. Waits are `until()` with 30 s.

**Scenario: the settings search**

| # | Step | Checked after |
|---|---|---|
| 1 | the start | `node("Search in preset", "button")` is listed; `node("Search in preset", "text")` is not; `combo()` reads `0.20mm Standard @MyKlipper`, its box `ROW`; `popups()` `[]`; `shot("closed")` |
| 2 | `widget_click {target: {label: "Search in preset"}}` | reply `{clicked: "Search in preset"}`; within 30 s `popups()` lists a popup; then `app_wait {for: idle}`, and `popups()` is one node of class `SearchDialog`: it stays open past what the click queued; no `combo()` and no `Search in preset` button listed; on Windows and macOS `node("Search in preset", "text")` is listed with no value and its top within `ROW`'s height of `ROW`'s top: the field takes the preset row; on Linux the popup lists one `TextInput`, with no value |
| 3 | `shot("open")` | `box(closed, open)` is at least the popup's width and height (each times `SCALE`, less 2 px, and cut at the picture's edges, the popup's screen box less the window's `x` and `y`), and its top no higher than `ROW`'s top less 2 px: the popup is drawn, and nothing above the row changed |
| 4 | `widget_set_value {target: FIELD_S, value: "brim", submit: false}` | reply `value` `brim`; `FIELD_S` reads `brim`; `popups()` still the one `SearchDialog`; `box(open, shot("typed"))` is not none and lies inside step 3's box, or starts at most 2 px above it where the field's focus border is painted after step 3's picture: the list in the popup changed |
| 5 | `keyboard_press {target: {class: "SearchDialog"}, keys: "Escape"}` | reply `to` `SearchDialog`; within 30 s `popups()` `[]`; the `Search in preset` button and `combo()`, reading `0.20mm Standard @MyKlipper`, are listed again, and no `Search in preset` field; `box(closed, shot("after"))` is none or lies within `ROW`'s band, its top to its bottom: where the popup was is as before, and the row may differ by the focus the popup gives the search icon and by the delete button (see **Not checked**); `app_state.presets.process` `0.20mm Standard @MyKlipper`, `preset_list` marks no process preset modified, and `app_state.dialogs` `[]` |

**Scenario: the object list's search**

It starts where the first ends, with any popup `popups()` lists closed by `keyboard_press Escape` sent to it, so a
first scenario that broke off with its popup open does not fail this one too; then `object_add_handy_model {model:
"orca_cube"}`, the jobs `app_state.jobs` lists running waited out, and the sidebar's switch on Objects
(`widget_set_value {target: {class: "SwitchButton", label: "Process"}, value: true}`, then `app_wait {for: idle}`).
The start is checked: `objects()` is `([(0, "OrcaCube_v2.drc"), (0, "OrcaPlug_v2.drc")], [])`.

| # | Step | Checked after |
|---|---|---|
| 6 | the start | `node("Search plate, object and part.", "text")` is listed, enabled and with no value, its box `BAR`; `popups()` `[]`; `shot("closed_o")` |
| 7 | `widget_click {target: {label: "Search plate, object and part."}}` | reply `{clicked: "Search plate, object and part."}`; within 30 s `popups()` lists a popup; then `app_wait {for: idle}`, and `popups()` is one node of class `SearchObjectDialog`; on Linux the sidebar's field reads `[disabled]`, as the search disables it while its own field is open, and the popup lists one `TextInput`, with no value |
| 8 | `shot("open_o")` | `box(closed_o, open_o)` is at least the popup's width and height, each times `SCALE` less 2 px and cut at the picture's edges as in step 3, and its top no higher than `BAR`'s top less 2 px |
| 9 | `widget_set_value {target: FIELD_O, value: "plug", submit: false}` | reply `value` `plug`; `FIELD_O` reads `plug`; `popups()` still the one `SearchObjectDialog`; `box(open_o, shot("typed_o"))` is not none and lies inside step 8's box, or starts at most 2 px above it as in step 4: the list lost the cube's row |
| 10 | `keyboard_press {target: {class: "SearchObjectDialog"}, keys: "Escape"}` | reply `to` `SearchObjectDialog`; within 30 s `popups()` `[]`; `node("Search plate, object and part.", "text")` is listed, enabled and with no value, as the search empties it on closing; `objects()` as at the start; `app_state.dialogs` `[]` |

**To settle in review:**
- The Linux and macOS runs. The test was run on Windows only. On Linux the field is looked up inside the popup, as the
  GTK branches of `Search.cpp` build it, and the sweep's CI run on Linux is the first run of that branch; there step
  10's empty sidebar field holds whether or not the search empties it, as `plug` went into the popup's field. In the
  first Linux run, on a 1600 × 900 screen, the object search's popup ran 22 px past the screen's bottom edge, which is
  why steps 3 and 8 cut the popup's box at the picture's edges.
- Moving the pointer during a sweep on a desktop, as `test_speed_dial_open` does: exclusive in the sweep, but a person
  using the machine sees the pointer jump.
- A Windows run's other windows: once the click's pointer goes, the system's, at (0, 0), is the one a popup judges by,
  so a toast or another window taking the activation during steps 3 to 5 or 8 to 9 closes the popup, as it would a
  person's with the mouse off the sidebar. Exclusive narrows this but does not remove it.
- The picture checks and the field's place. Measured on Windows at 100 % scale: opening the settings search changes a
  box of 382 × 432 px, the popup's 382 × 402 and the row above it, and 23 % of the pixels inside the popup; typing
  `brim` changes pixels only inside that box; after Escape the picture equals the one before the click outside the
  preset row, where main shows the delete button. The field's
  top and the preset row's are both 368. The test checks the box's extent and where the changes lie, not how many
  pixels change.

**Not checked:**
- A person's Escape on Windows and macOS: their key goes to the field, which is outside the popup there, and does not
  close it (`close_on_escape()` in `Search.cpp` is reached only where GTK puts the field inside the popup). The test
  sends Escape to the popup, which its own handler closes on every platform.
- The search's results: the popups draw their rows themselves and `widget_list` lists none, so a result is neither
  read nor picked. Typing is checked by the field's value and by the popup's picture changing.
- Closing a popup by a click outside it, and the object list's filtering by the text typed.
- The settings search of the printer and filament settings, which opens from the same code in their own windows.
- The preset row's delete button: whether the search's closing shows it is another change's to test. On main the
  closing shows it for a system preset, so step 5 compares the picture outside the preset row only.
- The pointer during the clicks: the test does not read whether a click moved the system pointer.
- A Windows run with the system pointer over the sidebar: there a popup stays open without the click's own pointer.

**Strength:** Partial — opening, listing, typing and closing are checked exactly, and the Windows run catches a click
that leaves no pointer behind, but the popups' pictures are checked by where they change, and their results not at all.
