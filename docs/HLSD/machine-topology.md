# Machine topology — High Level Design

## Purpose and scope

The filament grouping decides which extruder, and on an extruder with a nozzle rack which nozzle, prints each
filament. To do that it needs the printer's multi-material hardware: how many extruders there are, which nozzles
each one carries, which filament changers feed them and which extruders each lane reaches.

`MachineTopology` (`src/libslic3r/MachineTopology.hpp`) holds those facts in one value, with no vendor in it.
`describe_topology()` builds it from about a dozen printer and project settings and from what a printer agent
reports. `Print::apply()` builds it once per slice and keeps it (`Print::topology()`), and the slicing reads it from
there. When the hardware changes, `apply()` swaps in a new topology whole, so a slice still running keeps the one it
loaded.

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
| `tools[].fed_nozzle` | On a tool whose nozzles keep their own filament, the nozzle its units and external spool feed. -1 otherwise. |
| `nozzles` | One per physical nozzle: the tool it is on, its diameter and flow type, and `own_path` when it keeps its own filament loaded while parked. |
| `material_units` | Each unit's lane count and the tools it reaches: `feeds` for the whole unit (several behind a switch), or `lane_feeds` per lane for a unit whose lanes go to different tools. |
| `master_tool` | The tool the grouping prefers when the cost is equal, and where TPU goes. |

Three questions are answered from these parts:

- `has_nozzle_rack()`: a tool holds more than one nozzle.
- `own_lanes(tool)`: the lanes that feed that tool alone.
- `lanes_reaching(tool)`: the lanes that can feed the tool, its own and those behind a switch.

## Where each part comes from

| Part | Source |
| --- | --- |
| Tool count | `nozzle_diameter` (one entry per tool) |
| `tools[].bowden` | `extruder_type` |
| `tools[].nozzle_positions` | `extruder_max_nozzle_count`. A missing entry, nil, or a value below 1 counts as one. |
| `nozzles` | One per position, each with the tool's `nozzle_diameter` and `nozzle_volume_type`. No setting marks `own_path` or `fed_nozzle` yet. |
| `material_units` | The agent's report when there is one. Otherwise `extruder_ams_count`, as `lanes#units` per tool, each unit feeding its tool; the project setting `has_filament_switcher` puts every unit behind the switch on two or more tools. |
| `master_tool` | `master_extruder_id` (1-based in the setting) |

The agent's report, `ReportedCapabilities`, is set on the print with `Print::set_reported_capabilities()` before
`apply()`. It is kept in memory only and never saved with a project, so a saved project sliced offline, or from the
command line, is described from its settings alone. Bambu's device sync keeps filling `extruder_ams_count`, which
`describe_topology()` turns into the same units.

## Who reads `filament_map`

`filament_map` is the plan: which tool prints each filament. `filament_map_assigns_tools()` says whether it holds,
whoever filled it in: the slicer's grouping, the user, or the printer through its agent. It does on a printer family
whose slicer groups filaments onto its nozzles (Bambu today, `is_BBL_printer()`), on one tool with a nozzle rack,
and on any printer whose agent reports `takes_filament_mapping`. Where it does not, filament n prints on tool n.

`Print::filament_map_assigns_tools()` asks it for the print, and everything that needs the tool of a filament reads
it: the automatic grouping route, the printable check after grouping, the filament ordering by tool, bed exclusion
areas and their collision messages, the tool-count warning, and the nozzle lookup below. G-code keeps naming
filaments (`T<filament>`); the agent carries the map to the printer.
`Print::apply()` slices the objects again whenever the answer changes, whether the printer, its report or its
topology changed it, so a caller sets the printer's identity before `apply()`.

The line widths take a filament's nozzle diameter from `nozzle_diameter_for_filament()` (`PrintConfig`), which reads
the filament's tool from `filament_map` when it is passed `filament_map_assigns_tools()`, and takes tool n for
filament n otherwise. `Print::filament_nozzle()` gives that diameter with the flow type of the first nozzle on the
tool, from the topology. It returns no nozzle index, because which rack position holds the nozzle is decided by the
grouping and the live state. The line widths are set before the grouping runs, so where the map assigns the tools,
`get_physical_unprintable_filaments()` bars a filament from every tool with no nozzle of its diameter, next to the
limits from `filament_printable`. The grouping then moves a filament only between tools of the diameter it was sliced
with, and the map the grouping starts from decides that diameter.

