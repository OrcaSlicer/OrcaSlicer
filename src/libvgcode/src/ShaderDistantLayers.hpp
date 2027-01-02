///|/ libvgcode is released under the terms of the AGPLv3 or higher
///|/
#ifndef VGCODE_SHADERDISTANTLAYERS_HPP
#define VGCODE_SHADERDISTANTLAYERS_HPP

// ORCA: shared by Segments_Vertex_Shader and Segments_Vertex_Shader_ES. Extrusions a pixel or two wide are sampled
// by the pixels at random, and their lit and shaded sides and their highlights turn into moire. Below DISTANT_NEAR
// pixels an extrusion turns into the box around it, whose side has the light the whole visible side of the extrusion
// sends to the camera, the same all over it.
// See docs/HLSD/distant-layers.md.
#define VGCODE_DISTANT_LAYERS_GLSL \
/* in pixels from one extrusion to the next, where the light and the highlight are their mean, and where in full */ \
"const float DISTANT_FAR = 2.0;\n" \
"const float DISTANT_NEAR = 4.0;\n" \
"const float GLOSS_FAR = 2.0;\n" \
"const float GLOSS_NEAR = 6.0;\n" \
/* as in the fragment shader */ \
"const float GLOSS_SHININESS = 80.0;\n" \
/* the height of the viewport in pixels, 0 to draw every layer in full */ \
"uniform float distant_viewport_height;\n" \
/* the first of the visible layers and the first of those seen from above, see ViewerImpl::get_end_layers() */ \
"uniform ivec2 end_layers;\n" \
/* for the highlight: its mean over the extrusion, how far to take the mean, how many pixels apart the extrusions */ \
/* are, 0 to draw every layer in full, and the size of a pixel in mm */ \
"out vec4 distant_gloss;\n" \
/* the light of the faces of the box a distant extrusion turns into: its side, and its top at the near edge, the */ \
/* middle and the far edge */ \
"out vec4 distant_lights;\n" \
/* where on the box: 1 at the far edge of the top, 0 at the edge it shares with the side, -1 at the bottom; how far */ \
/* the extrusion has turned into it; and how far onto the top its side still shows, -1 where the top is part of a */ \
/* surface. centroid, as what is left of a face about to turn into the box is much thinner than a pixel: at the */ \
/* center of the pixel, outside of the face, its light would be far darker or brighter than any of its corners */ \
"centroid out vec3 distant_face;\n" \
"out vec3 distant_color;\n" \
/* color_direct and world_position, taken in the same way; they come in as the faces thin out, as their place in the */ \
/* pixel shifts along them */ \
"centroid out vec3 distant_direct;\n" \
"centroid out vec3 distant_position;\n" \
"float world_light(vec3 eye_position, vec3 normal) {\n" \
"  vec3 eye_normal = mat3(view_matrix) * normal;\n" \
"  return (alpha < 1.0 || gloss_strength > 0.0) ? diffuse_lighting(eye_normal) : direct_lighting(eye_position, eye_normal);\n" \
"}\n" \
/* The mean highlight of the fragment shader over a side of an extrusion, whose normals turn from b, its ridge, to */ \
/* a: the highlight is a narrow bell around the normal halfway between the light and the camera. faces: how much of */ \
/* what is visible is the face towards a, and the one away from it. shown: how much of the first shows. */ \
"float mean_gloss(vec3 v, vec3 a, vec3 b, float ha, float hb, vec2 faces, float shown) {\n" \
"  a = mat3(view_matrix) * a;\n" \
"  b = mat3(view_matrix) * b;\n" \
"  vec3 line = cross(a, b);\n" \
"  vec2 l = vec2(dot(light_top_dir, b), dot(light_top_dir, a));\n" \
"  vec2 c = vec2(dot(v, b), dot(v, a));\n" \
"  float r = length(l) * length(c);\n" \
"  float peak = r - dot(light_top_dir, line) * dot(v, line);\n" \
"  if (r < 1e-3 || peak <= 0.0)\n" \
"    return 0.0;\n" \
"  vec2 n = normalize(l / length(l) + c / length(c) + vec2(1e-4));\n" \
"  float width = sqrt(1.5708 * peak / (GLOSS_SHININESS * r));\n" \
"  float d = hb * max(n.x, 0.0) + ha * abs(n.y);\n" \
"  float at = abs(n.y) * ha / d;\n" \
"  float near = faces.x * (1.0 - smoothstep(shown - 0.1, shown + 0.1, at)) / shown;\n" \
"  return gloss_strength * pow(peak, GLOSS_SHININESS) * width * ha * hb / (d * d) * smoothstep(-0.1, 0.1, n.x) *\n" \
"    mix(faces.y, near, smoothstep(-0.1, 0.1, n.y));\n" \
"}\n" \
/* A stack of extrusions, diamonds in section: ha is half their size along the stack, towards the side of it the */ \
/* camera is on, hb half their size out of the stack, towards the camera. Returns the mean light, how distant the */ \
/* stack is, the mean highlight and how many pixels apart the extrusions are. */ \
"vec4 stack_light(vec3 eye_position, vec3 to_camera, vec3 a, vec3 b, float ha, float hb, float pixels_per_mm) {\n" \
"  float va = abs(dot(to_camera, a));\n" \
"  float vb = abs(dot(to_camera, b));\n" \
"  float pitch = max(2.0 * ha * sqrt(max(1.0 - va * va, 0.0)) * pixels_per_mm, 0.01);\n" \
"  float distant = 1.0 - smoothstep(DISTANT_FAR, DISTANT_NEAR, pitch);\n" \
"  bool gloss = gloss_strength > 0.0 && pitch < GLOSS_NEAR;\n" \
/* translucent extrusions do not hide each other, so both faces turned to the camera show in full; steeply seen, they */ \
/* are the ones that meet at a rather than at b */ \
"  if (alpha < 1.0 && hb * va > ha * vb) {\n" \
"    vec3 ridge_dir = a;\n" \
"    a = b;\n" \
"    b = ridge_dir;\n" \
"    vec4 sizes = vec4(hb, ha, vb, va);\n" \
"    ha = sizes.x;\n" \
"    hb = sizes.y;\n" \
"    va = sizes.z;\n" \
"    vb = sizes.w;\n" \
"  }\n" \
"  float ridge = world_light(eye_position, b);\n" \
"  float near = world_light(eye_position, a);\n" \
"  float light;\n" \
"  vec2 faces = vec2(1.0, 0.0);\n" \
"  float shown = 1.0;\n" \
/* both faces show, each as large as it is turned to the camera */ \
"  if (hb * va < ha * vb) {\n" \
"    float far = world_light(eye_position, -a);\n" \
"    faces.y = 0.5 * (1.0 - hb * va / (ha * vb));\n" \
"    faces.x = 1.0 - faces.y;\n" \
"    light = 0.5 * (ridge + faces.x * near + faces.y * far);\n" \
"  }\n" \
/* only the near face shows, up to where the next extrusion hides it */ \
"  else {\n" \
"    shown = 2.0 * ha * vb / max(ha * vb + hb * va, 1e-6);\n" \
"    light = mix(ridge, near, 0.5 * shown);\n" \
"  }\n" \
"  return vec4(light, distant, gloss ? mean_gloss(mat3(view_matrix) * to_camera, a, b, ha, hb, faces, max(shown, 0.05)) : 0.0, pitch);\n" \
"}\n" \
/* Sets the outputs above but for the color. flat_face: the extrusion lies in a top or bottom surface, side by side */ \
/* with the next, rather than in a wall. end_layer: its top is seen as one, but its side is still that of a wall. */ \
/* face: where on the box the vertex is. */ \
"void set_distant_light(vec3 position, vec3 right_dir, vec3 up_dir, vec2 height_width, bool flat_face, bool end_layer, float face) {\n" \
"  distant_gloss = vec4(0.0);\n" \
"  distant_lights = vec4(0.0);\n" \
"  bool flat_top = flat_face || end_layer;\n" \
"  distant_face = vec3(face, 0.0, -1.0);\n" \
"  if (distant_viewport_height <= 0.0)\n" \
"    return;\n" \
"  bool ortho = projection_matrix[3][3] == 1.0;\n" \
"  vec3 eye_position = (view_matrix * vec4(position, 1.0)).xyz;\n" \
"  vec3 to_camera = ortho ? vec3(view_matrix[0][2], view_matrix[1][2], view_matrix[2][2]) : normalize(camera_position - position);\n" \
"  float pixels_per_mm = 0.5 * distant_viewport_height * projection_matrix[1][1] / (ortho ? 1.0 : max(-eye_position.z, 1e-3));\n" \
"  vec3 right = dot(to_camera, right_dir) < 0.0 ? -right_dir : right_dir;\n" \
"  vec3 up = dot(to_camera, up_dir) < 0.0 ? -up_dir : up_dir;\n" \
"  float half_height = 0.5 * height_width.x;\n" \
"  float half_width = 0.5 * height_width.y;\n" \
/* seen from steeply above or below, a wall shows its last layer, not its side */ \
"  float steep = flat_face ? 1.0 : smoothstep(0.75, 0.95, dot(to_camera, up));\n" \
/* an end layer shows both its top and its side, each as large as it is turned to the camera */ \
"  if (end_layer && !flat_face) {\n" \
"    float top_size = half_width * dot(to_camera, up);\n" \
"    steep = top_size / max(top_size + half_height * dot(to_camera, right), 1e-6);\n" \
"  }\n" \
"  vec4 wall = stack_light(eye_position, to_camera, up, right, half_height, half_width, pixels_per_mm);\n" \
"  vec4 surface = steep > 0.0 ? stack_light(eye_position, to_camera, right, up, half_width, half_height, pixels_per_mm) : vec4(0.0);\n" \
"  float pitch = mix(wall.w, surface.w, steep);\n" \
"  distant_gloss = vec4(flat_top ? mix(wall.z, surface.z, steep) : wall.z, 1.0 - smoothstep(GLOSS_FAR, GLOSS_NEAR, pitch), pitch, 1.0 / pixels_per_mm);\n" \
"  distant_face.y = mix(wall.y, surface.y, steep);\n" \
/* Until the extrusion is the whole box, its top slopes, and the start of it shows below the next extrusion even in */ \
/* an upright wall, up to here. It belongs to the side: with the light of the top, a strip this thin is a line in the */ \
/* few layers whose strip a pixel falls on. */ \
"  if (!flat_top) {\n" \
"    vec2 seen = vec2(half_height * dot(to_camera, right), half_width * dot(to_camera, up));\n" \
"    float missing = max(1.0 - distant_face.y, 0.02);\n" \
"    distant_face.z = missing * (seen.x + seen.y) / max(missing * seen.x + (2.0 - missing) * seen.y, 1e-6);\n" \
"  }\n" \
/* the translucent ones do not turn into the box, and have one light all over */ \
"  if (alpha < 1.0)\n" \
"    distant_lights = vec4(mix(wall.x, surface.x, steep));\n" \
"  else if (distant_face.y > 0.0)\n" \
"  {\n" \
/* how much of the top of a wall shows depends on its slope, and starts from an edge: it keeps some of its light */ \
/* across, which tells the slopes apart, but not all, as the pixels sample it at random */ \
"    vec3 top = vec3(world_light(eye_position, right), world_light(eye_position, up), world_light(eye_position, -right));\n" \
"    distant_lights = vec4(wall.x, flat_top ? surface.xxx : mix(top, vec3(0.5 * top.y + 0.25 * (top.x + top.z)), 0.5));\n" \
"  }\n" \
"}\n" \
/* How far the end of an extrusion goes on, outside of the turn, to meet the next one. offset: from the end, along */ \
/* the right of the line. */ \
"float distant_miter(float offset, float angle) {\n" \
"  return max(offset * sign(angle), 0.0) * tan(0.5 * min(abs(angle), 1.5));\n" \
"}\n"

#endif // VGCODE_SHADERDISTANTLAYERS_HPP
