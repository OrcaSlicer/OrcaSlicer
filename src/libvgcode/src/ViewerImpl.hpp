///|/ Copyright (c) Prusa Research 2023 Enrico Turri @enricoturri1966, Pavel Mikuš @Godrak
///|/
///|/ libvgcode is released under the terms of the AGPLv3 or higher
///|/
#ifndef VGCODE_VIEWERIMPL_HPP
#define VGCODE_VIEWERIMPL_HPP

#include "Settings.hpp"
#include "SegmentTemplate.hpp"
#include "OptionTemplate.hpp"
#include "../include/Types.hpp"
#include <vector>
#include <cstddef>
#include <cstdint>
#include <map>
#include <array>
#if VGCODE_ENABLE_COG_AND_TOOL_MARKERS
#include "CogMarker.hpp"
#include "ToolMarker.hpp"
#endif // VGCODE_ENABLE_COG_AND_TOOL_MARKERS
#include "../include/PathVertex.hpp"
#include "../include/ColorRange.hpp"
#include "../include/ColorPrint.hpp"
#include "Bitset.hpp"
#include "ViewRange.hpp"
#include "Layers.hpp"
#include "ExtrusionRoles.hpp"
#ifndef ENABLE_OPENGL_ES
#include "DistantColors.hpp"
#include "SegmentCulling.hpp"
#endif // ENABLE_OPENGL_ES

#include <string>
#include <optional>

namespace libvgcode {

struct GCodeInputData;

class ViewerImpl
{
public:
    ViewerImpl();
    ~ViewerImpl() { shutdown(); }
    ViewerImpl(const ViewerImpl& other) = delete;
    ViewerImpl(ViewerImpl&& other) = delete;
    ViewerImpl& operator = (const ViewerImpl& other) = delete;
    ViewerImpl& operator = (ViewerImpl&& other) = delete;

    //
    // Initialize shaders, uniform indices and segment geometry.
    //
    void init(const std::string& opengl_context_version);
    //
    // Release the resources used by the viewer.
    //
    void shutdown();
    //
    // Reset all caches and free gpu memory.
    //
    void reset();
    //
    // Setup all the variables used for visualization of the toolpaths
    // from the given gcode data.
    //
    void load(GCodeInputData&& gcode_data);

    //
    // Update the visibility property of toolpaths in dependence
    // of the current settings
    //
    void update_enabled_entities();
    //
    // Update the color of toolpaths in dependence of the current
    // view type and settings
    //
    void update_colors();
    void update_colors_texture();
#ifndef ENABLE_OPENGL_ES
    void update_distant_colors();
#endif // ENABLE_OPENGL_ES

    //
    // Render the toolpaths
    //
    void render(const Mat4x4& view_matrix, const Mat4x4& projection_matrix);
    void render_translucent(const Mat4x4& view_matrix, const Mat4x4& projection_matrix);
    bool has_translucent_toolpaths() const { return m_enabled_translucent_segments_count > 0; }
    //
    // ORCA: realistic view. Render the toolpaths as seen from the light, to fill the caller's
    // shadow map. Only depth matters here, so the caller masks colour writes; light_position
    // takes the place of the camera when the segment boxes are expanded, which gives their
    // silhouette as the light sees it.
    //
    void render_shadow_casters(const Mat4x4& view_matrix, const Mat4x4& projection_matrix, const Vec3& light_position);
    //
    // ORCA: realistic view. The shadow map the toolpaths sample, in the given texture unit.
    // intensity == 0, the default, turns the lookup off and restores the plain shading.
    //
    void set_shadow_map(int texture_unit, const Mat4x4& light_view_projection, float intensity, float texel_size);
    //
    // ORCA: tone applied to the shaded toolpaths, to pay back the light the lighting term,
    // the shadow and the SSAO pass each take off. 1.0/1.0, the default, is a no-op; the
    // caller decides which of the two it varies with the realistic view setting.
    //
    void set_tone(float exposure, float saturation);
    // ORCA: section view, see Viewer::set_clipping_plane()
    void set_clipping_plane(const std::array<float, 4>& plane) { m_clipping_plane = plane; }
    void set_light_top_dir(const Vec3& direction) { m_light_top_dir = direction; }
    void set_gloss(bool gloss) { m_gloss = gloss; }

    EViewType get_view_type() const { return m_settings.view_type; }
    void set_view_type(EViewType type);

    bool is_overhang_percentage() const { return m_settings.overhang_percentage; }
    void set_overhang_percentage(bool value);
    bool is_overhang_logarithmic() const { return m_settings.overhang_logarithmic; }
    void set_overhang_logarithmic(bool value);
    bool hides_overhang_supports() const { return m_settings.hide_overhang_supports; }
    void set_hide_overhang_supports(bool value);

