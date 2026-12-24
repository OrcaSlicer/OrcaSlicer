# Environment map — High Level Design

## Purpose and scope

An environment map is an equirectangular (latitude-longitude) image that realistic view reflects on the objects
drawn in the 3D view. The environment is fixed in the world, not to the camera, so the reflections move across a
surface as the camera turns and show its curvature and finish. The map replaces the built-in window reflection of
the Phong shader; it is a view effect only and changes neither the model, the slice, the project file nor
thumbnails.

The feature needs realistic view with Phong shading or path tracing. It draws on Prepare and on Preview only when
realistic view is enabled there, and never under the studio lighting of the Design tab.

## Preference and image files

The whole feature has one global preference, `SETTING_OPENGL_REALISTIC_ENV_MAP` (`opengl_realistic_env_map`), in
the application configuration's `app` section. Its value is either `"disable"` (`SETTING_OPENGL_REALISTIC_ENV_MAP_DISABLED`,
the default when nothing is stored) or the file name of an environment map. In Preferences > Graphics > Realistic
View it is the single “Environment map” drop-down: “Disabled” first, then the maps. Each map's entry in the list
shows its image, so the maps can be told apart before one is chosen; the closed control shows the name only.
The row is disabled while Gouraud shading is selected, since only Phong shading and the path tracer read the map. A change is applied at once to the current
canvas through `Ops::apply_preference()`; the key is also in `Ops::canvas_preferences()`, so a write through
`set_preferences()` redraws the view too.

The choices come from `Ops::env_map_files()`, which lists the regular files with a `.png`, `.jpg` or `.jpeg`
extension in any case, directly in two folders: first the maps shipped in `resources_dir()/env_maps`, then the
user's own in `data_dir()/env_maps`, each sorted by file name. The user's folder exists because the resources are
read-only in an AppImage, a Flatpak or a signed macOS bundle, and an update replaces them. The app creates it empty
at startup; a failure to is only logged, as nothing else needs the folder. A user's map with the file name of a
shipped one takes its place in the list. Each map is stored by file name and shown without its extension, so a
shipped map's file is named as the list shows it: Studio A, B and C, each in a Light and a Dark version. A Light
studio has a bright floor and a Dark one a dark floor, which the surfaces facing down reflect.
The list is built with the preference table once per run, so an image added to the folder appears after the app
restarts. No other extensions are offered.

The list's images are made by `PreferencesDialog::update_env_map_thumbnails()`: each file is decoded with
`wxImage`, its alpha dropped as the shader drops it, and scaled to 40 DIP high and twice that wide, the shape of an
equirectangular map, with a gray frame that sets it off a light and a dark list alike. The dialog is built anew
each time it opens, so the scaled images are kept for the rest of the run, by file and pixel size. They are made
again at the new size when the dialog's DPI changes. A file `wxImage` cannot read has no image in the list, and no
error is shown for it there.

A stored file name that is no longer in the folder resolves to the first map, as the Preferences drop-down also
shows (it selects the entry after “Disabled”). If there are no maps at all, the stored file cannot be loaded
and nothing is reflected. `Plater::get_realistic_env_map_id()` logs a warning when it substitutes the first map
and an error when loading fails.

## Texture lifetime

One `GLTexture`, `realistic_env_map`, belongs to `Plater`, so every canvas shares the same map and the image is
decoded once. `Plater::get_realistic_env_map_id()` is called from rendering code with the GL context current:

- While the stored setting is unchanged it reuses the texture, or the recorded failure. A failed load is not
  retried every frame.
- When the setting changes, it resets the texture and the recorded failure, records the new setting and resolves
  its file against `env_map_files()`.
- It returns 0 when the setting is `"disable"`. Disabling is a change like any other, so it frees the texture, and
  choosing a map that failed before loads it again.
- It loads the file with `GLTexture::load_from_file()`, requesting mipmaps, no texture compression and no
  anisotropy. That path decodes PNG and JPEG through `wxImage`; PNG may carry alpha, while JPEG is opaque.
- It passes a size limit, the smaller of 4096 px and `GL_MAX_TEXTURE_SIZE`. An image with a longer side is scaled
  down to it before the upload: the reflection is blurred, so a larger one would only take video memory.
- On success it binds the texture and sets wrap S to `GL_REPEAT` and wrap T to `GL_CLAMP_TO_EDGE`: the longitude
  wraps around the back of the map, while the latitude stops at the poles so the top row does not blend into the
  bottom one.

