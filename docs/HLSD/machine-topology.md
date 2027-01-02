# Machine topology — High Level Design

## Purpose and scope

The filament grouping decides which extruder, and on an extruder with a nozzle rack which nozzle, prints each
filament. To do that it needs the printer's multi-material hardware: how many extruders there are, which nozzles
each one carries, which filament changers feed them and which extruders each lane reaches.

`MachineTopology` (`src/libslic3r/MachineTopology.hpp`) holds those facts in one value, with no vendor in it.
`describe_topology()` builds it from the printer's extruder, nozzle and filament changer settings and from what a
printer agent reports. `Print::apply()` builds it on every call and keeps it (`Print::topology()`), and the slicing
reads it from there. When the hardware changes, `apply()` swaps in a new topology whole, so a slice still running keeps
the one it loaded.

The design follows one layering. Printer agents bring the printer's capabilities and live state in, and carry the
plan out in the printer's own language: an OPCP agent tells the printer the filament mapping, another agent may
rewrite G-code. Slicing works only from the capabilities (the topology and a few printer traits) and produces the
plan, `filament_map`. Remapping filaments in the firmware is the agent's concern, not the slicer's.

## Terms

The names follow the topology of OPCP (the OrcaSlicer/OPCP specification, chapters 04 and 06), so that profiles,
vendor formats and printer agents convert into and out of one description.

| MachineTopology | OPCP | Orca's own word |
| --- | --- | --- |
| `tools` | `capabilities.topology.tools[]` (T0..Tn) | extruder, toolhead. Not the `T<n>` of G-code, which is a filament index in Orca. |
| `Tool::nozzle_positions` | what the tool can hold | nozzle rack size |
| `nozzles` | listed one by one in live status (`device.nozzle`, `hnow`), not in the topology | nozzle, hotend |
| `Nozzle::addr_id` | | nozzle position, dock; Bambu's `addr_id`, so dock N in the UI and position N in `lane_feeds` are `addr_id` N-1, and a hotend keeps it while it is on the toolhead |
| `Nozzle::installed` | | whether the position holds a hotend |
| `material_units`, `lane_count` | `material_units[]`, `lane_count` | AMS unit, Box Turtle, and their slots or lanes |
| the external spool of each tool | `vir_slot`, `ams_id` 255 minus the tool | external spool. On a tool whose nozzles have their own lanes, the nozzle at `addr_id` N has external slot 255 minus N. |
| `MaterialUnit::feeds` | `feeds`, the tools a whole unit reaches | |
| `MaterialUnit::lane_feeds` | `lane_feeds`, the tool each lane reaches | |
| `MaterialUnit::lane_nozzles` | | the nozzle each lane feeds; OPCP's `lane_feeds` stops at the tool |
| `ReportedCapabilities::takes_filament_mapping` | the printer accepts `filament_mapping` at print start | |
| `master_tool` | | master extruder |

OPCP keeps nozzles out of its topology, because they get swapped. `nozzles` here lists the nozzles the profile, the
project or the printer's report expects, one entry per physical position, which offline slicing needs; the live report
of mounted nozzles has the same one-entry-per-nozzle shape. Every tool has exactly one external spool, so the topology
has no field for it, and `material_units` lists only real units.

## What it holds