    ETimeMode get_time_mode() const { return m_settings.time_mode; }
    void set_time_mode(ETimeMode mode);

    const Interval& get_layers_view_range() const { return m_layers.get_view_range(); }
    void set_layers_view_range(const Interval& range) { set_layers_view_range(range[0], range[1]); }
    void set_layers_view_range(Interval::value_type min, Interval::value_type max);

    bool is_top_layer_only_view_range() const { return m_settings.top_layer_only_view_range; }
    void toggle_top_layer_only_view_range();

    // ORCA: darken every layer the layer slider is not scrubbed to, so that only the inspected
    // one(s) - the top thumb's layer, the bottom thumb's layer, or both - stay at full
    // brightness. dim_previous_layers_brightness sets how dark the rest go, 1.0 = unchanged,
    // 0.0 = black
    bool is_dim_previous_layers() const { return m_settings.dim_previous_layers; }
    void set_dim_previous_layers(bool value);
    float get_dim_previous_layers_brightness() const { return m_settings.dim_previous_layers_brightness; }
    void set_dim_previous_layers_brightness(float value);
    void set_reduced_detail_mode(EReducedDetailMode mode);
    void set_reduced_detail_hide_infill(bool value);
    // draw from the reduced set; it is already built, so this is just a buffer binding
    void set_reduced_detail(bool value) {
#ifdef ENABLE_OPENGL_ES
        // no reduced set is built on OpenGL ES
        value = false;
#endif // ENABLE_OPENGL_ES
        m_settings.reduced_detail = value;
    }
    bool is_reduced_detail() const { return m_settings.reduced_detail; }
    // how far the whole end bands of the reduced set reach for a layer with infill, see Layers
    static constexpr std::size_t REDUCED_DETAIL_END_DEPTH = 8;
    Interval get_reduced_detail_whole_layers() const { return m_layers.get_whole_end_layers(REDUCED_DETAIL_END_DEPTH); }

    // ORCA: whether the filament colors keep their opacity, see get_vertex_alpha()
    bool is_translucent_filaments() const { return m_settings.translucent_filaments; }
    void set_translucent_filaments(bool value);

    // ORCA: see VGCODE_DISTANT_LAYERS_GLSL
    bool is_smooth_distant_layers() const { return m_settings.smooth_distant_layers; }
    void set_smooth_distant_layers(bool value);
    bool bind_layer_heights(int texture_unit, Vec3& origin, Vec3& cell_size);

    bool is_spiral_vase_mode() const { return m_settings.spiral_vase_mode; }

    std::vector<ETimeMode> get_time_modes() const;

    size_t get_layers_count() const { return m_layers.count(); }
    float get_layer_z(size_t layer_id) const { return m_layers.get_layer_z(layer_id); }
    std::vector<float> get_layers_zs() const { return m_layers.get_zs(); }

    size_t get_layer_id_at(float z) const { return m_layers.get_layer_id_at(z); }

    size_t get_used_extruders_count() const { return m_used_extruders.size(); }
    std::vector<uint8_t> get_used_extruders_ids() const;

    size_t get_color_prints_count(uint8_t extruder_id) const;
    std::vector<ColorPrint> get_color_prints(uint8_t extruder_id) const;

    AABox get_bounding_box(const std::vector<EMoveType>& types = {
        EMoveType::Retract, EMoveType::Unretract, EMoveType::Seam, EMoveType::ToolChange,
        EMoveType::ColorChange, EMoveType::PausePrint, EMoveType::CustomGCode, EMoveType::Travel,
        EMoveType::Wipe, EMoveType::Extrude }) const;
    AABox get_extrusion_bounding_box(const std::vector<EGCodeExtrusionRole>& roles = {
        EGCodeExtrusionRole::Perimeter, EGCodeExtrusionRole::ExternalPerimeter, EGCodeExtrusionRole::OverhangPerimeter,
        EGCodeExtrusionRole::InternalInfill, EGCodeExtrusionRole::SolidInfill, EGCodeExtrusionRole::TopSolidInfill,
        EGCodeExtrusionRole::Ironing, EGCodeExtrusionRole::BridgeInfill, EGCodeExtrusionRole::GapFill,
        EGCodeExtrusionRole::Skirt, EGCodeExtrusionRole::SupportMaterial, EGCodeExtrusionRole::SupportMaterialInterface,
        EGCodeExtrusionRole::WipeTower, EGCodeExtrusionRole::Custom,
        // ORCA
        EGCodeExtrusionRole::BottomSurface, EGCodeExtrusionRole::InternalBridgeInfill, EGCodeExtrusionRole::Brim,
        EGCodeExtrusionRole::SupportTransition, EGCodeExtrusionRole::Mixed
    }) const;

