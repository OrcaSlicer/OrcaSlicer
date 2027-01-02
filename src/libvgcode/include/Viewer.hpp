///|/ Copyright (c) Prusa Research 2023 Enrico Turri @enricoturri1966, Pavel Mikuš @Godrak
///|/
///|/ libvgcode is released under the terms of the AGPLv3 or higher
///|/
#ifndef VGCODE_VIEWER_HPP
#define VGCODE_VIEWER_HPP

#include "Types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace libvgcode {

class ViewerImpl;
struct GCodeInputData;
struct PathVertex;
class ColorRange;
struct ColorPrint;

class Viewer
{
public:
    Viewer();
    ~Viewer();
    Viewer(const Viewer& other) = delete;
    Viewer(Viewer&& other) = delete;
    Viewer& operator = (const Viewer& other) = delete;
    Viewer& operator = (Viewer&& other) = delete;

    //
    // Initialize the viewer.
    // Param opengl_context_version must be the string returned by glGetString(GL_VERSION).
    // This method must be called after a valid OpenGL context has been already created
    // and before calling any other method of the viewer.
    // Throws an std::runtime_error exception if:
    // * the method is called before creating an OpenGL context
    // * the created OpenGL context does not support OpenGL 3.2 or greater
    // * when using OpenGL ES, the created OpenGL ES context does not support OpenGL ES 2.0 or greater
    // * any of the shaders fails to compile
    //
    void init(const std::string& opengl_context_version);
    //
    // Release the resources used by the viewer.
    // This method must be called before releasing the OpenGL context if the viewer
    // goes out of scope after releasing it.
    //
    void shutdown();
    //
    // Reset the contents of the viewer.
    // Automatically called by load() method.
    //
    void reset();
    //
    // Setup the viewer content from the given data.
    // See: GCodeInputData
    //
    void load(GCodeInputData&& gcode_data);
    //
    // Render the toolpaths according to the current settings and
    // using the given camera matrices.
    //
    void render(const Mat4x4& view_matrix, const Mat4x4& projection_matrix);
    //
    // ORCA: render() leaves out the toolpaths of translucent filaments, which this draws over
    // the scene afterwards, so that the caller can shade the opaque scene in between.
    //
    void render_translucent(const Mat4x4& view_matrix, const Mat4x4& projection_matrix);
    //
    // ORCA: whether the last render() left out any toolpaths for render_translucent() to draw.
    //
    bool has_translucent_toolpaths() const;
    //
    // ORCA: realistic view. Render the toolpaths as seen from the light, to fill the caller's
    // shadow map. Depth only - the caller masks colour writes and owns the framebuffer.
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
    //
    // ORCA: section view. Cuts away where dot(plane, (x, y, z, 1)) < 0; { 0, 0, 0, 1 } keeps all.
    //
    void set_clipping_plane(const std::array<float, 4>& plane);
    //
    // ORCA: direction to the top light in eye space, shading the toolpaths and biasing their shadow lookup.
    //
    void set_light_top_dir(const Vec3& direction);
    //
    // ORCA: whether the filaments catch an untinted highlight, on by default; the caller ties it to the realistic
    // view and its glossy toolpaths setting.
    //
    void set_gloss(bool gloss);

    //
    // ************************************************************************
    // Settings
    // The following methods can be used to query/customize the parameters
    // used to render the toolpaths.
    // ************************************************************************
    //

