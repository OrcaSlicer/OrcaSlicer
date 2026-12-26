# Smooth normals — High Level Design

## Purpose

A mesh approximates a curved surface with flat triangles. Shaded with one normal per triangle, every facet shows, and
specular highlights make it stand out more. Smooth normals shade the same triangles as the surface they stand for,
while real edges stay sharp.

Only the shading changes. The mesh, the slice, the project file and the mesh used for picking are the same with the
option on or off.

## Where it applies

The option is **Preferences > Graphics > Smooth normals** (`opengl_phong_smooth_normals`), off by default.
`GLModel::init_from(const indexed_triangle_set &)` reads it when it builds the vertex buffer, so it covers every model
built from a mesh, and objects that are already loaded need "Reload All" to take a change. With the option off, and for
the thumbnails of the command line, which run without a wx application, each triangle has its own flat normal.

The buffer has three vertices per triangle, each with its own normal. One mesh vertex can then have a different normal
in each face around it, which is what keeps an edge sharp.

## Corner normals

`its_smooth_corner_normals` (`src/libslic3r/TriangleMesh.cpp`) returns one normal per corner: the average, weighted by
area, of the faces around the vertex whose direction is within a threshold of the corner's own face. The GUI uses 5°,
so tessellated curves are smoothed, and chamfers and edges steeper than that are not.

This is the definition of `igl::per_corner_normals`, with a different cost. Comparing every pair of faces around a
vertex is quadratic, and the hub of a triangle fan on a flat cap can have a very large number of them. Faces within
0.25° of each other are grouped, and groups are compared instead. Pairs of groups too close to the threshold to decide
this way are compared face by face, so grouping never changes the result.

Degenerate faces and faces with NaN or infinite coordinates get zero normals and do not count in any average. If any
index is outside the vertices, all the normals are zero.

## Slivers and rounded coordinates

Mesh files often keep three decimals, so a vertex can be almost 0.001 mm away from the surface it belongs to. A large
face does not notice. A sliver does: 0.001 mm across a face 0.05 mm thick tilts it by more than 1°. CAD exporters
produce such slivers where a flat face meets a round hole, several millimetres long. Reflected light turns by twice
the error of the normal, so the flat face looks wrinkled around the hole.

Averaging cannot remove this. The tilts are well within the threshold, but around a vertex that only slivers share
there is no accurate direction to average.

`align_thin_faces` therefore runs before the averaging when the caller gives the step the coordinates were rounded to.
A face takes the direction of another one, the source, if all of these hold:

| Condition | What it protects |
|---|---|
| It shares an edge with the source, or with a face that already took the source's direction | Surfaces that only happen to lie in the same plane |
| It is at least 10 times thinner than the source (thickness is the height over the longest side) | Finely tessellated curves, whose faces have similar thickness |
| Its three vertices are within the rounding step of the source's plane, plus a margin for float precision | Narrow chamfers and steps that leave the plane |
| Its tilt is no more than the rounding explains at its thickness, and within the smoothing threshold | Folded faces and real edges |

The face keeps its area as its weight. Sources are handled from the thickest to the thinnest, as rounding tilts a thick
face less. A face is aligned only to a thicker one, so when its turn as a source comes, its own direction is final. Each
face is aligned once, so the result does not depend on the order of the faces, except between sources of exactly the
same thickness.

The GUI passes 0.001 mm. The default, 0, skips the step and gives the plain corner normals.

## Cost

Both parts run every time a model is loaded, on meshes of millions of triangles. The per-face and per-vertex loops are
parallel; only the spreading from the sources, which visits few faces in most meshes, is serial. Neighbours across an
edge are looked up at the end of the edge with fewer faces, so the hub of a fan is not scanned once per face.

## Limits

- Only faces that share a vertex of the indexed mesh are averaged. Where a mesh has duplicate vertices along a seam,
  the seam shows.
- Coordinates rounded more coarsely than 0.001 mm can still leave visible wrinkles.
- On a curved surface, a tiny triangle next to a much larger one can take its direction if it is within the rounding
  step of its plane. The area involved is too small to see.

## Tests

`tests/libslic3r/test_indexed_triangle_set.cpp`, tag `[its]`: the corner normals against `igl::per_corner_normals`, a
tilted and rounded plate joined by slivers, a vertex exactly one rounding step off a plane, a long sliver between a
thick face and a thinner one, spheres, a torus and a narrow chamfer that must not change, and the time fans take
against computing their face normals.