    bool is_option_visible(EOptionType type) const;
    void toggle_option_visibility(EOptionType type);

    bool is_extrusion_role_visible(EGCodeExtrusionRole role) const;
    bool is_extrusion_role_drawn(EGCodeExtrusionRole role) const { return m_settings.role_drawn(role); }
    void toggle_extrusion_role_visibility(EGCodeExtrusionRole role);

    const Interval& get_view_full_range() const { return m_view_range.get_full(); }
    const Interval& get_view_enabled_range() const { return m_view_range.get_enabled(); }
    const Interval& get_view_visible_range() const { return m_view_range.get_visible(); }
    void set_view_visible_range(Interval::value_type min, Interval::value_type max);

    size_t get_vertices_count() const { return m_vertices.size(); }
    const Vec3& get_layer_up() const { return m_layer_up; }
    const PathVertex& get_current_vertex() const { return get_vertex_at(get_current_vertex_id()); }
    size_t get_current_vertex_id() const { return static_cast<size_t>(m_view_range.get_visible()[1]); }
    const PathVertex& get_vertex_at(size_t id) const {
        return (id < m_vertices.size()) ? m_vertices[id] : PathVertex::DUMMY_PATH_VERTEX;
    }
    float get_estimated_time() const { return m_total_time[static_cast<size_t>(m_settings.time_mode)]; }
    float get_estimated_time_at(size_t id) const;
    Color get_vertex_color(const PathVertex& vertex) const;
    // the value the current view grades the vertex by, where it grades by one
    std::optional<float> get_vertex_value(const PathVertex& vertex) const;
    // how many layers of an interval find_extrusion_vertex() samples
    static constexpr std::size_t VERTEX_SAMPLE_LAYERS = 8;
    size_t find_extrusion_vertex(const Interval& layers, EGCodeExtrusionRole role, const XYBox& box) const;

    size_t get_extrusion_roles_count() const { return m_extrusion_roles.get_roles_count(); }
    std::vector<EGCodeExtrusionRole> get_extrusion_roles() const { return m_extrusion_roles.get_roles(); }
    float get_extrusion_role_estimated_time(EGCodeExtrusionRole role) const { return m_extrusion_roles.get_time(role, m_settings.time_mode); }

    size_t get_options_count() const { return m_options.size(); }
    const std::vector<EOptionType>& get_options() const { return m_options; }

    float get_travels_estimated_time() const { return m_travels_time[static_cast<size_t>(m_settings.time_mode)]; }
    std::vector<float> get_layers_estimated_times() const { return m_layers.get_times(m_settings.time_mode); }

    size_t get_tool_colors_count() const { return m_tool_colors.size(); }
    const PaletteWithAlpha& get_tool_colors() const { return m_tool_colors; }
    void set_tool_colors(const PaletteWithAlpha& colors);

    size_t get_color_print_colors_count() const { return m_color_print_colors.size(); }
    const PaletteWithAlpha& get_color_print_colors() const { return m_color_print_colors; }
    void set_color_print_colors(const PaletteWithAlpha& colors);

    const Color& get_extrusion_role_color(EGCodeExtrusionRole role) const;
    void set_extrusion_role_color(EGCodeExtrusionRole role, const Color& color);
    void reset_default_extrusion_roles_colors();

    const Color& get_option_color(EOptionType type) const;
    void set_option_color(EOptionType type, const Color& color);
    void reset_default_options_colors();

    const ColorRange& get_color_range(EViewType type) const;
    void set_color_range_palette(EViewType type, const Palette& palette);

    float get_travels_radius() const { return m_travels_radius; }
    void set_travels_radius(float radius);
    float get_wipes_radius() const { return m_wipes_radius; }
    void set_wipes_radius(float radius);

    size_t get_used_cpu_memory() const;
    size_t get_used_gpu_memory() const;

#if VGCODE_ENABLE_COG_AND_TOOL_MARKERS
    Vec3 get_cog_marker_position() const { return m_cog_marker.get_position(); }

    float get_cog_marker_scale_factor() const { return m_cog_marker_scale_factor; }
    void set_cog_marker_scale_factor(float factor) { m_cog_marker_scale_factor = std::max(factor, 0.001f); }

    const Vec3& get_tool_marker_position() const { return m_tool_marker.get_position(); }

