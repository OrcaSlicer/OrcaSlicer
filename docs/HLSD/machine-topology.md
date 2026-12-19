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
| `material_units`, `lane_count` | `material_units[]`, `lane_count` | AMS unit, Box Turtle, and their slots or lanes |
| the external spool of each tool | `vir_slot`, `ams_id` 255 minus the tool | external spool |
| `MaterialUnit::feeds` | `feeds`, the tools a whole unit reaches | |
| `MaterialUnit::lane_feeds` | `lane_feeds`, the tool each lane reaches | |
| `ReportedCapabilities::takes_filament_mapping` | the printer accepts `filament_mapping` at print start | |
| `master_tool` | | master extruder |

OPCP keeps nozzles out of its topology, because they get swapped. `nozzles` here lists the nozzles the profile
expects, one entry per physical nozzle, which offline slicing needs; the live report of mounted nozzles has the same
one-entry-per-nozzle shape. Every tool has exactly one external spool, so the topology has no field for it, and
`material_units` lists only real units.

## What it holds

| Part | Meaning |
| --- | --- |
| `tools` | One per independent head. `bowden` marks a Bowden drive, which the grouping prefers for support filaments. |
| `tools[].nozzle_positions` | How many nozzles the tool can hold. More than one is a nozzle rack. |
| `nozzles` | One per physical nozzle: the tool it is on, its diameter and flow type. |
| `material_units` | Each unit's lane count and the tools it reaches: `feeds` for the whole unit (several behind a switch), or `lane_feeds` per lane for a unit whose lanes go to different tools. |
| `master_tool` | The tool the grouping prefers when the cost is equal, and where TPU goes. |

Four questions are answered from these parts:

- `has_nozzle_rack()`: a tool holds more than one nozzle.
- `lanes_pick_tools()`: a unit lists the tool of each lane, on a printer with more than one tool.
- `own_lanes(tool)`: the lanes that feed that tool alone.
- `lanes_reaching(tool)`: the lanes that can feed the tool, its own and those behind a switch.

## Where each part comes from

| Part | Source |
| --- | --- |
| Tool count | `nozzle_diameter` (one entry per tool) |
| `tools[].bowden` | `extruder_type` |
| `tools[].nozzle_positions` | `extruder_max_nozzle_count`. A missing entry, nil, or a value below 1 counts as one. |
| `nozzles` | One per position, each with the tool's `nozzle_diameter` and `nozzle_volume_type`. |
| `material_units` | The agent's report when there is one. Otherwise the printer setting `lane_feeds`, when it lists a toolhead (1-based) for each lane on a printer with two or more tools and no single extruder multi-material, as one unit with `lane_feeds`: `1,1,2,3,4` is `{lane_count 5, feeds {0,1,2,3}, lane_feeds {0,0,1,2,3}}`. Otherwise `extruder_ams_count`, as `lanes#units` per tool, each unit feeding its tool; the project setting `has_filament_switcher` puts every unit behind the switch on two or more tools. |
| `master_tool` | `master_extruder_id` (1-based in the setting) |

The agent's report, `ReportedCapabilities`, is set on the print with `Print::set_reported_capabilities()` before
`apply()`. It is kept in memory only and never saved with a project, so a saved project sliced offline, or from the
command line, is described from its settings alone. Bambu's device sync keeps filling `extruder_ams_count`, which
`describe_topology()` turns into the same units. In the same way a Moonraker agent reports AFC's lanes as one unit
(`IPrinterAgent::material_units()`), and the GUI writes them to the printer setting `lane_feeds`, after asking when it
already holds another list, so the project slices the same offline.

## Who reads `filament_map`

`filament_map` is the plan: which tool prints each filament. `filament_map_assigns_tools()` says whether it holds,
whoever filled it in: the slicer's grouping, the user, or the printer through its agent. It does on a printer family
whose slicer groups filaments onto its nozzles (Bambu today, `is_BBL_printer()`), on one tool with a nozzle rack,
on any printer whose agent reports `takes_filament_mapping`, and on a printer whose lanes pick its tools
(`lanes_pick_tools()`), such as one with a `lane_feeds` setting. Where it does not, filament n prints on tool n.

`lane_feeds` describes a toolchanger fed by a filament changer such as AFC, where G-code `T<n>` loads lane n+1 and
each lane reaches one fixed tool. No map is sent to such a printer: its wiring carries the plan out, so the plan
has to equal the wiring. `Print::apply()` therefore sets `filament_map` from `lane_feeds` for the filaments that have
a lane, and the manual map mode, whatever mode the plate asks for (`apply_lane_feeds()`). The GUI's full config does
the same before it picks the per-extruder values of each filament. The setting is saved with the printer and the
project, so the GUI, the command line and an offline slice agree.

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
filament n otherwise. `Print::filament_nozzle()` gives that diameter with the flow type of the first nozzle on the
tool, from the topology. It returns no nozzle index, because which rack position holds the nozzle is decided by the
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