A failed load is logged and returns 0, which leaves the normal Phong lighting in place.

## Rendering

`GLCanvas3D::_render_objects()` uses the environment map only when realistic view is on, studio lighting is off,
the active shader is `phong`, and the preference is not disabled. It binds the texture to unit 5 (the other
passes use units 0 through 4), sets `env_map` to that unit, and passes:

- `env_view_to_world`: the transpose of the camera view matrix's upper-left 3x3 rotation, which turns a
  reflection direction computed in eye space into world space so the environment stays fixed in the scene;
- `env_ortho`: whether the camera is orthographic. An orthographic camera's view rays are parallel, so the shader
  reflects a constant eye-space `+Z` view direction instead of the per-fragment one.

Because the shader program is shared between passes and canvases, `use_env_map` is set on every use, the binding
to unit 5 is cleared after the pass, and `use_env_map` is reset to false.

In the Phong fragment shaders (`phong.fs`, GLSL 110 and 140) the reflected world direction is mapped to the
equirectangular image with world `+Z` at the top row: longitude `atan(r.y, r.x)` maps to U and
`acos(r.z)` maps to V. The shader handles the longitude seam, where U jumps from 1 to 0, by taking derivatives
both of U and of a U shifted by half the map and keeping the smaller change; this avoids a false mip-level drop
that would draw a line there. It also scales the U derivatives by the stretch toward the poles, where longitude
changes faster than the texels do. `textureGrad` then samples the map with derivatives widened by `ENV_BLUR`
(2.0), which picks a blurrier mip level and gives a glossy rather than mirror finish. Under GLSL 110 without
`GL_ARB_shader_texture_lod`, the shader falls back to `texture2D` and loses that explicit blur.

The reflected color is weighted by a Fresnel-like share `k` that rises from `ENV_REFLECTANCE` (0.18) facing the
surface to `ENV_REFLECTANCE_GRAZING` (0.75) at grazing angles. When the map is active it replaces the window
reflection, and `k` is subtracted from the diffuse share of the surface color, so the reflection adds light rather
than only tinting the surface.

## Path tracer rendering

The GPU path tracer (`PathTraceRenderer` and `pathtrace.comp`) reuses `Plater::get_realistic_env_map_id()` on texture
unit 6 whenever studio lighting is off and the preference is not disabled. The setting is part of the path tracer's
scene signature, so changing the map resets progressive accumulation and interactive history immediately.

`pathtrace.comp` uses the same world-fixed equirectangular mapping as `phong.fs` (`world +Z` at `v = 0`), converts
texels from sRGB to linear space, and keeps the viewport background unchanged. It replaces the analytic sky dome:
BSDF-sampled specular rays on smooth Prepare meshes sample mip level 0 in linear `[0, 1]` radiance with a crisp,
energy-conserved studio clearcoat (`ENV_COAT_IOR = 1.8`, `ENV_COAT_ALPHA = 0.015`) and dialed-back synthetic direct
key/fill lights (`ENV_KEY_DIFFUSE_SCALE = 0.68`, `ENV_FILL_DIFFUSE_SCALE = 0.45`, `ENV_DIRECT_SPEC_SCALE = 0.35`) so
studio light strips and dark studio walls stand out cleanly without double-lighting or washing out top-down views.
Preview toolpath beads (`hit.bead`) keep physical plastic `IOR = 1.5`, their natural bead roughness, and calibrated
direct lights, and prefilter the environment-map mip level via `bead_env_roughness()` in proportion to
`pixel_footprint(distance) / bead_height` on curved bead flanks so sub-pixel layer ridges integrate cleanly without
grainy aliasing or harsh vertical streaks while zoomed-in beads and flat tops stay crisp; non-glossy Preview toolpaths
stay matte. Diffuse bounces reuse the smooth `sky_irradiance(n)` mip (averaging opposite azimuths near the poles) to
keep exposure balanced and free of mottling. Transmitted/refracted translucent rays and the fused-bead volume fallback
blend the analytic sky with `sky_irradiance(direction)` so dark studio walls do not crush translucency or create
dropouts, while first-wall translucent reflections stay stratified.

## Diagnostics and limits

The scene benchmark's report includes the stored environment map value among the realistic view settings. The
feature needs realistic view with Phong shading or path tracing; smooth normals look best, as the shaders reflect the
normals they are given. Only one map can be active at a time, shared by all canvases.