    float get_tool_marker_offset_z() const { return m_tool_marker.get_offset_z(); }
    void set_tool_marker_offset_z(float offset_z) { m_tool_marker.set_offset_z(offset_z); }

    float get_tool_marker_scale_factor() const { return m_tool_marker_scale_factor; }
    void set_tool_marker_scale_factor(float factor) { m_tool_marker_scale_factor = std::max(factor, 0.001f); }

    const Color& get_tool_marker_color() const { return m_tool_marker.get_color(); }
    void set_tool_marker_color(const Color& color) { m_tool_marker.set_color(color); }

    float get_tool_marker_alpha() const { return m_tool_marker.get_alpha(); }
    void set_tool_marker_alpha(float alpha) { m_tool_marker.set_alpha(alpha); }
#endif // VGCODE_ENABLE_COG_AND_TOOL_MARKERS

private:
    //
    // Settings used to render the toolpaths
    //
    Settings m_settings;
    //
    // Detected layers
    //
    Layers m_layers;
    //
    // Detected extrusion roles
    //
    ExtrusionRoles m_extrusion_roles;
    //
    // Detected options
    //
    std::vector<EOptionType> m_options;
    //
    // Detected used extruders ids
    //
    std::map<uint8_t, std::vector<ColorPrint>> m_used_extruders;
    //
    // Vertices ranges for visualization
    //
    ViewRange m_view_range;
    //
    // Detected total moves times
    //
    std::array<float, TIME_MODES_COUNT> m_total_time{ 0.0f, 0.0f };
    //
    // Running sum of the vertex estimated times at each layer's first vertex, for each time mode,
    // so that get_estimated_time_at() only accumulates the vertices of one layer.
    //
    std::array<std::vector<float>, TIME_MODES_COUNT> m_layer_start_times;
    //
    // For each layer L, the index of the first vertex whose layer_id is >= L (m_vertices.size()
    // if there is none). Derived from the vertices, so it stays exact whatever order they arrive in.
    //
    std::vector<uint32_t> m_layer_first_vertex;
    //
    // ORCA: whether the layer ids never decrease along the vertices, so that each layer's vertices
    // follow m_layer_first_vertex. Not so for a print by object, whose layers start over per object.
    //
    bool m_layers_in_vertex_order{ false };
    //
    // Detected travel moves times
    //
    std::array<float, TIME_MODES_COUNT> m_travels_time{ 0.0f, 0.0f };
    //
    // Radius of cylinders used to render travel moves segments
    //
    float m_travels_radius{ DEFAULT_TRAVELS_RADIUS_MM };
    //
    // Radius of cylinders used to render wipe moves segments
    //
    float m_wipes_radius{ DEFAULT_WIPES_RADIUS_MM };
    //
    // Palette used to render extrusion roles
    //
    std::array<Color, size_t(EGCodeExtrusionRole::COUNT)> m_extrusion_roles_colors;
    //
    // Palette used to render options
    //
    std::array<Color, size_t(EOptionType::COUNT)> m_options_colors;

    bool m_initialized{ false };

    //
    // The OpenGL element used to represent all toolpath segments
    //
    SegmentTemplate m_segment_template;
    //
    // The OpenGL element used to represent all option markers
    //
    OptionTemplate m_option_template;
#if VGCODE_ENABLE_COG_AND_TOOL_MARKERS
    //
    // The OpenGL element used to represent the center of gravity
    //
    CogMarker m_cog_marker;
    float m_cog_marker_scale_factor{ 1.0f };
    //
    // The OpenGL element used to represent the tool nozzle
    //
    ToolMarker m_tool_marker;
    float m_tool_marker_scale_factor{ 1.0f };
#endif // VGCODE_ENABLE_COG_AND_TOOL_MARKERS
    //
    // cpu buffer to store vertices
    //
    std::vector<PathVertex> m_vertices;

    // Cache for the colors to reduce the need to recalculate colors of all the vertices.
    std::vector<ColorWithAlpha> m_vertices_colors;
#ifndef ENABLE_OPENGL_ES
    //
    // ORCA: the colors the layers of the mixed filaments make up from afar, once a view shows them
    //
    bool m_has_mixed_filaments{ false };
    std::optional<DistantColors> m_distant_colors;
#endif // ENABLE_OPENGL_ES
    // ORCA: the enabled segments list the translucent ones last, see update_enabled_entities().
    bool m_has_translucent_colors{ false };
    // in the visible range
    size_t m_enabled_translucent_segments_count{ 0 };