## Capacity: how many filaments a tool or nozzle holds

The grouping prefers groupings within each tool's capacity. The topology holds the hardware; the rules that turn it
into a capacity are grouping policy and live in `FilamentGroupUtils`:

- `bambu_tool_capacities()`, for a printer that reports nothing: the lanes that feed the tool alone, or one for its
  external spool when there are none, and every filament on every tool while `has_filament_switcher` is on, with or
  without an AMS.
- `reported_tool_capacities()`, for a printer that reports its capabilities: the lanes that reach the tool plus its
  external spool, which OPCP lists on every tool.
- `nozzle_capacities()`, for nozzles that keep their own filament: the fed nozzle holds the lanes that reach its tool
  plus the external spool, every other such nozzle one. The grouping context carries these as
  `per_nozzle_capacity`, and the engine reads them in place of the per-tool capacity.

## Flushing per toolhead

`Print::flushes_per_toolhead()` says whether a toolhead changes between filaments of its own. It does on a printer
with several toolheads that takes a filament mapping, such as a toolchanger whose toolheads are fed from several
lanes. Then:

- the filament ordering uses the real flush volumes, whatever the tower type, and orders each toolhead's filaments
  on their own (`reorder_filaments_for_multi_nozzle_extruder`), on the static path;
- the change G-code gets the toolhead's flush volume in `flush_length` when the toolhead held another filament.
  `GCode::set_extruder()` already computes it per extruder from `filament_map`, so it follows the map;
- ooze prevention is skipped for a change that stays on one toolhead, and filaments on one toolhead share its heater;
- the Type2 tower only primes, as it does for every toolchanger.

## For printer agents

- Report the units, their lane counts and where each lane goes, in OPCP's shape, with `takes_filament_mapping` when
  the printer accepts a mapping at print start. Set it with `Print::set_reported_capabilities()`. A change
  invalidates the grouping as a change of loaded filaments does, and a change in whether `filament_map` assigns the
  tools slices the objects again, because it changes which nozzle prints each filament.
- Deliver `filament_map` to the printer when the print is sent. The G-code names filaments, not tools.
- Mounted nozzles and loaded filaments are live state beside the topology (`extruder_nozzle_stats`,
  `Print::set_extruder_filament_info()`).

## For hotend racks whose nozzles keep their own filament

A printer such as Bambu's H3C is one tool with a rack of nozzles that each keep their own filament, with the AMS
feeding one of them. It is described as one tool with `nozzle_positions` nozzles, each `own_path`, and
`fed_nozzle` naming the AMS-fed one. `nozzle_capacities()` turns that into per-nozzle capacities. The settings that
mark `own_path` and `fed_nozzle` belong with the printer's other rack settings and convert in `describe_topology()`;
a per-filament diameter choice goes to `filament_nozzle()` as the picked diameter.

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

- No setting records the lane count of another vendor's filament changer, so without an agent's report its tool has
  no unit, only the external spool.
- The H2C's reported rack inventory (`extruder_nozzle_stats`) replaces the topology's nozzles when the grouping
  builds its nozzle list. It has the same one-entry-per-nozzle shape, so it can sit beside them as live state.
- The settings hold one nozzle diameter and flow type per tool, so every nozzle on a rack gets the tool's.
- When the printer reports its installed nozzles, the grouping builds its nozzle list from that report, and
  `nozzle_capacities()` applies only while that list has one entry per topology nozzle.
- `filament_printable` has one bit per extruder. A value with no bit past the second, such as the default 3, leaves
  every extruder past the second printable.
- The per-layer regroup (`is_dynamic_group_reorder()`) is written for two extruders, and only Bambu printers take
  it.
- A switch reaches every tool or none when it comes from `has_filament_switcher`; a reported unit can name any tools.
- Which filament a toolhead holds before the print is unknown, so its first change flushes nothing.
