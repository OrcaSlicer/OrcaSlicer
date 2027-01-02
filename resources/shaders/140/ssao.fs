#version 140

/**
 * SSAO Shader - GLSL 140 version with a slope-based occlusion test
 * Only darkens valleys/concave areas, ignores smooth variations
 */

uniform sampler2D color_texture;
uniform sampler2D depth_texture;
uniform vec2 inv_tex_size;
uniform float z_far;
// The pass has no normal target to read, so the surface normal is reconstructed from the depth
// buffer. inv_projection_matrix unprojects a pixel back into view space and up_view is world +Z
// expressed in view space, which is what tells a top surface from a wall.
uniform mat4 inv_projection_matrix;
uniform vec3 up_view;
// The height in mm of the layers of the toolpaths around each point, a cell size of 0 to take their
// relief as any other. The steps between layers a few pixels high are creases to this pass, which
// darkens some rows of pixels and not others. See docs/HLSD/distant-layers.md.
uniform sampler3D layer_heights;
uniform vec3 layer_heights_origin;
uniform vec3 layer_heights_cell_size;
uniform mat4 inv_view_matrix;
// The direction the layers are stacked along, in view space: up_view, but for the tilted layers of a belt print.
uniform vec3 layer_up_view;

in vec2 tex_coord;
out vec4 frag_color;

// Position of the given pixel in view space. Valid under both an orthographic and a perspective
// camera, unlike the depth linearization it replaces.
vec3 view_pos(ivec2 pixel)
{
    ivec2 p = clamp(pixel, ivec2(0), textureSize(depth_texture, 0) - 1);
    float d = texelFetch(depth_texture, p, 0).r;
    vec4 ndc = vec4((vec2(p) + 0.5) * inv_tex_size * 2.0 - 1.0, d * 2.0 - 1.0, 1.0);
    vec4 view = inv_projection_matrix * ndc;
    return view.xyz / view.w;
}

// Surface normal at the given pixel, from the forward differences of the reconstructed view
// position. It rings by a pixel across a depth discontinuity, which is acceptable here: the
// normal only weights the occlusion, nothing is shaded with it.
vec3 view_normal(ivec2 pixel, vec3 p)
{
    vec3 px = view_pos(pixel + ivec2(1, 0));
    vec3 py = view_pos(pixel + ivec2(0, 1));
    vec3 n = cross(px - p, py - p);
    float len = length(n);
    return (len > 1e-8) ? n / len : vec3(0.0, 0.0, 1.0);
}

// The height of the layers around the given position, 0 where there are none to smooth.
float get_layer_height(vec3 p)
{
    if (layer_heights_cell_size.x <= 0.0)
        return 0.0;
    vec3 cell = floor(((inv_view_matrix * vec4(p, 1.0)).xyz - layer_heights_origin) / layer_heights_cell_size);
    if (any(lessThan(cell, vec3(0.0))) || any(greaterThanEqual(cell, vec3(textureSize(layer_heights, 0)))))
        return 0.0;
    return texelFetch(layer_heights, ivec3(cell), 0).r;
}

// Whether the extrusions of a surface are too close on screen for their relief to be told from noise,
// 1, or wide enough for it to show, 0. n is the normal of the surface and width that of an extrusion.
float thin_extrusions(vec3 p, vec3 n, float layer_height, float width)
{
    bool ortho = inv_projection_matrix[2][3] == 0.0;
    float pixel_size = 2.0 * inv_tex_size.y * inv_projection_matrix[1][1] * (ortho ? 1.0 : -p.z);
    vec3 to_camera = ortho ? vec3(0.0, 0.0, 1.0) : normalize(-p);
    float up = dot(n, layer_up_view);
    float tilt = sqrt(max(1.0 - up * up, 0.0));
    // One layer after the other up a wall, further apart the more it slopes, until they are the lines
    // side by side of a top surface.
    float spacing = min(layer_height / max(tilt, 1e-3), width);
    // How much of it the view leaves: along the slope, or on a top surface, whose lines may run in any
    // direction, along the one it shortens the most.
    float along = dot(to_camera, layer_up_view - up * n) / max(tilt, 1e-3);
    float shown = mix(abs(dot(n, to_camera)), sqrt(max(1.0 - along * along, 0.0)), smoothstep(0.2, 0.4, tilt));
    return 1.0 - smoothstep(4.0, 6.0, spacing * shown / pixel_size);
}

// The direction of the surface between two opposite neighbours, given from the centre. One of them
// may lie on something else in front or behind: it goes no further off the line of the other than relief.
vec3 tangent(vec3 a, vec3 b, float relief)
{
    float slope = abs(a.z) < abs(b.z) ? a.z : -b.z;
    return vec3(a.xy - b.xy, clamp(a.z, slope - relief, slope + relief) + clamp(-b.z, slope - relief, slope + relief));
}

