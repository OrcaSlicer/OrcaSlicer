# Snapmaker + FULU/Bambu Integration Branch

Branch: `integrate-snapmaker-bambulab`, based on OrcaSlicer `main`.

This branch merges vendor-unique functionality from the official Snapmaker
fork (`github.com/Snapmaker/OrcaSlicer`) and the FULU Foundation Bambu-based
fork (`github.com/FULU-Foundation/OrcaSlicer-bambulab`) into upstream main,
so one build serves all three ecosystems with correct per-vendor device UI.

## Strategy

Two phases by design:

**Phase 1 (done):** import fork-unique source files only. Files that both
main and a fork modified were reverted to main state so nothing regressed;
they sit in triage for Phase 2.

**Phase 2 (error-driven):** selectively patch the 134 modified-in-both files
as real usage surfaces gaps. Triage lists live outside the repo
(`/tmp/opencode/phase2_*.txt`).

### Provider pattern for contract conflicts

When a fork contract collides with main's, we abstract the interface and
ship one provider per vendor rather than picking a side. Established
examples on this branch:

- Bed-type enum: fork-specific `enum_values_u1` / `enum_labels_u1` and
  `enum_values_ex` / `enum_labels_ex` display lists added to
  `ConfigOptionDef`, matched by value key at display time in
  `PlateSettingsDialog::to_bed_type_name()`. U1 printers without
  `support_multi_bed_types` get the u1 list; multi-bed printers get the ex
  list; everyone else falls back to generic labels.
- Mixed-filament UI family: guarded behind `ORCA_MIXED_FILAMENT_MANAGER`
  because main's `PresetBundle` lacks `MixedFilamentManager`.
- Vendor gating: `VendorType::Marlin_Snapmaker` plus `is_snapmaker_vendor()`
  replaces string matching; BBL-native device tabs are gated off for
  Snapmaker vendors and vice versa.

## Build

```bash
./build_linux.sh -sL -- \
  "-DCMAKE_EXE_LINKER_FLAGS=-flto -Wl,--start-group" \
  "-DCMAKE_CXX_STANDARD_LIBRARIES=-Wl,--end-group"
```

The start/end-group split is required: `MeshBoolean.cpp.o` in
`liblibslic3r_cgal.a` references AABBMesh symbols defined in
`liblibslic3r.a`, and ld.bfd scans archives once left-to-right.

Runtime requirements:

- `resources/snapmaker_control_linux_x64`: external CLI binary (v1.10.7)
  extracted from the Snapmaker AppImage. Started at app launch; health is
  polled over websocket.
- `resources/web/flutter_web/`: web root served by the CLI. Without it the
  health endpoint reports "web_server missing".
- Vendored Paho MQTT C/C++ clients under `src/mqtt/externals/`.

## What is ported

| Area | Mechanism |
|---|---|
| Vendor type + UI gating | `VendorType::Marlin_Snapmaker`, `is_snapmaker_vendor()` |
| Gateway stack | CLI lifecycle, notifications, account mirroring, machine slots in PresetBundle |
| Device tab routing | Snapmaker printers route to `gateway_web_url("device_control")`; BBL native tab gated off |
| Color rules family | Registered with FilamentColor name-collision reconciliation |
| Mixed filament UI | Macro-guarded family + machine-slot combobox consumers |
| Bed-type labels | u1/ex display lists per vendor capability |
| Model-station push | Async push serialized behind mutex, joined on gateway stop |
| WebPreprintDialog | Registered with minimal Fltviews registry; SSWCP statics stubbed until the cloud cluster lands |
| flutter_web bundle | Extracted from official AppImage as CLI web root |

## Phase 2 triage verdict (Dec 2026)

Of the 134 modified-in-both files:

- **87 Snapmaker / 47 BambuLab** fork diffs.
- **13 pure-deletion stale snapshots**: forks simply lack includes main
  added later. Permanently skippable.