| Part | Meaning |
| --- | --- |
| `tools` | One per independent head. `bowden` marks a Bowden drive, which the grouping prefers for support filaments. |
| `tools[].nozzle_positions` | How many nozzles the tool can hold. More than one is a nozzle rack. |
| `nozzles` | One per nozzle position, tool by tool: its tool, `addr_id` (its position on the tool: an order number on a rack known only by counts, and a report's value is taken as given), `installed` (false when the position holds no hotend), diameter and flow type. |
| `material_units` | Each unit's lane count and the tools it reaches: `feeds` for the whole unit (several behind a switch), or `lane_feeds` per lane for a unit whose lanes go to different tools. `lane_nozzles` names the nozzle each lane feeds, for a rack whose lanes end at one hotend each, with -1 for a lane that reaches every nozzle of its tool. |
| `master_tool` | The tool the grouping prefers when the cost is equal, and where TPU goes. |

Six questions are answered from these parts:

- `has_nozzle_rack()`: a tool holds more than one nozzle.
- `lanes_pick_tools()`: a unit lists the tool of each lane, on a printer with more than one tool.
- `own_lanes(tool)`: the lanes that feed that tool alone.
- `lanes_reaching(tool)`: the lanes that can feed the tool, its own and those behind a switch.
- `lanes_feeding(tool, addr_id)`: the lanes that feed that nozzle alone.
- `feeds_each_nozzle(tool)`: whether every installed nozzle of the tool has a lane that feeds it, as on a rack with a lane per hotend, and not one shared path.

## Where each part comes from

| Part | Source |
| --- | --- |
| Tool count | `nozzle_diameter` (one entry per tool) |
| `tools[].bowden` | `extruder_type` |
| `tools[].nozzle_positions` | `extruder_max_nozzle_count`. A missing entry, nil, or a value below 1 counts as one. |
| `nozzles` | Each tool takes the first source that answers for it: the report; the project's per-slot rack keys (`extruder_nozzle_count`, `_volume_type`, `_diameter`, `_slot`) when `handle_hotend_as_extruder` is set and the lists agree and fit the tool's positions; the profile's `default_nozzle_volume_type` when it differs by position, on a printer with one toolhead that is Hybrid or has no counts; `extruder_nozzle_stats` when the tool has counts; the tool's own `nozzle_diameter` and `nozzle_volume_type` at every position. |
| `material_units` | The agent's report when there is one. Otherwise the printer setting `lane_feeds`, as one unit with `lane_feeds`, first in the list: `1,1,2,3,4` is `{lane_count 5, feeds {0,1,2,3}, lane_feeds {0,0,1,2,3}}`. It has one entry per lane, each a toolhead (1-based) or `toolhead:position` (both 1-based), and `1:1,1:2,1:3` is `{lane_count 3, feeds {0}, lane_feeds {0,0,0}, lane_nozzles {0,1,2}}`. Position P is `addr_id` P - 1 in `lane_nozzles`, so position 1 is `addr_id` 0; `lane_nozzles` holds -1 for an entry without a position and stays empty when no entry has one. `reads_lane_feeds()` says whether the list is read, which is when a tool holds more than one nozzle, or there are two or more tools and neither single extruder multi-material nor IDEX/IQEX mode (`is_imex`). An entry that is not a toolhead of the printer, not a position the toolhead has, or a position on a toolhead that holds one nozzle voids the whole list, and so do more than `MAXIMUM_EXTRUDER_NUMBER` entries. `Print::validate()` stops on a list that is read and void. Then `extruder_ams_count`, as `lanes#units` per tool, each unit feeding its tool and each count read as no more than `MAXIMUM_EXTRUDER_NUMBER`; the project setting `has_filament_switcher` puts each of these units behind the switch on two or more tools. On a one-tool rack with `handle_hotend_as_extruder`, these units feed the hotend `ams_nozzle_idx` names when that index is one of the tool's positions; otherwise they name no nozzle, which reads as reaching every nozzle of the tool. The index is taken as set, so it applies to every unit `extruder_ams_count` lists. |
| `master_tool` | `master_extruder_id` (1-based in the setting) |

The per-slot keys are project settings that Bambu Studio also reads. The rack sync writes them, and so does `PresetBundle::update_multi_nozzle_rack()` in mixed nozzle size mode with no sync (it builds a rack for the filaments' sizes, with no slot ids); both need `handle_hotend_as_extruder`. A position they do not name
holds no hotend. `extruder_nozzle_stats` holds counts per flow type and no positions,
as the H2C reports its rack, so its nozzles take their order as `addr_id`. A key that does not fit the printer, such as a
rack saved on an H3C and opened on an H2D, is ignored.

The agent's report, `ReportedCapabilities`, is set on the print with `Print::set_reported_capabilities()` before
`apply()`. It is kept in memory only and never saved with a project, so a saved project sliced offline, or from the
command line, is described from its settings alone. Bambu's device sync keeps filling `extruder_ams_count`, which
`describe_topology()` turns into the same units. In the same way a Moonraker agent reports AFC's lanes as one unit
(`IPrinterAgent::material_units()`), and the GUI writes them to the printer setting `lane_feeds`, after asking when it
already holds another list, so the project slices the same offline.

## Who reads `filament_map`

`filament_map` is the plan: which tool prints each filament. `filament_map_assigns_tools()` says whether it holds,
whoever filled it in: the slicer's grouping, the user, or the printer through its agent. It does on a printer family
whose slicer groups filaments onto its nozzles (`Machine::groups_filaments_onto_nozzles()`), on one tool with a nozzle rack,
on any printer whose agent reports `takes_filament_mapping`, and on a printer whose lanes pick its tools
(`lanes_pick_tools()`), such as one with a `lane_feeds` setting. Where it does not, filament n prints on tool n.

Two narrower questions build on it, for the GUI. `groups_filaments()` is true where the map assigns tools and `lane_feeds`
does not already fix them, so there is a choice to make. `shows_filament_map()` is true where the filament map dialog has a
page for that choice: two tools, or one tool with a nozzle rack (`is_one_tool_rack()`).

`lane_feeds` describes a toolchanger fed by a filament changer such as AFC, where G-code `T<n>` loads lane n+1 and
each lane reaches one fixed tool. No map is sent to such a printer: its wiring carries the plan out, so the plan
has to equal the wiring. `Print::apply()` therefore sets `filament_map` from the topology's `lane_feeds` unit for the
filaments that have a lane, and the manual map mode, whatever mode the plate asks for (`apply_lane_feeds()`). The
GUI's full config, which is also what a project saves, sets the same `filament_map` before it picks the per-extruder
values of each filament, and keeps the project's own map mode. The setting is saved with the printer and the project,
so the GUI, the command line and an offline slice agree.

`Print::filament_map_assigns_tools()` asks it for the print, and everything that needs the tool of a filament reads
it: the automatic grouping route, the printable check after grouping, the filament ordering by tool, bed exclusion
areas and their collision messages, the tool-count warning, and the nozzle lookup below. G-code keeps naming
filaments (`T<filament>`); the agent carries the map to the printer.
`Print::apply()` slices the objects again whenever the answer changes, whether the printer, its report or its
topology changed it, so a caller sets the printer's identity before `apply()`.
The GUI's bed exclusion checks and the calibration dialogs ask it for the selected printer's config, since a print
has the previous printer's settings until its next `apply()`. They pass the print's `takes_filament_mapping()`, which
only an agent's report sets, and read `lanes_pick_tools()` from the topology the config describes, so a change of
printer or of `lane_feeds` is seen at once.

The line widths use a filament's nozzle diameter from `nozzle_diameter_for_filament()` (`PrintConfig`), which reads
the filament's tool from `filament_map` when it is passed `filament_map_assigns_tools()`, and uses tool n for
filament n otherwise. `Print::filament_nozzle()` gives that diameter with the flow type of the first installed nozzle on the
tool, from the topology; a tool with no installed nozzle takes the flow type of its first nozzle. It returns no nozzle index, because which rack position holds the nozzle is decided by the
grouping and the live state. The line widths are set before the grouping runs, so where the map assigns the tools,
`get_physical_unprintable_filaments()` bars a filament from every tool with no nozzle of its diameter, next to the
limits from `filament_printable`. The grouping then moves a filament only between tools of the diameter it was sliced
with, and the map the grouping starts from decides that diameter. In the automatic modes a filament that the map
starts on a tool `filament_printable` bars starts on a tool it allows, one with the same diameter where there is one
(`starting_extruder_for_filament()`). Where the objects' positions bar every tool of that diameter, the diameter limit
is dropped if another tool remains, and the filament prints there with the line widths it was sliced with.

## Capacity: how many filaments a tool holds

The grouping prefers groupings within each tool's capacity. The topology holds the hardware; the rules that turn it
into a capacity are grouping policy and live in `FilamentGroupUtils`:

- `bambu_tool_capacities()`, for a printer that reports nothing: the lanes that feed the tool alone, or one for its
  external spool when there are none, and every filament on every tool while `has_filament_switcher` is on, with or
  without an AMS.
- `reported_tool_capacities()`, for a printer that reports its capabilities: the lanes that reach the tool plus its
  external spool, which OPCP lists on every tool.

Neither rule counts a toolhead's lanes that name two or more of its nozzles between them, such as the lanes of an H3C's
`lane_feeds`: each of those lanes holds the filament of its own nozzle, which `lanes_feeding()` answers for. A lane that
names no nozzle always counts, and so do a toolhead's lanes that all name the same nozzle.

Which hotends a filament can go on at all is narrower than the count. 2.85 mm filament prints only on a TPU285 hotend,
and a TPU285 hotend prints no other filament size (`filament_diameter_matches_nozzle_volume()` in `FilamentGroupUtils`).
On a printer whose extruder variant list offers TPU285, two places check it:

- `Print::validate()` covers the Auto modes and Manual. It checks each filament against the hotends the grouping would
  give it, with the grouping's own helpers:
  - the usable hotends: installed in `build_nozzle_list()` and, with multi nozzle diameter mode off, of the printer's
    nozzle diameter (`leave_out_other_sizes()` in `MultiNozzleUtils`). With the mode on, only those of the size chosen
    for the filament (`nozzle_diameter_matches_selection()` in `FilamentGroupUtils`).
  - in Manual mode, the flow type `grouping_filament_volume_map()` pins the filament to.

  It stops the slice only when the filament's size is what leaves it no hotend. A filament with no usable hotend of any
  size is left to the grouping to report.
- In Nozzle Manual mode the filament map dialog checks the map against the rack (`check_rack_map()` in
  `MultiNozzleUtils`), and its auto fit moves a filament to a hotend it can print on (`place_filaments_on_rack()`). Both
  get the size rule from `filament_unprintable_flow()` in `Print.hpp`, which lists, besides the flow types a filament
  has no settings for, the printer's flow types of the other filament size. A filament on a hotend of the other size
  is refused as one with no settings for that hotend. The grouping reads the same list
  (`Print::get_filament_unprintable_flow()`), so the steps of it that don't check the size themselves, such as
  `FilamentGroup::rebuild_unprintables()`, keep a filament off a hotend of the other size too. `Print::validate()`
  leaves Nozzle Manual out so that the plate stays sliceable and Slice can open the dialog to fix the map. The command
  line doesn't check a Nozzle Manual map against the rack.

## Flushing per toolhead

`Print::flushes_per_toolhead()` says whether a toolhead changes between filaments of its own. It does on a printer
with several toolheads that takes a filament mapping or whose lanes pick its tools, such as a toolchanger whose
toolheads are fed from several lanes. Then:

- the filament ordering uses the real flush volumes, whatever the tower type, and orders each toolhead's filaments
  on their own (`reorder_filaments_for_multi_nozzle_extruder`), on the static path;
- the change G-code gets the toolhead's flush volume in `flush_length` when the toolhead held another filament.
  `GCode::set_extruder()` already computes it per extruder from `filament_map`, so it follows the map;
- the first use of a toolhead gets the largest flush volume from the other filaments `filament_map` puts on it,
  because which of them it holds from before the print is unknown; mixed slots and slots past the `lane_feeds` list
  are never loaded and do not count, and firmware that tracks the loaded filament can ignore it;
- ooze prevention is skipped for a change that stays on one toolhead, and filaments on one toolhead share its heater;
- the Type2 tower only primes, as it does for every toolchanger;
- with cyclic tool ordering, `toolchange_cyclic_reduce_purge` keeps only the order of the toolheads cyclic, and each
  toolhead starts a layer with the filament it holds;
- the lane layout advice (`lane_layout_advice()`) says which lane to load each filament in to flush least, over the
  same lanes of `lane_feeds` that set `filament_map`.

## For printer agents

- Report the units, their lane counts and where each lane goes, in OPCP's shape, with `takes_filament_mapping` when
  the printer accepts a mapping at print start. For a rack, give the nozzle each lane feeds in `lane_nozzles`. Report
  the mounted nozzles in `ReportedCapabilities::nozzles`, in `addr_id` order from 0 on each tool, with `installed`
  false for an empty position; a tool the report leaves out is described from the settings. Set the report with
  `Print::set_reported_capabilities()`. A change invalidates the grouping as a change of loaded filaments does, and a
  change in whether `filament_map` assigns the tools slices the objects again, because it changes which nozzle prints
  each filament.
- Deliver `filament_map` to the printer when the print is sent. The G-code names filaments, not tools.
- Loaded filaments are live state beside the topology (`Print::set_extruder_filament_info()`). On a hotend rack,
  also report what each hotend can print from without a manual load, by hotend address
  (`Print::set_nozzle_loaded_filament_info()`): the slot feeding it, its lane, its external spool, and the trays of a
  unit bound to it alone, marked `own_place` on one hotend only. Auto For Match reads it, and a change invalidates the
  grouping. The H2C's counts-only inventory (`extruder_nozzle_stats`) is live state too, which the topology reads as
  an input.
- A printer whose lane wiring carries the plan out, such as one with AFC, reports its units through
  `IPrinterAgent::material_units()` instead, and the GUI saves them as `lane_feeds` (see Where each part comes from).

## For machine traits

In the topology, the grouping and the readers of `filament_map`, the vendor is an input in two places only: the
`groups_filaments_onto_nozzles` input of `filament_map_assigns_tools()`, which the `Machine` trait of that name
answers by printer family, and `Print::is_dynamic_group_reorder()`. The Bambu G-code dialect keeps its own vendor
checks. `flushes_per_toolhead()` sits beside the tower's own answer to
whether it purges, which stays per tower type.

## What stays outside it

The topology holds what the printer is, not what a print does with it or how long it takes:

- The plan: `filament_map`, `filament_volume_map`, `filament_nozzle_map` and `filament_map_mode`.
- What the printer reports it has loaded: the loaded filaments (`Print::get_extruder_filament_info()`) and which lane
  holds which filament. A rack's last reported layout is the one exception on the nozzle side: the per-slot keys save it
  with the project (the rack sync writes them, and mixed nozzle size mode writes a rack built for the filaments' sizes),
  so a saved project slices for the rack it was synced with.
- Per filament limits: `filament_printable`, the unprintable areas of each tool and the flush matrices.
- Timings: `machine_load_filament_time` and `machine_unload_filament_time`.

## Limits

- Apart from `lane_feeds`, which records one unit whose lanes each reach one tool or one nozzle, no setting records the
  lane count of another vendor's filament changer, so without an agent's report or that setting its tool has no unit,
  only the external spool.
- The H2C's rack inventory (`extruder_nozzle_stats`) has counts per flow type and no positions. Its nozzles all have the
  tool's diameter and take their order as `addr_id`.
- Without a report or per-slot keys, every nozzle on a tool gets the tool's diameter and flow type, apart from the
  profile's per-position flow types. The per-slot keys give a diameter per nozzle on any printer with
  `handle_hotend_as_extruder` whose keys fit it.
- A toolhead with a concrete flow type whose counts list other types has no nozzle, and the grouping stops with an
  error.
- On a one-toolhead Hybrid rack whose profile sets a flow type per position, the counts set in the nozzle count dialog
  are not read.
- The grouping's nozzle list (`build_nozzle_list()`) ends at each toolhead's last installed hotend, so empty positions
  after it are in the topology and not in the list.
- Nozzle Manual and by-object build their own nozzle list from the counts key and one diameter, sorted by flow type, so
  on a rack with positions their nozzle ids are not positions. The rack sync writes no counts on a one-tool rack, so on
  an H3C they see the seeded counts.
- A rack whose nozzles keep their own filament, such as the H3C's, is one tool with `lane_feeds` such as `1:1,1:2,...,1:9`:
  a lane for each nozzle, kept in `lane_nozzles`. The topology does not say which lane holds which filament, so the
  grouping does not keep a filament on the hotend its lane feeds, and the capacity is per tool.
- `lane_feeds` fixes the tool of each filament, so the automatic map modes do not apply to such a printer, and a
  filament past the listed lanes cannot print (`Print::validate()` stops on it).
- An IDEX or IQEX printer (`is_imex`) without a nozzle rack does not read `lane_feeds`. It describes several lanes on one
  head with a logical nozzle per lane and `physical_extruder_map`.
- The lane layout advice does not know which toolheads a filament may print on (`filament_printable`, the collision
  volumes of each toolhead). Where the advised layout breaks such a limit, slicing it stops with an error.
- With a Type 1 tower, the lane layout advice does not take off what the filament changes flush into support, infill
  or objects, so it counts more flushed filament than the G-code has.
- `filament_printable` has one bit per extruder. A value with no bit past the second, such as the default 3, leaves
  every extruder past the second printable.
- The per-layer regroup (`is_dynamic_group_reorder()`) is written for two extruders, and only Bambu printers take
  it.
- A switch reaches every tool or none when it comes from `has_filament_switcher`; a reported unit can name any tools.
- Which filament a toolhead holds before the print is unknown, so its first use flushes the most it could need.