    //
    // View type
    // See: EViewType
    //
    EViewType get_view_type() const;
    void set_view_type(EViewType type);
    // Orca: Select percentage coloring and legend units for Overhang; false uses angles from vertical.
    bool is_overhang_percentage() const;
    void set_overhang_percentage(bool value);
    // Orca: Apply a zero-safe logarithmic scale to Overhang colors and legend stops in either unit mode.
    bool is_overhang_logarithmic() const;
    void set_overhang_logarithmic(bool value);
    bool hides_overhang_supports() const;
    void set_hide_overhang_supports(bool value);
    //
    // Time mode
    // See: ETimeMode
    //
    ETimeMode get_time_mode() const;
    void set_time_mode(ETimeMode mode);
    //
    // Top layer only
    // Whether or not the visible range is limited to the current top layer only.
    //
    bool is_top_layer_only_view_range() const;
    //
    // Toggle the top layer only state.
    //
    void toggle_top_layer_only_view_range();
    //
    // Dim previous layers (ORCA)
    // Whether the layers the layer slider is not scrubbed to are rendered darkened while
    // showing less than the full print, so only the inspected layer(s) are at full brightness.
    // How bright those darkened layers are rendered, 1.0 = unchanged, 0.0 = black.
    //
    bool is_dim_previous_layers() const;
    void set_dim_previous_layers(bool value);
    float get_dim_previous_layers_brightness() const;
    void set_dim_previous_layers_brightness(float value);
    //
    // The reduced set drawn while the user drags: what the mode keeps, and always the layers at the
    // bottom and top of the visible range. While a mode is set it is built alongside the full set,
    // so set_reduced_detail() rebuilds nothing. Ignored on the OpenGL ES path.
    //
    void set_reduced_detail_mode(EReducedDetailMode mode);
    // Whether the shell mode hides the infill roles; off for a profile that leaves them on the
    // surface, with no top or bottom shell or no walls.
    void set_reduced_detail_hide_infill(bool value);
    void set_reduced_detail(bool value);
    bool is_reduced_detail() const;
    // The layers the reduced set draws whole at the ends of the visible layer range: every layer of
    // the range up to [0], and from [1] on. Each end reaches the nearest layer with infill, so that
    // a solid cut between the two shows its cap under infill, as the print shows its inside.
    Interval get_reduced_detail_whole_layers() const;
    //
    // Translucent filaments (ORCA)
    // Whether the filament colors keep their opacity, or are all drawn opaque.
    //
    bool is_translucent_filaments() const;
    void set_translucent_filaments(bool value);
    //
    // Distant layers (ORCA)
    // Whether layers too thin on screen to be told apart are shaded as the smooth surface they
    // make up, in place of the moire they would show.
    //
    bool is_smooth_distant_layers() const;
    void set_smooth_distant_layers(bool value);
    //
    // Bind to the given texture unit a 3D texture of how high the layers are around each point of the print, 0 where
    // there are none, for a pass that has to tell them from the shape of the model. origin is the corner of its first
    // cell. Returns false when the distant layers are not smooth or there are no toolpaths.
    //
    bool bind_layer_heights(int texture_unit, Vec3& origin, Vec3& cell_size);
    //
    // Returns true if the given option is visible.
    //
    bool is_option_visible(EOptionType type) const;
    //
    // Toggle the visibility state of the given option.
    //
    void toggle_option_visibility(EOptionType type);
    //
    // Returns true if the given extrusion role is visible.
    //
    bool is_extrusion_role_visible(EGCodeExtrusionRole role) const;
    // Orca: Returns true if the given extrusion role is drawn: visible, and not filtered out of the Overhang view by
    // Hide supports, which leaves the visibility state alone.
    bool is_extrusion_role_drawn(EGCodeExtrusionRole role) const;
    //
    // Toggle the visibility state of the given extrusion role.
    //
    void toggle_extrusion_role_visibility(EGCodeExtrusionRole role);
    //
    // Return the color used to render the given extrusion rols.
    //
    const Color& get_extrusion_role_color(EGCodeExtrusionRole role) const;
    //
    // Set the color used to render the given extrusion role.
    //
    void set_extrusion_role_color(EGCodeExtrusionRole role, const Color& color);
    //
    // Reset the colors used to render the extrusion roles to the default value.
    //
    void reset_default_extrusion_roles_colors();
    //
    // Return the color used to render the given option.
    //
    const Color& get_option_color(EOptionType type) const;
    //
    // Set the color used to render the given option.
    //
    void set_option_color(EOptionType type, const Color& color);
    //
    // Reset the colors used to render the options to the default value.
    //
    void reset_default_options_colors();
    //
    // Return the count of colors in the palette used to render
    // the toolpaths when the view type is EViewType::Tool.
    //
    size_t get_tool_colors_count() const;
    //
    // Return the palette used to render the toolpaths when
    // the view type is EViewType::Tool.
    //
    const PaletteWithAlpha& get_tool_colors() const;
    //
    // Set the palette used to render the toolpaths when
    // the view type is EViewType::Tool with the given one.
    //
    void set_tool_colors(const PaletteWithAlpha& colors);
    //
    // Return the count of colors in the palette used to render
    // the toolpaths when the view type is EViewType::ColorPrint.
    //
    size_t get_color_print_colors_count() const;
    //
    // Return the palette used to render the toolpaths when
    // the view type is EViewType::ColorPrint.
    //
    const PaletteWithAlpha& get_color_print_colors() const;
    //
    // Set the palette used to render the toolpaths when
    // the view type is EViewType::ColorPrint with the given one.
    //
    void set_color_print_colors(const PaletteWithAlpha& colors);
    //
    // Get the color range for the given view type.
    // Valid view types are:
    // EViewType::Height
    // EViewType::Width
    // Orca: EViewType::Overhang returns the fixed range for the selected units.
    // EViewType::Speed
    // EViewType::ActualSpeed
    // EViewType::FanSpeed
    // EViewType::Temperature
    // ORCA: Add Pressure Advance visualization support
    // EViewType::PressureAdvance
    // ORCA: Add Acceleration visualization support
    // EViewType::Acceleration
    // ORCA: Add Jerk visualization support
    // EViewType::Jerk
    // EViewType::VolumetricFlowRate
    // EViewType::ActualVolumetricFlowRate
    // EViewType::LayerTimeLinear
    // EViewType::LayerTimeLogarithmic
    //
    const ColorRange& get_color_range(EViewType type) const;
    //
    // Set the palette for the color range corresponding to the given view type
    // with the given value.
    // Valid view types are:
    // EViewType::Height
    // EViewType::Width
    // Orca: EViewType::Overhang applies the palette to both angular and percentage ranges.
    // EViewType::Speed
    // EViewType::ActualSpeed
    // EViewType::FanSpeed
    // EViewType::Temperature
    // ORCA: Add Pressure Advance visualization support
    // EViewType::PressureAdvance
    // ORCA: Add Acceleration visualization support
    // EViewType::Acceleration
    // ORCA: Add Jerk visualization support
    // EViewType::Jerk
    // EViewType::VolumetricFlowRate
    // EViewType::ActualVolumetricFlowRate
    // EViewType::LayerTimeLinear
    // EViewType::LayerTimeLogarithmic
    //
    void set_color_range_palette(EViewType type, const Palette& palette);
    //
    // Get the radius, in mm, of the cylinders used to render the travel moves.
    //
    float get_travels_radius() const;
    //
    // Set the radius, in mm, of the cylinders used to render the travel moves.
    // Radius is clamped to [MIN_TRAVELS_RADIUS_MM..MAX_TRAVELS_RADIUS_MM]
    //
    void set_travels_radius(float radius);
    //
    // Get the radius, in mm, of the cylinders used to render the wipe moves.
    //
    float get_wipes_radius() const;
    //
    // Set the radius, in mm, of the cylinders used to render the wipe moves.
    // Radius is clamped to [MIN_WIPES_RADIUS_MM..MAX_WIPES_RADIUS_MM]
    //
    void set_wipes_radius(float radius);
    //
    // Return the count of detected layers.
    //
    size_t get_layers_count() const;
    //
    // Return the current visible layers range.
    //
    const Interval& get_layers_view_range() const;
    //
    // Set the current visible layers range with the given interval.
    // Values are clamped to [0..get_layers_count() - 1].
    //
    void set_layers_view_range(const Interval& range);
    //
    // Set the current visible layers range with the given min and max values.
    // Values are clamped to [0..get_layers_count() - 1].
    //
    void set_layers_view_range(Interval::value_type min, Interval::value_type max);
    //
    // Return the current visible range.
    // Three ranges are defined: full, enabled and visible.
    // For all of them the range endpoints represent:
    // [0] -> min vertex id
    // [1] -> max vertex id
    // Full is the range of vertices that could potentially be visualized accordingly to the current settings.
    // Enabled is the part of the full range that is selected for visualization accordingly to the current settings.
    // Visible is the part of the enabled range that is actually visualized accordingly to the current settings.
    // 
    const Interval& get_view_visible_range() const;
    //
    // Set the current visible range.
    // Values are clamped to the current view enabled range;
    // 
    void set_view_visible_range(Interval::value_type min, Interval::value_type max);
    //
    // Return the current full range.
    //
    const Interval& get_view_full_range() const;
    //
    // Return the current enabled range.
    //
    const Interval& get_view_enabled_range() const;