    //
    // Variables used for toolpaths visibiliity
    //
    BitSet<> m_valid_lines_bitset;
    //
    // Variables used for toolpaths coloring
    //
    std::optional<Settings> m_settings_used_for_ranges;
    ColorRange m_height_range;
    ColorRange m_width_range;
    // Orca: Fixed ranges keep percentage and angular overhang colors comparable across models.
    ColorRange m_overhang_percentage_range;
    ColorRange m_overhang_degree_range;
    ColorRange m_speed_range;
    ColorRange m_actual_speed_range;
    ColorRange m_fan_speed_range;
    ColorRange m_temperature_range;
    // ORCA: Add Pressure Advance visualization support
    ColorRange m_pressure_advance_range;
    // ORCA: Add Acceleration visualization support
    ColorRange m_acceleration_range;
    // ORCA: Add Jerk visualization support
    ColorRange m_jerk_range;
    ColorRange m_volumetric_rate_range;
    ColorRange m_actual_volumetric_rate_range;
    // Orca: Layer Time still has exactly two modes; the zero-safe logarithm is exclusive to Overhang.
    std::array<ColorRange, 2> m_layer_time_range{
        ColorRange(EColorRangeType::Linear), ColorRange(EColorRangeType::Logarithmic)
    };
    PaletteWithAlpha m_tool_colors;
    PaletteWithAlpha m_color_print_colors;
    //
    // OpenGL shaders ids
    //
    unsigned int m_segments_shader_id{ 0 };
    // ORCA: the segments shaders built with SECTION_VIEW, drawing the opaque segments while a section is on
    unsigned int m_segments_section_shader_id{ 0 };
    // ORCA: realistic view. Depth-only ribbons for the shadow caster pass, and the empty vertex array they draw with.
    unsigned int m_segments_caster_shader_id{ 0 };
    unsigned int m_segments_caster_vao_id{ 0 };
    unsigned int m_options_shader_id{ 0 };
#if VGCODE_ENABLE_COG_AND_TOOL_MARKERS
    unsigned int m_cog_marker_shader_id{ 0 };
    unsigned int m_tool_marker_shader_id{ 0 };
#endif // VGCODE_ENABLE_COG_AND_TOOL_MARKERS
    //
    // Caches for OpenGL uniforms id for segments shader 
    //
    // ORCA: the ones the shaded and the shadow caster programs share.
    struct SegmentsUniforms
    {
        int view_matrix{ -1 };
        int projection_matrix{ -1 };
        int camera_position{ -1 };
        int positions_tex{ -1 };
        int height_width_angle_tex{ -1 };
        int colors_tex{ -1 };
        int segment_index_tex{ -1 };
        int reverse_order{ -1 };
        int instances_count{ -1 };
        int first_instance{ -1 };
        int clipping_plane{ -1 };
        int layer_up{ -1 };

        void init(unsigned int shader_id);
    };
    // ORCA: the layers greyed or dimmed around the one the sliders show, in the segments and options shaders.
    struct LayerColorsUniforms
    {
        int lit_layers{ -1 };
        int grey_below_layer{ -1 };
        int dim_brightness{ -1 };
        int kept_vertex{ -1 };

        void init(unsigned int shader_id);
    };
    // ORCA: the uniforms only the shaded programs have.
    struct ShadedSegmentsUniforms : SegmentsUniforms
    {
        int shadow_map{ -1 };
        int shadow_light_vp{ -1 };
        int shadow_intensity{ -1 };
        int shadow_map_texel{ -1 };
        int exposure{ -1 };
        int saturation{ -1 };
        int light_top_dir{ -1 };
        int gloss{ -1 };
        // ORCA: distant layers
        int distant_viewport_height{ -1 };
        int end_layers{ -1 };
        LayerColorsUniforms layer_colors;
#ifndef ENABLE_OPENGL_ES
        int distant_color_tex{ -1 };
        int oit_pass{ -1 };
        int opaque_depth{ -1 };
        int front_depth{ -1 };
        int oit_depth_range{ -1 };
#endif // ENABLE_OPENGL_ES