void main()
{
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    vec3 color = texture(color_texture, tex_coord).rgb;

    // Nothing was drawn here: occluding the background would only darken the gradient, and its
    // reconstructed normal is degenerate anyway.
    if (texelFetch(depth_texture, pixel, 0).r >= 0.9999) {
        frag_color = vec4(color, 1.0);
        return;
    }

    vec3 center_pos = view_pos(pixel);
    float center_depth = -center_pos.z;
    vec3 normal_center = view_normal(pixel, center_pos);

    // Adaptive radius in pixel space
    int radius = int(mix(2.0, 4.0, center_depth / z_far));

    // Optimized sampling pattern
    const int SAMPLE_COUNT = 12;
    const ivec2 offsets[SAMPLE_COUNT] = ivec2[](
        ivec2(1, 0),  ivec2(-1, 0),  ivec2(0, 1),  ivec2(0, -1),
        ivec2(1, 1),  ivec2(-1, 1),  ivec2(1, -1), ivec2(-1, -1),
        ivec2(2, 0),  ivec2(-2, 0),  ivec2(0, 2),  ivec2(0, -2)
    );

    // Occlusion is a slope, not a depth difference: the sine of the angle a neighbour subtends
    // above the centre's tangent plane. A raw difference depends on camera distance and zoom,
    // so no fixed thresholds suit both a 0.2 mm layer step and a 5 mm overhang.
    const float SLOPE_MIN = 0.08;   // ~5 degrees, above the depth-buffer noise of a flat surface
    const float SLOPE_MAX = 0.60;   // ~37 degrees, a full crease

    vec3 deltas[SAMPLE_COUNT];
    for (int i = 0; i < SAMPLE_COUNT; i++) {
        // No edge rejection: view_pos clamps, giving a near-zero delta and no occlusion.
        // Rejecting one side only would bias the denominator against the other.
        deltas[i] = view_pos(pixel + offsets[i] * radius) - center_pos;
    }

    // Over thin extrusions, the surface is the one they form together, taken from the neighbours several
    // of them away, and what rises out of it by less than an extrusion is their relief.
    float relief = 0.0;
    float layer_height = get_layer_height(center_pos);
    if (layer_height > 0.0) {
        float width = max(0.5, 2.5 * layer_height);
        vec3 tx = tangent(deltas[0], deltas[1], width) + tangent(deltas[8], deltas[9], width);
        vec3 ty = tangent(deltas[2], deltas[3], width) + tangent(deltas[10], deltas[11], width);
        vec3 n = cross(tx, ty);
        if (dot(n, n) > 1e-12) {
            n = normalize(n);
            float thin = thin_extrusions(center_pos, n, layer_height, width);
            relief = thin * width;
            normal_center = normalize(mix(normal_center, n, thin));
        }
    }

    // Calculate upward-facing factor (Z-up coordinate system)
    float up_factor = clamp(dot(normal_center, up_view), 0.0, 1.0);

    float occlusion = 0.0;

    for (int i = 0; i < SAMPLE_COUNT; i++) {
        vec3 delta = deltas[i];
        float dist = length(delta);
        // How far the neighbour rises towards the viewer out of the centre's tangent plane. A
        // flat surface gives ~0 whatever its orientation, so this also subsumes the separate
        // planar test the normals were compared for.
        float rise = (dist > 1e-6) ? (dot(delta, normal_center) - relief) / dist : 0.0;
        
        float contribution = 0.0;
        if (rise > SLOPE_MIN) {
            // Abrupt mapping with power curve
            contribution = (rise - SLOPE_MIN) / (SLOPE_MAX - SLOPE_MIN);
            contribution = clamp(contribution, 0.0, 1.0);
            contribution = pow(contribution, 2.0);  // Steeper curve for sharper transition
        }
        
        occlusion += contribution;
    }

    // Calculate ambient occlusion factor with higher base intensity
    float ao_factor = 1.0 - (occlusion / float(SAMPLE_COUNT)) * 0.6;

    // Keep bright areas clean (higher minimum for upward-facing surfaces). The old 0.85 floor
    // and 1.15 boost were set when up_factor came from the colour buffer and read ~0; with a
    // real normal they capped a top surface at 2% darkening, which hid the AO entirely.
    float ao_min = mix(0.45, 0.70, up_factor);
    occlusion = clamp(ao_factor, ao_min, 1.0);

    frag_color = vec4(color * occlusion, 1.0);
}
