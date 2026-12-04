# TMT planner

The TMT Planner plugin prepares remaining Toddler Mobility Trainer parts around
connected printers and their reported loaded filament. `plugins/tmt_planner.py`
provides a main navigation tab through Porca's Python page capability. Install it with
**File → Plugins → Install local plugin**, activate it, then click **TMT Planner**
in the top navigation alongside Prepare, Devices and Production. The tab is
available whenever the plugin is active, including after restarting Porca.
The page follows **Choose parts → Plan prints → Slice & print → Check results**.
For a saved 3MF, **Arrange plates** checks connected printers, counts the parts,
and applies a staged arrangement in Prepare. On the first use, **Save and arrange
plates** also saves the initial tracking information. Missing connections or
printer profiles lead to Devices. The open/save
and navigation actions use native Porca controls, deferred outside the WebView
message handler and guarded against a changed project.

**Next step** carries planning and color approvals. It lists the locked plates the
planner skips and can unlock them as one undoable edit. Printer details and recording
prints from another app are expandable. **Parts & quantities** exposes total targets
with optional printer overrides. **Print results** asks for good-piece counts and
keeps corrections accessible. The progress line distinguishes confirmed good pieces,
pieces awaiting a check, and pieces still to print. A recorded attempt is never
treated as proof that printing has finished or that its pieces are good.

The page offers **Open Prepare** after the native arrangement finishes.
The request checks the originating project, filament reports, settings and production
revision before applying the result. A canceled scan or changed project ends the
pending request. The progress notice closes when the layout job ends. If no
plan can be applied, the planner shows whether the next step is to check
filament, check the printer setup and bed space, or narrow a timed-out search.
Result dialogs remain open with their original guard and entered counts
until saving succeeds; background refreshes do not dismiss errors or unlock a
pending action.

Opening the panel and refreshing progress read existing state. **Rescan filament**
explicitly requests fresh filament reports from the connected printers.

## Ownership and persistence

The plugin presents the workflow; native code owns printer connections, geometry,
packing, and the existing [production record](production-mode.md). Starting tracking
saves the initial part identities to the 3MF and enables independent plate setups.
Arranging an already tracked project with shared settings enables per-plate setups. Each
instance retains its production identity when moved to another plate. Targets,
attempts and result corrections use the production ledger and its local recovery
journal. Saving the 3MF embeds the latest record. The plugin does not keep a
separate progress database.

Remaining quantity is the target less accepted pieces and pieces reserved by
unreviewed Sent or Printing attempts, clamped at zero. Reviews specify usable
quantities for every part in an attempt. Correcting a review appends another
review, preserving history; a reduced usable count returns the shortage to
planning. A successful handoff is not evidence that physical pieces are usable.
Prints started elsewhere can be recorded without sending anything to a printer.

`PluginHostWorkspace` exposes `production_snapshot`, `production_update`,
`production_plan` (preview), `production_arrange` (apply), `production_rescan`, `production_cancel_rescan`, and
`production_color_options`. Updates compare the originating project, workspace
token and ledger revision. Planning also compares the connected-printer report
snapshot before scheduling work and before applying the arrangement. The page reads the
current project on refresh and clears color approvals and overrides when its
project identity changes. Requests from an earlier project retain their original
guards and are rejected. A disconnected printer override returns to Automatic. A
connected printer keeps its override while a new report is pending. Refreshes use
plate membership and reusable filament assignments without measuring model geometry.
Deactivating the plugin removes its tab and cancels
any active rescan.

## Printer reports and color choices

`ProductionFleet` enumerates connected native machine records without changing
the inspected printer or the Prepare destination. Saved destinations resolve to
their configured profiles. A connected machine without a usable saved profile or
loaded-filament report remains visible but cannot receive a suggested job.
Credentials remain in native connection configuration and never enter the panel
snapshot or the portable production record.

Bambu palettes come from recent filament inventory reported by a current LAN
session or the selected printer's confirmed Bambu cloud subscription. A general
status update or reselecting the printer does not renew the filament report.
An external spool needs a reported filament sensor and matching feed source.
A rescan can request a new status report over an existing LAN or confirmed cloud
connection when it can address that printer. Cloud printers without a confirmed
selected subscription have no usable filament report.

