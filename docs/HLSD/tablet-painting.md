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

Opening the dialog only enumerates local interfaces. **Start painting** creates
an HTTP listener on the explicitly selected eligible physical IPv4 interface
and an ephemeral port. The link and QR code include a random 128-bit capability.
Requests must carry that capability and the exact numeric Host; Apply also
requires the matching Origin and JSON content type. Accepted peers must be on
the chosen interface's subnet. Resources come from an explicit in-memory
allowlist; the listener cannot browse files, invoke plugins or operate printers.

The UI timer pumps a bounded number of asynchronous Asio/Beast completions.
Reads and writes have deadlines, connections and request sizes are capped, and
there is no detached worker or automatic discovery traffic. Closing the dialog
destroys the listener and its sockets. Sessions expire after two hours. Responses
are not cached, omit referrers and restrict scripts and connections to the same
origin. HTTP is not encrypted: use a trusted local network. The capability is
not stored in project files or application configuration.

## Browser interaction

The bundled editor has no CDN or package-runtime dependency. WebGL renders the
model locally; an original-facet BVH accelerates picking and brush queries.
Pencil input paints, one finger orbits, and two fingers pan and zoom. Mouse input
also works. Brush diameter is expressed in displayed millimeters. Pressure can
optionally scale the diameter; erase restores the volume's base filament.
**Fill part** colors the entire clicked printable volume, rather than doing
angle-sensitive surface filling. Mirrored volumes preserve their outward-facing
brush behavior.

Undo/redo stay local until Apply. Canceled pointers revert their current stroke.
Drafts are saved to tab session storage when available, and can be downloaded
and reopened against a matching model snapshot. A disconnected page retains its
editable painting. A rejected Apply retains the draft. Applied sessions are
finished; a new painting starts from a new desktop session. Seam paint, support
paint, mixed-filament gradient visualization and live collaborative editing are
outside this editor's supported interaction.

The session supports up to 32 filament colors, 250,000 original faces, one
million subdivision nodes, depth 16 and a 16 MiB Apply request. Over-limit or
unsupported data is reported rather than simplified silently. The browser
retains up to 30 undo snapshots, trimming older snapshots when their aggregate
size exceeds 20 MiB. Tablet UI copy is currently English.

## Verification

Build affected targets with the guarded wrapper, then run
`python3 scripts/verify_offline.py tablet-paint` and
`node --test resources/web/tablet-paint/paint-model.test.mjs`. These cover native
encoding, malformed input, session authentication and idempotence through
transport-free requests, actual 3MF persistence, slice segmentation, and local
brush/erase/fill/history behavior. `tools/test_tablet_paint_webkit.swift` runs the shipped editor on macOS with
fake HTTP responses and blocked network access, checking Pencil events, undo,
redo and Apply. It writes the submitted native paint payload and a screenshot
to a supplied output directory. The web editor also has a local-file
`#offline-demo` fixture that never connects to Porca.

Offline checks and desktop WebKit review do not establish a working LAN session,
physical Apple Pencil behavior, iPad memory limits, firewall handling, or Windows
and Linux runtime behavior. Those require separate permitted validation.
