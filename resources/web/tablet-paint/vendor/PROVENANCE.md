# PaintMesh source snapshot

From Strata Print Works, `tools/paintmesh/src` and `packages/core/src` in
`strataprintworks` at Git commit `80f78882039d86e07c584f0459f166d0b0c94c6f`, including the local working tree
as supplied on 2026-10-27. PaintMesh and Strata core are existing Strata Print Works projects.
Original source comments and attribution are retained. This copy is maintained
in Porca for reproducible, offline-bundled tablet editing. No analytics, hosted
services, printer control or standalone application entry point is included.

Porca integration lives in `../porca-session.js` and `../PorcaToolbar.vue`.
Local adaptations in App.vue connect the selected model and Apply, constrain
editing to painting, and use the existing Porca filament palette. The engine's
32-slot encoding and per-facet subdivision budget support native painting.
