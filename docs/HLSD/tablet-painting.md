# Tablet painting

Porca can send a selected model to a browser on the same local network for
filament painting. **Paint on iPad** is available from Edit and the native color
painting tool. The selected instance must belong to the active plate. Painting
is stored on the model's volumes, so it affects every instance of that model,
just like desktop color painting.

## Ownership and exchange

`TabletPaintDialog` captures the selected model, printable volumes, current
filament colors, existing paint and volume transforms. A modal window keeps the
normal desktop editing workflow paused during the session. Its Apply handler
also compares object and volume identities, geometry, instance transforms,
existing paint, the active plate, full active configuration and filament preset
assignments. Changes reject the incoming painting instead of overwriting newer
work. Validation and mutation happen together on the UI thread.

`libslic3r/TabletPaint` exchanges one forward nibble stream per original facet.
The stream uses `TriangleSelector`'s existing split codes, midpoint construction,
reversed child order and extended filament encoding. The browser reconstructs
these trees and subdivides locally while painting. The preview and the submitted
paint therefore describe the same colored subtriangles. A receiving session
validates all trees, filament indices, facet counts, depth and a cumulative node
budget before assigning any native annotation. Mesh geometry is never replaced.
The resulting `mmu_segmentation_facets` use ordinary project persistence and
multimaterial slicing; no tablet-specific 3MF extension is required.

A successful Apply takes one native undo snapshot, updates all affected
instances and schedules background processing. It does not move the model or
change its printer or material settings. One session accepts one transaction.
Identical request retries return its existing status. A different request after
submission is rejected, including when the first response was lost.

## Local connection

Opening the dialog only enumerates local interfaces. **Show connection code** creates
an HTTP listener on the preselected eligible physical IPv4 interface
and an ephemeral port. The link and QR code include a random 128-bit capability.
The main flow explains the shared Wi-Fi and camera steps. **Connection options**
exposes the interface selector and, once started, the full link. No listener is
started just by opening the dialog; copying a link appears only after it exists.
Requests must carry that capability and the exact numeric Host; Apply also
requires the matching Origin and JSON content type. Accepted peers must be on
the chosen interface's subnet. Resources come from an explicit in-memory
allowlist; the listener cannot browse files, invoke plugins or operate printers.

A single owned Asio/Beast worker serves the editor, with capped connections,
request sizes and read/write deadlines. The session's request queue and status
are protected by a mutex. The UI timer takes a pending painting and validates and
applies it on the UI thread; the worker never touches wx or the native model.
Closing the dialog stops and joins the worker before releasing sockets and session
state. Sessions expire after two hours. Responses are not cached, omit referrers
and restrict scripts and connections to local session assets and browser-held
artwork. HTTP is not encrypted: use a trusted local network. The capability is
not stored in project files or application configuration.

## Browser interaction

The bundled editor uses the existing PaintMesh Vue application, WebGL viewer,
painting tools, image projection, local history and editable project recovery.
Its maintained source snapshot and Strata core are under
`resources/web/tablet-paint/vendor/`; provenance is recorded there. Porca's entry
point omits analytics and hosted integrations. Generated Porca tokens, Figtree
and Nunito supply the theme. The captured desktop light/dark choice is applied
before the viewer is created. Portrait screens use a controls drawer and compact
tool options; landscape screens keep the palette alongside the model.

`PorcaPaintBridge` exposes every existing native paint leaf as a temporary
PaintMesh facet. It retains the original facet/leaf mapping, split orientation,
base filament and mirrored winding. New PaintMesh subdivisions are grafted into
those original trees on Apply, including the child permutations required by
mirrored volumes. An untouched original facet returns its exact captured stream.
The preview positions the whole model with its lowest point on the plane, preserving relative part placement. This parent display offset does not change source vertices or paint mappings. The native mesh, volume transforms and instance placement are never replaced.
Erasing resolves to the owning volume's base filament, rather than assuming all
volumes use filament 1. PaintMesh's encoder and image palette support all 32
native slots, including extended continuation nibbles. Existing split depth limits
further brush subdivisions; output still passes native depth/node/body validation.

Pencil input paints, one finger orbits, and two fingers pan and zoom. Mouse input
also works. PaintMesh provides brush, sphere, triangle, height range, connected
fill, region, gap fill, lasso, picker, erase, symmetry and artwork projection.
The captured native filament palette is fixed: an image maps to those colors.
Assembly tools, mesh replacement/reduction and standalone print export are not
exposed in a paired session. Artwork is baked into filament paint on Apply;
editable image layers remain in PaintMesh drafts, not in the native project.

An owned browser connection submits one transaction and checks its native status.
While a submission is unresolved, painting is paused and Retry Apply sends the
identical body. Network errors and rejected Apply retain the browser draft. A
successful Apply finishes that pairing; a new painting starts from a new desktop
session. Draft recovery is scoped to the pairing's private local browser key.
Download draft saves an editable PaintMesh 3MF; Open draft validates its exact
session mesh and filament palette before restoring it. Draft geometry is an
editor working copy and is never imported over the native model.

The native session supports 32 colors, 250,000 original faces, one million paint
nodes, depth 16 and a 16 MiB Apply body. The editor also caps its expanded working
mesh at 250,000 paint leaves, reporting over-limit existing paint instead of
simplifying it. PaintMesh's native history and draft limits govern local edits.
Seam/support painting and live collaboration are outside this editor's workflow.
Tablet UI copy is currently English.

## Verification

The checked-in `compiled/` assets and `assets.json` are shipped by the native
build; recipients do not need Node or a running web service. To change the editor,
use the pinned dependencies in `resources/web/tablet-paint/package-lock.json`:

```sh
cd resources/web/tablet-paint
npm ci
npm run build
npm test
npx --no-install vue-tsc -p tsconfig.json
```

Dependency installation requires network permission where local restrictions
apply. With dependencies already available, `scripts/build_tablet_paint.mjs`
also accepts their absolute `node_modules` path. Bundling itself starts no server
and installs or downloads nothing. The generated manifest names every allowed
chunk/font; native serving cannot expose the source snapshot or arbitrary files.
`THIRD-PARTY-NOTICES.txt` retains the bundled dependency licenses.

Build affected native targets using the guarded wrapper, then run
`python3 scripts/verify_offline.py tablet-paint` and
`node --test resources/web/tablet-paint/*.test.mjs`. Coverage includes native
encoding, 3MF persistence, slicing segmentation, malformed requests, concurrent
Apply retries, bundled-file MIME/allowlist behavior, all split orientations,
32-slot PaintMesh encoding, mirrored adaptive strokes, per-volume erase and
unchanged-paint round trips. Native web interaction can be reviewed through an
explicitly authorized local pairing; real iPad/Pencil input, iPad memory limits,
firewall behavior and Windows/Linux runtime behavior require device-specific
validation. Offline tests do not establish those outcomes.