## Flushing per toolhead

`Print::flushes_per_toolhead()` says whether a toolhead changes between filaments of its own. It does on a printer
with several toolheads that takes a filament mapping or whose lanes pick its tools, such as a toolchanger whose
toolheads are fed from several lanes. Then:

- the filament ordering uses the real flush volumes, whatever the tower type, and orders each toolhead's filaments
  on their own (`reorder_filaments_for_multi_nozzle_extruder`), on the static path;
- the change G-code gets the toolhead's flush volume in `flush_length` when the toolhead held another filament.
  `GCode::set_extruder()` already computes it per extruder from `filament_map`, so it follows the map;
- the first use of a toolhead gets the largest flush volume from the other filaments `filament_map` puts on it,
  because which of them it holds from before the print is unknown; firmware that tracks the loaded filament can
  ignore it;
- ooze prevention is skipped for a change that stays on one toolhead, and filaments on one toolhead share its heater;
- the Type2 tower only primes, as it does for every toolchanger;
- with cyclic tool ordering, `toolchange_cyclic_reduce_purge` keeps only the order of the toolheads cyclic, and each
  toolhead starts a layer with the filament it holds.

## For printer agents

- Report the units, their lane counts and where each lane goes, in OPCP's shape, with `takes_filament_mapping` when
  the printer accepts a mapping at print start. Set it with `Print::set_reported_capabilities()`. A change
  invalidates the grouping as a change of loaded filaments does, and a change in whether `filament_map` assigns the
  tools slices the objects again, because it changes which nozzle prints each filament.
- Deliver `filament_map` to the printer when the print is sent. The G-code names filaments, not tools.
- A printer whose lane wiring carries the plan out, such as one with AFC, reports its units through
  `IPrinterAgent::material_units()` instead, and the GUI saves them as `lane_feeds` (see Where each part comes from).
- Mounted nozzles and loaded filaments are live state beside the topology (`extruder_nozzle_stats`,
  `Print::set_extruder_filament_info()`).

## For machine traits

In the topology, the grouping and the readers of `filament_map`, the vendor is an input in two places only: the
`vendor_groups_filaments` input of `filament_map_assigns_tools()`, and `Print::is_dynamic_group_reorder()`. The
Bambu G-code dialect keeps its own vendor checks. A machine-traits object that knows whether a printer family groups
filaments onto its nozzles passes that trait in, and can hold the topology itself. `flushes_per_toolhead()` sits
beside the tower's own answer to whether it purges, which stays per tower type.

## What stays outside it

The topology holds what the printer is, not what a print does with it or how long it takes:

- The plan: `filament_map`, `filament_volume_map`, `filament_nozzle_map` and `filament_map_mode`.
- What the printer reports it has mounted and loaded: the rack nozzles (`extruder_nozzle_stats`) and the loaded
  filaments (`Print::get_extruder_filament_info()`).
- Per filament limits: `filament_printable`, the unprintable areas of each tool and the flush matrices.
- Timings: `machine_load_filament_time` and `machine_unload_filament_time`.

## Limits

- Apart from `lane_feeds`, which records one unit whose lanes each reach one tool, no setting records the lane count
  of another vendor's filament changer, so without an agent's report or that setting its tool has no unit, only the
  external spool.
- `lane_feeds` fixes the tool of each filament, so the automatic map modes do not apply to such a printer, and a
  filament past the listed lanes cannot print (`Print::validate()` stops on it).
- The H2C's reported rack inventory (`extruder_nozzle_stats`) replaces the topology's nozzles when the grouping
  builds its nozzle list. It has the same one-entry-per-nozzle shape, so it can sit beside them as live state.
- The settings hold one nozzle diameter and flow type per tool, so every nozzle on a rack gets the tool's.
- Every nozzle on a tool prints the filament the tool holds. A rack whose nozzles keep their own filament, such as
  the H3C's, is described as one tool, so its capacity is per tool.
- `filament_printable` has one bit per extruder. A value with no bit past the second, such as the default 3, leaves
  every extruder past the second printable.
- The per-layer regroup (`is_dynamic_group_reorder()`) is written for two extruders, and only Bambu printers take
  it.
- A switch reaches every tool or none when it comes from `has_filament_switcher`; a reported unit can name any tools.
- Which filament a toolhead holds before the print is unknown, so its first use flushes the most it could need.