- **Tier A (64 files, <=60 line churn)**: verified noise. All vendor-keyword
  additions (`GetSuppotedFirmwares`, `ParseHMSItems`,
  `check_filaments_in_blacklist`) already exist in main in evolved forms.
- **AMS UI clusters**: main wins outright (main AMSControl.cpp is 1890 lines
  vs fork's 1551/1654). Skip.
- **PrinterFileSystem**: main rewrote the transport (-493 lines relative to
  fork); its version supersedes the fork's error strings and BambuLib
  plumbing. Skip.
- **Snapmaker gizmo upgrades** (PainterBase +1754 Morton-code chunked color
  painting, MmuSegmentation +787 ImU32 color blending): genuine feature gaps
  versus main but slicer polish, not machine functionality. Deferred; port
  when Snapmaker users actually need paint tools.

### Phase 2 completed (Dec 26 late night)

All three deferred critical items shipped on this branch:

- **#2 Measure clipping**: ported onto main's own infrastructure instead of
  resurrecting the deleted `AssembleViewDataPool`. Main replaced the old
  assemble-view clip system with Section View (#15879); the fork's Measure
  hunk now queries `GLCanvas3D::get_raycaster_clipping_plane()` when section
  view is active or the canvas type is AssembleView. Commit `a42879df47`.
- **#3 LocalSubdivision**: fully registered. Cross-layer symbols added:
  `get_facets_indices_by_state` (libslic3r), `set_precision_factor` /
  `GetStateRevision` / `m_stateRevision` (stubs; see degraded list below),
  NotificationManager `(level, duration, text)` overload, PainterBase stroke
  state members moved to protected, `ResetPaintingStroke` /
  `FinishPaintingInteraction` / `FinalizePaintingStroke` implemented from the
  fork's bodies adapted to main primitives, `DetachTriangleSelectorGlResources`
  stubbed (main lacks `TriangleSelectorPatch::DetachGlResources` and the GL
  buffer-delete queue). Manager wiring + CMake registration + toolbar icons
  (`toolbar_local_subdivision*.svg`) all in place. Commit `ba14cb9510`.
- **#4 Paint stack**: three-way merge of PainterBase/MmuSegmentation cpp+hpp
  against v2.4.3 base with correct `<current> <base> <other>` argument order.
  Conflicts resolved keeping main's evolution; fork-only additions survived
  auto-merge. The Morton-code chunked rendering infrastructure was dropped by
  conflict resolution (superseded regions); rect/polygon mask tools kept.
  Commits `ca89c41cb9`, `42e5b92b41`.

### Degraded functionality introduced tonight (TODO(port) backlog)

These are deliberate simplifications where fork behavior needs deeper work:

1. `set_precision_factor`: stores but does not subdivide brush boundaries
   more finely (paint runs at stock precision).
2. `GetStateRevision`: returns a counter bumped only by seed-fill application;
   other paint mutation paths do not bump it yet.
3. `seed_fill_apply_on_triangles`: uses main's real implementation (brute-force
   stub removed as duplicate); revision bump added there.
4. Rect/polygon mask tool cursors fall back to CIRCLE via main's single-point
   factory; the fork's `RectangleProjectionCursor` / `PolygonProjectionCursor`
   classes were not ported. Mask logic itself works (corner members drive
   `apply_rectangle_mask`).
5. `DetachTriangleSelectorGlResources`: empty stub; GL resource reclamation
   deferred until patch-selector detach lands upstream.
6. `FinishPaintingInteraction`/`FinalizePaintingStroke`: omit the fork's
   `ReleasePaintingMouse()` call; mouse release relies on main's own flow.

### Phase 2 list corrected (Dec 26 late evening)

Re-running the both-modified classification against v2.4.3 as base instead of
current main collapsed the 134-file list dramatically:

- **93 files are pure main evolution** since v2.4.3; the forks never touched
  them. Dropped from Phase 2 entirely.
- **All 30 Widgets entries are forwarding-shim artifacts**: the fork moved
  widget implementations into its own `libslic3r_widgets` library and left
  two-line `#include <widgets/X.hpp>` redirects under `src/slic3r/GUI/Widgets/`.
  Content is identical to main's widgets. Not conflicts.
- **The real Phase 2 set is 11 Gizmos files**, all changed by both sides.
  Their fork-side deltas vs v2.4.3 are modest (+7/-5 Cut, +11/-1 Measure,
  +40/-9 MeshBoolean, +66/-18 MmuSeg, +345/-0 PainterBase cpp, +50/-3
  PainterBase hpp, +9/-1 Simplify, +11/-1 Manager).

Findings per cluster:

- **Cut/Simplify keep_painting**: main independently implemented
  `KeepPaint` / `SavedPainting` in libslic3r after v2.4.3. Fork deltas are
  superseded. Skip.
- **Measure assemble-view clipping**: depends on fork-only
  `AssembleViewDataPool`; main has no such member. Reverted; needs the whole
  Assemble View subsystem ported first. Deferred.
- **Manager LocalSubdivision wiring**: registering it pulls in a cross-layer
  API surface main lacks (`get_facets_indices_by_state`, `enforcers_color`,
  `blockers_color`, `ResetPaintingStroke`,
  `DetachTriangleSelectorGlResources`, `SubdivisionFailure`, notification
  manager signature change) spanning libslic3r and GUI. Unwound; deferred as
  a unit. Icons (`toolbar_local_subdivision*.svg`) copied into
  resources/images/ and ready.
- **PainterBase/MmuSegmentation paint stack**: same extended-API story as
  before. Deferred. Groundwork hooks added to PainterBase
  (`render_selector_for_volume`, `volume_is_paint_target`,
  `DiscardPaintingPreviewsAndFlush`, `m_strokeHasCommittedState`) so future
  ports have landing spots.
- **SSWCP cloud cluster** (WebPreprintDialog consumers, cloud login):
  deferred as a unit; shims currently satisfy the linker.

## Cloud providers and model malls

Three provider identifiers exist: `orca`, `bbl`, and the new `snapmaker`.
`sync_cloud_providers_from_presets()` runs at startup and on every preset-bundle
update; it scans the saved machine selection (`presets.machine`), the currently
edited system preset via the VendorType table, and all user-created printer
presets, then auto-enables the matching provider(s). Verified live: a "Snapmaker
U1" machine setting produces `app.cloud_providers = orca;snapmaker`.

The revived `ModelMallDialog` is provider-aware:

- **BBL/MakerWorld**: loads `makerworld.com/en/` and intercepts every
  makerworld.com navigation, routing it through `Plater::request_model_download()`
  (the same import path `Downloader` uses for externally opened links) — direct
  download into the project works today.
- **Snapmaker**: loads the gateway's `home_page` URL (Snapmaker Space online
  models served by the flutter bundle), falling back to `space.snapmaker.com`.
- **Orca**: legacy blank browser (no cloud mall implemented upstream).

Entry points are two buttons in Preferences → Cloud Providers ("Browse MakerWorld
models", "Browse Snapmaker Space"). Toolbar/home-screen placement is a follow-up.

Known gaps: `get_printer_cloud_provider()` still maps only orca/bbl (deliberate,
to avoid disturbing login flows until a full Snapmaker `ICloudServiceAgent`
exists); BBL auto-enable fires when a Bambu printer preset is edited/imported;
MakerWorld browsing needs no auth but downloads of paid/private models would.

## Known open items

- Model-station: **client side complete** — toggle UI, `model_station_notify()`,
  async gateway push (`set_app_config`) byte-identical to the fork, plus config
  sync-back from gateway snapshots. Server-side behavior behind the flag lives
  in the external snapmaker_control CLI binary and its flutter_web bundle, which
  we ship as-is.
- WebPreprintDialog registers and links but nothing constructs it yet; the fork
  constructs it from Plater.cpp cloud-order flows driven by the SSWCP cluster
  (5,900+ lines, not ported). It activates when SSWCP lands.
- End-to-end GUI proof requires clicking through vendor device tabs or a fake
  gateway state.