        void init(unsigned int shader_id);
    };
    ShadedSegmentsUniforms m_uni_segments;
    ShadedSegmentsUniforms m_uni_segments_section;
    SegmentsUniforms m_uni_segments_caster;
    //
    // Caches for OpenGL uniforms id for options shader
    //
    int m_uni_options_view_matrix_id{ -1 };
    int m_uni_options_projection_matrix_id{ -1 };
    int m_uni_options_positions_tex_id{ -1 };
    int m_uni_options_height_width_angle_tex_id{ -1 };
    int m_uni_options_colors_tex_id{ -1 };
    int m_uni_options_segment_index_tex_id{ -1 };
    int m_uni_options_clipping_plane_id{ -1 };
    int m_uni_options_first_instance_id{ -1 };
    LayerColorsUniforms m_uni_options_layer_colors;
#if VGCODE_ENABLE_COG_AND_TOOL_MARKERS
    //
    // Caches for OpenGL uniforms id for cog marker shader 
    //
    int m_uni_cog_marker_world_center_position{ -1 };
    int m_uni_cog_marker_scale_factor{ -1 };
    int m_uni_cog_marker_view_matrix{ -1 };
    int m_uni_cog_marker_projection_matrix{ -1 };
    //
    // Caches for OpenGL uniforms id for tool marker shader 
    //
    int m_uni_tool_marker_world_origin{ -1 };
    int m_uni_tool_marker_scale_factor{ -1 };
    int m_uni_tool_marker_view_matrix{ -1 };
    int m_uni_tool_marker_projection_matrix{ -1 };
    int m_uni_tool_marker_color_base{ -1 };
#endif // VGCODE_ENABLE_COG_AND_TOOL_MARKERS

#ifdef ENABLE_OPENGL_ES
    class TextureData
    {
    public:
        void init(size_t vertices_count);
        void set_positions(const std::vector<Vec4>& positions);
        void set_heights_widths_angles(const std::vector<Vec4>& heights_widths_angles);
        void set_colors(const std::vector<ColorWithAlpha>& colors);
        // ORCA: sorted by opacity, each texture lists its opaque segments first, then its translucent ones.
        void set_enabled_segments(const std::vector<uint32_t>& enabled_segments, const std::vector<ColorWithAlpha>& colors, bool sort_by_opacity);
        void set_enabled_options(const std::vector<uint32_t>& enabled_options);
        void reset();
        size_t get_count() const { return m_count; }
        std::pair<unsigned int, size_t> get_positions_tex_id(size_t id) const;
        std::pair<unsigned int, size_t> get_heights_widths_angles_tex_id(size_t id) const;
        std::pair<unsigned int, size_t> get_colors_tex_id(size_t id) const;
        std::pair<unsigned int, size_t> get_enabled_segments_tex_id(size_t id) const;
        size_t get_enabled_translucent_segments_count(size_t id) const { return m_tex_ids[id].enabled_translucent_segments; }
        std::pair<unsigned int, size_t> get_enabled_options_tex_id(size_t id) const;

        size_t get_enabled_segments_count() const;
        size_t get_enabled_options_count() const;

        size_t max_texture_capacity() const { return m_width * m_height; }
        size_t get_used_gpu_memory() const;

    private:
        //
        // Texture width
        //
        size_t m_width{ 0 };
        //
        // Texture height
        //
        size_t m_height{ 0 };
        //
        // Count of textures
        //
        size_t m_count{ 0 };
        //
        // Caches for size of data sent to gpu, in bytes
        //
        size_t m_positions_size{ 0 };
        size_t m_height_width_angle_size{ 0 };
        size_t m_colors_size{ 0 };
        size_t m_enabled_segments_size{ 0 };
        size_t m_enabled_options_size{ 0 };

        struct TexIds
        {
            //
            // OpenGL texture to store positions
            //
            std::pair<unsigned int, size_t> positions{ 0, 0 };
            //
            // OpenGL texture to store heights, widths and angles
            //
            std::pair<unsigned int, size_t> heights_widths_angles{ 0, 0 };
            //
            // OpenGL texture to store colors
            //
            std::pair<unsigned int, size_t> colors{ 0, 0 };
            //
            // OpenGL texture to store enabled segments
            //
            std::pair<unsigned int, size_t> enabled_segments{ 0, 0 };
            size_t enabled_translucent_segments{ 0 };
            //
            // OpenGL texture to store enabled options
            //
            std::pair<unsigned int, size_t> enabled_options{ 0, 0 };
        };

        std::vector<TexIds> m_tex_ids;
    };