Explicit rescans can read Snapmaker toolhead arrays, Happy Hare feeder reports,
Creality CFS reports, and decoded Qidi slot reports through their saved local
connection. These requests go directly to the saved address with redirects
disabled. Undecoded Qidi dictionary indexes and multicolor spools stay unknown.
The planner uses existing connections and leaves printer selection to the user.

The rescan service owns one bounded worker. Requests have connection and total
timeouts, response-size limits and cancellation. Each response is tied to the
original native connection-session token and copied connection settings. A
reconnect, configuration change or expired report invalidates its use. Starting
a rescan clears prior pull reports; an empty or failed report never falls back
to an earlier loaded palette. Shutdown joins the worker before networking is
torn down. The panel polls native snapshots without initiating further requests.

`ProductionPlanning` matches material names conservatively and requires explicit
opaque RGB colors. The minimum-cost one-to-one matching preserves physical slot
identity after spools move. **Review loaded colors** shows the requested
material and color with the loaded shades of that material. Nearby shades
within a CIELAB distance of 18 appear first. Exact colors need no approval.
Choosing an alternative applies to that material and pair of colors for
planning. A rescan or loss of the reported spool clears the approval. Optional
per-part printer overrides still have to satisfy these requirements.

## Packing and print order

`PlateLayoutDialog` runs its existing geometry and printer-profile resolution
through an optional production filter. Only still-needed printable instances on
unlocked plates are eligible. Parts with no compatible reported filament or no
fitting bed stay in place. Height is checked separately for each proposed printer,
so a part can move to a taller bed even when it exceeds the height of its current
printer. A single-filament job with a confirmed AMS-to-nozzle connection uses
that nozzle’s reachable area and height and saves its nozzle assignment on the
planned plate. Other jobs use the shared reachable area. Completed parts and parts with an outstanding attempt remain on their
original plates, including when the target quantity still has a shortage. Material
matching uses the slicer's possible filament assignments for each object, including
height ranges, modifiers, painted areas, support, and the physical components of
mixed filaments. Because the plan is prepared before slicing, an assignment can
count even when the corresponding feature would produce no extrusion. Parts on
plates with custom layer commands stay in place and can be sliced there with their
commands intact. Packing preserves orientation and scale and checks that each
receiving printer's resolved setup retains the required materials and colors in
the same slots. A compatible filament preset may have a different name on the
receiving printer. Each
planned plate combines only parts that require the same slots. The planner
starts jobs on compatible idle printers before filling the beds it already
chose. Consolidation keeps at least one job on each chosen printer.

The planner reuses source plates whose parts all move, then other available
beds, including empty unlocked plates. An unmatched or reserved piece keeps
its original bed and palette. An additional job gets a new plate only when
there are more jobs than reusable beds. Existing plates retain their custom
names. Jobs are assigned to saved printers and grouped into ordered stages.
Busy printers receive later stages. A new arrangement removes empty stages from
earlier TMT plans when those stages have no manually sized frame. Applying the arrangement is one undoable
layout edit and invalidates affected slice results. Printer slot matching establishes eligibility; physical slot selection
still belongs to the native send dialog. Each job must be sliced for its assigned
printer and its send settings reviewed before printing.

Packing currently schedules one copy of each existing eligible model instance
per pass. Targets above one are tracked across successive attempts; the planner
does not synthesize extra geometry copies with shared production identities.
The existing plate-count and search-time limits also apply. Unknown capability
reports can leave parts unplanned. The plugin does not upload, start prints,
infer terminal job identity, or automatically accept parts.

## Compatibility and verification

The plugin requires Porca's `production_*` host API. A host without it displays a
compatibility message; stock Orca support is not established. The production
ledger format is unchanged. Optional Porca metadata can be ignored or discarded
by other slicers, so geometry import alone does not preserve tracking.

The offline `quick` group covers matching, moving spools, unknown/empty reports,
partial results and corrections. `layout` and `production` cover existing
packing/material-transfer rules, per-object filament assignments, successful print
handoffs using a fake host, and ledger persistence in 3MF. Plugin contract
tests run with sockets blocked:

```sh
python3 -m unittest discover -s tests/plugins -p test_tmt_planner.py
node --test tests/plugins/test_tmt_planner_ui.js
```

The page tests use a fake host and minimal DOM, including preview handoff, project
switches, failed review saves and delayed replies. They do not establish browser
layout. These checks do not establish live rescans, vendor interoperability, actual
print delivery, physical part quality, or Windows/Linux behavior.