    //
    // ************************************************************************
    // Property getters
    // The following methods can be used to query detected properties.
    // ************************************************************************
    //

    //
    // Spiral vase mode
    // Whether or not the gcode was generated with spiral vase mode enabled.
    // See: GCodeInputData
    //
    bool is_spiral_vase_mode() const;
    //
    // Return the z of the layer with the given id
    // or 0.0f if the id does not belong to [0..get_layers_count() - 1].
    //
    float get_layer_z(size_t layer_id) const;
    //
    // Return the list of zs of the detected layers.
    //
    std::vector<float> get_layers_zs() const;
    //
    // Return the id of the layer closest to the given z.
    //
    size_t get_layer_id_at(float z) const;
    //
    // Return the count of detected used extruders.
    //
    size_t get_used_extruders_count() const;
    //
    // Return the list of ids of the detected used extruders.
    //
    std::vector<uint8_t> get_used_extruders_ids() const;
    //
    // Return the list of detected time modes.
    //
    std::vector<ETimeMode> get_time_modes() const;
    //
    // Return the count of vertices used to render the toolpaths
    //
    size_t get_vertices_count() const;
    //
    // ORCA: Return the unit vector the layers are stacked along, see GCodeInputData::layer_up.
    //
    const Vec3& get_layer_up() const;
    //
    // Return the vertex pointed by the max value of the view visible range
    //
    const PathVertex& get_current_vertex() const;
    //
    // Return the index of vertex pointed by the max value of the view visible range
    //
    size_t get_current_vertex_id() const;
    //
    // Return the vertex at the given index
    //
    const PathVertex& get_vertex_at(size_t id) const;
    //
    // Return the total estimated time, in seconds, using the current time mode.
    //
    float get_estimated_time() const;
    //
    // Return the estimated time, in seconds, at the vertex with the given index
    // using the current time mode.
    //
    float get_estimated_time_at(size_t id) const;
    //
    // Return the color used to render the given vertex with the current settings.
    //
    Color get_vertex_color(const PathVertex& vertex) const;
    //
    // Return the index of the extrusion vertex of the given role that stands for the given
    // layers in the current view, or get_vertices_count() if they have none. Where the view
    // grades by a value, it is the length-weighted median of that value over the role's
    // extrusions in up to eight layers spread over the interval; elsewhere the first one.
    // Only the extrusions that end inside the box, in the XY plane, are considered.
    //
    size_t find_extrusion_vertex(const Interval& layers, EGCodeExtrusionRole role, const XYBox& box = XYBox()) const;
    //
    // Return the count of detected extrusion roles
    //
    size_t get_extrusion_roles_count() const;
    //
    // Return the list of detected extrusion roles
    //
    std::vector<EGCodeExtrusionRole> get_extrusion_roles() const;
    //
    // Return the count of detected options.
    //
    size_t get_options_count() const;
    //
    // Return the list of detected options.
    //
    const std::vector<EOptionType>& get_options() const;
    //
    // Return the count of detected color prints.
    //
    size_t get_color_prints_count(uint8_t extruder_id) const;
    //
    // Return the list of detected color prints.
    //
    std::vector<ColorPrint> get_color_prints(uint8_t extruder_id) const;
    //
    // Return the estimated time for the given role and the current time mode.
    //
    float get_extrusion_role_estimated_time(EGCodeExtrusionRole role) const;
    //
    // Return the estimated time for the travel moves and the current time mode.
    //
    float get_travels_estimated_time() const;
    //
    // Return the list of layers time for the current time mode.
    //
    std::vector<float> get_layers_estimated_times() const;
    //
    // Return the axes aligned bounding box containing all the given types.
    //
    AABox get_bounding_box(const std::vector<EMoveType>& types = {
        EMoveType::Retract, EMoveType::Unretract, EMoveType::Seam, EMoveType::ToolChange,
        EMoveType::ColorChange, EMoveType::PausePrint, EMoveType::CustomGCode, EMoveType::Travel,
        EMoveType::Wipe, EMoveType::Extrude }) const;
    //
    // Return the axes aligned bounding box containing all the extrusions with the given roles.
    //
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
    //
    // Return the size of the used cpu memory, in bytes
    //
    size_t get_used_cpu_memory() const;
    //
    // Return the size of the used gpu memory, in bytes
    //
    size_t get_used_gpu_memory() const;

#if VGCODE_ENABLE_COG_AND_TOOL_MARKERS
    //
    // Returns the position of the center of gravity of the toolpaths.
    // It does not take in account extrusions of type:
    // Skirt
    // Support Material
    // Support Material Interface
    // WipeTower
    // Custom
    //
    Vec3 get_cog_position() const;

    float get_cog_marker_scale_factor() const;
    void set_cog_marker_scale_factor(float factor);

    const Vec3& get_tool_marker_position() const;

    float get_tool_marker_offset_z() const;
    void set_tool_marker_offset_z(float offset_z);

    float get_tool_marker_scale_factor() const;
    void set_tool_marker_scale_factor(float factor);

    const Color& get_tool_marker_color() const;
    void set_tool_marker_color(const Color& color);

    float get_tool_marker_alpha() const;
    void set_tool_marker_alpha(float alpha);
#endif // VGCODE_ENABLE_COG_AND_TOOL_MARKERS

private:
    ViewerImpl* m_impl{ nullptr };
};

} // namespace libvgcode

#endif // VGCODE_VIEWER_HPP