    TextureData m_texture_data;
#else
    //
    // OpenGL buffers to store positions
    //
    unsigned int m_positions_buf_id{ 0 };
    unsigned int m_positions_tex_id{ 0 };
    //
    // OpenGL buffers to store heights, widths and angles
    //
    unsigned int m_heights_widths_angles_buf_id{ 0 };
    unsigned int m_heights_widths_angles_tex_id{ 0 };
    //
    // OpenGL buffers to store colors
    //
    unsigned int m_colors_buf_id{ 0 };
    unsigned int m_colors_tex_id{ 0 };
    //
    // ORCA: OpenGL buffers to store the colors seen from afar, empty while they are those above
    //
    unsigned int m_distant_colors_buf_id{ 0 };
    unsigned int m_distant_colors_tex_id{ 0 };
    // ORCA: made by the first call to bind_layer_heights()
    unsigned int m_layer_heights_tex_id{ 0 };
    size_t m_layer_heights_tex_size{ 0 };
    Vec3 m_layer_heights_origin{ 0.0f, 0.0f, 0.0f };
    Vec3 m_layer_heights_cell_size{ 0.0f, 0.0f, 0.0f };
    //
    // ORCA: a part of an index buffer, first and count
    using IndexRange = std::array<size_t, 2>;
    //
    // OpenGL buffers to store enabled segments
    //
    unsigned int m_enabled_segments_buf_id{ 0 };
    unsigned int m_enabled_segments_tex_id{ 0 };
    //
    // OpenGL buffers to store enabled options
    //
    unsigned int m_enabled_options_buf_id{ 0 };
    unsigned int m_enabled_options_tex_id{ 0 };
    //
    // ORCA: the content of the two buffers above, which hold the whole print whatever the visible range, so that
    // moving a slider uploads nothing. The segments list the opaque ones, then the translucent ones, both in
    // print order. The ranges are the parts of them in the visible range.
    //
    std::vector<uint32_t> m_enabled_segments;
    size_t m_enabled_opaque_segments_count{ 0 };
    std::vector<uint32_t> m_enabled_options;
    IndexRange m_visible_opaque_segments{ 0, 0 };
    IndexRange m_visible_translucent_segments{ 0, 0 };
    IndexRange m_visible_options{ 0, 0 };
    SegmentCulling m_segment_culling;
    //
    // OpenGL buffers to store the reduced set drawn while Settings::reduced_detail is set
    //
    unsigned int m_enabled_segments_reduced_buf_id{ 0 };
    unsigned int m_enabled_segments_reduced_tex_id{ 0 };
    size_t m_enabled_segments_reduced_count{ 0 };
    // the reduced set lists its translucent segments last as the full one does
    size_t m_enabled_segments_reduced_translucent_count{ 0 };
    unsigned int m_enabled_options_reduced_buf_id{ 0 };
    unsigned int m_enabled_options_reduced_tex_id{ 0 };
    size_t m_enabled_options_reduced_count{ 0 };
    //
    // Caches for size of data sent to gpu, in bytes
    //
    size_t m_positions_tex_size{ 0 };
    size_t m_height_width_angle_tex_size{ 0 };
    size_t m_colors_tex_size{ 0 };
    size_t m_distant_colors_tex_size{ 0 };
    size_t m_enabled_segments_tex_size{ 0 };
    size_t m_enabled_options_tex_size{ 0 };
    size_t m_enabled_segments_reduced_tex_size{ 0 };
    size_t m_enabled_options_reduced_tex_size{ 0 };

    // The set the next draw reads from: the reduced one while dragging, if one is built.
    bool use_reduced_set() const { return m_settings.reduced_detail && m_settings.reduced_detail_mode != EReducedDetailMode::Off; }
    struct ActiveSet
    {
        unsigned int buf_id{ 0 };
        unsigned int tex_id{ 0 };
        IndexRange opaque{ 0, 0 };
        // the segments alone tell them apart
        IndexRange translucent{ 0, 0 };
    };
    ActiveSet active_segments() const {
        if (use_reduced_set()) {
            const size_t opaque_count = m_enabled_segments_reduced_count - m_enabled_segments_reduced_translucent_count;
            return { m_enabled_segments_reduced_buf_id, m_enabled_segments_reduced_tex_id, { 0, opaque_count },
                     { opaque_count, m_enabled_segments_reduced_translucent_count } };
        }
        return { m_enabled_segments_buf_id, m_enabled_segments_tex_id, m_visible_opaque_segments, m_visible_translucent_segments };
    }
    ActiveSet active_options() const {
        if (use_reduced_set())
            return { m_enabled_options_reduced_buf_id, m_enabled_options_reduced_tex_id, { 0, m_enabled_options_reduced_count } };
        return { m_enabled_options_buf_id, m_enabled_options_tex_id, m_visible_options };
    }
#endif // ENABLE_OPENGL_ES

    //
    // ORCA: realistic view. Shadow map state set by set_shadow_map(), consumed by the segments
    // shader. m_rendering_shadow_casters switches render_segments() to the depth-only program.
    //
    // Defaults past the four texture units render_segments() binds itself, so the sampler never
    // aliases one of the buffer textures before the owner of the map has said where it lives.
    int    m_shadow_map_texture_unit{ 4 };
    Mat4x4 m_shadow_light_vp{ 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f };
    float  m_shadow_intensity{ 0.0f };
    float  m_shadow_map_texel{ 0.0f };
    bool   m_rendering_shadow_casters{ false };

    //
    // ORCA: realistic view. Tone set by set_tone(), consumed by the segments shader.
    // The identity values leave the shading as it is outside realistic view.
    //
    float m_exposure{ 1.0f };
    float m_saturation{ 1.0f };
    // ORCA: the light the segments shader shades with, in eye space.
    Vec3 m_light_top_dir{ -0.4574957f, 0.4574957f, 0.7624929f };
    // ORCA: the untinted highlight of the filaments, see set_gloss()
    bool m_gloss{ true };

    // ORCA: section view
    std::array<float, 4> m_clipping_plane{ 0.0f, 0.0f, 0.0f, 1.0f };

    // ORCA: see GCodeInputData::layer_up
    Vec3 m_layer_up{ 0.0f, 0.0f, 1.0f };

    // ORCA: the depth range the weights of render_translucent_segments() span
    AABox m_extrusions_box{ Vec3{ 0.0f, 0.0f, 0.0f }, Vec3{ 0.0f, 0.0f, 0.0f } };
#ifndef ENABLE_OPENGL_ES
    //
    // ORCA: order independent transparency, see render_translucent_segments(). Single-sampled whatever
    // the canvas, see the design doc.
    //
    struct TranslucentTargets
    {
        unsigned int fbo{ 0 };
        unsigned int accum_tex{ 0 };
        unsigned int reveal_tex{ 0 };
        // the nearest translucent surface, kept out of the weighted mean of the others
        unsigned int front_tex{ 0 };
        // the depth of the opaque scene, which hides the translucent segments behind it
        unsigned int depth_tex{ 0 };
        // the depth of the nearest translucent surface, in front_depth_fbo
        unsigned int front_depth_tex{ 0 };
        unsigned int front_depth_fbo{ 0 };
        std::array<int, 2> size{ 0, 0 };
        bool unsupported{ false };

        // false when the targets cannot be made
        bool update(int width, int height);
        void release();
        size_t size_in_bytes() const;
    };
    TranslucentTargets m_translucent_targets;
    unsigned int m_translucent_composite_shader_id{ 0 };
    int m_uni_translucent_composite_accum_tex_id{ -1 };
    int m_uni_translucent_composite_reveal_tex_id{ -1 };
    int m_uni_translucent_composite_front_tex_id{ -1 };
    int m_uni_translucent_composite_origin_id{ -1 };
    // the segments shaders built with DEPTH_ONLY, drawing the depth of the nearest translucent surface
    unsigned int m_segments_depth_shader_id{ 0 };
    SegmentsUniforms m_uni_segments_depth;
    int m_uni_segments_depth_opaque_depth_id{ -1 };
    std::array<float, 2> m_oit_depth_range{ 0.0f, 1.0f };
#endif // ENABLE_OPENGL_ES
    // the pass of render_translucent_segments() render_segments() draws: 1 the depth of the nearest
    // translucent surface, 2 the accumulation, 0 neither
    int m_translucent_pass{ 0 };

    void apply_pending_updates();
    // ORCA: the vertices to draw, the last one excluded
    Interval get_drawn_vertices_range() const;
    // ORCA: the first of the visible layers, and the first of those at the top that nothing covers: the last one,
    // and where the visible moves end halfway through it, the one below as well
    Interval get_end_layers() const;
    // ORCA: finds the enabled entities in the visible range, once update_enabled_entities() has listed them
    void update_enabled_range();
    void update_view_full_range();
    void update_color_ranges();
    void update_heights_widths();
    uint8_t get_vertex_alpha(const PathVertex& v) const;
    // ORCA: translucent draws the segments whose color is translucent, otherwise the opaque ones, or all of them for the shadow casters.
    void render_segments(const Mat4x4& view_matrix, const Mat4x4& projection_matrix, const Vec3& camera_position, bool translucent = false);
    void render_options(const Mat4x4& view_matrix, const Mat4x4& projection_matrix);
    void render_translucent_segments(const Mat4x4& view_matrix, const Mat4x4& projection_matrix, const Vec3& camera_position);
    // ORCA: the program using uni must be current.
    void set_layer_colors(const LayerColorsUniforms& uni) const;
#if VGCODE_ENABLE_COG_AND_TOOL_MARKERS
    void render_cog_marker(const Mat4x4& view_matrix, const Mat4x4& projection_matrix);
    void render_tool_marker(const Mat4x4& view_matrix, const Mat4x4& projection_matrix);
#endif // VGCODE_ENABLE_COG_AND_TOOL_MARKERS
};

} // namespace libvgcode

#endif // VGCODE_VIEWERIMPL_HPP