///|/ Copyright (c) Prusa Research 2023 Enrico Turri @enricoturri1966, Pavel Mikuš @Godrak
///|/
///|/ libvgcode is released under the terms of the AGPLv3 or higher
///|/
#include "../include/Viewer.hpp"
#include "ViewerImpl.hpp"
#include <array>
#include <string>
#include <utility>
#include "../include/Types.hpp"
#include <cstddef>
#include <memory>
#include <vector>
#include <cstdint>

namespace libvgcode {

Viewer::Viewer()
{
    m_impl = new ViewerImpl();
}

Viewer::~Viewer()
{
    delete m_impl;
}

void Viewer::init(const std::string& opengl_context_version)
{
    m_impl->init(opengl_context_version);
}

void Viewer::shutdown()
{
    m_impl->shutdown();
}

void Viewer::reset()
{
    m_impl->reset();
}

void Viewer::load(GCodeInputData&& gcode_data)
{
    m_impl->load(std::move(gcode_data));
}

void Viewer::render(const Mat4x4& view_matrix, const Mat4x4& projection_matrix)
{
    m_impl->render(view_matrix, projection_matrix);
}

void Viewer::render_translucent(const Mat4x4& view_matrix, const Mat4x4& projection_matrix)
{
    m_impl->render_translucent(view_matrix, projection_matrix);
}

bool Viewer::has_translucent_toolpaths() const
{
    return m_impl->has_translucent_toolpaths();
}

void Viewer::render_shadow_casters(const Mat4x4& view_matrix, const Mat4x4& projection_matrix, const Vec3& light_position)
{
    m_impl->render_shadow_casters(view_matrix, projection_matrix, light_position);
}

void Viewer::set_shadow_map(int texture_unit, const Mat4x4& light_view_projection, float intensity, float texel_size)
{
    m_impl->set_shadow_map(texture_unit, light_view_projection, intensity, texel_size);
}

void Viewer::set_light_top_dir(const Vec3& direction)
{
    m_impl->set_light_top_dir(direction);
}

void Viewer::set_gloss(bool gloss)
{
    m_impl->set_gloss(gloss);
}

void Viewer::set_tone(float exposure, float saturation)
{
    m_impl->set_tone(exposure, saturation);
}

void Viewer::set_clipping_plane(const std::array<float, 4>& plane)
{
    m_impl->set_clipping_plane(plane);
}

EViewType Viewer::get_view_type() const
{
    return m_impl->get_view_type();
}

void Viewer::set_view_type(EViewType type)
{
    m_impl->set_view_type(type);
}

bool Viewer::hides_overhang_supports() const
{
    return m_impl->hides_overhang_supports();
}

void Viewer::set_hide_overhang_supports(bool value)
{
    m_impl->set_hide_overhang_supports(value);
}

bool Viewer::is_overhang_percentage() const
{
    return m_impl->is_overhang_percentage();
}

void Viewer::set_overhang_percentage(bool value)
{
    m_impl->set_overhang_percentage(value);
}

bool Viewer::is_overhang_logarithmic() const
{
    return m_impl->is_overhang_logarithmic();
}

void Viewer::set_overhang_logarithmic(bool value)
{
    m_impl->set_overhang_logarithmic(value);
}

ETimeMode Viewer::get_time_mode() const
{
    return m_impl->get_time_mode();
}

void Viewer::set_time_mode(ETimeMode mode)
{
    m_impl->set_time_mode(mode);
}

bool Viewer::is_top_layer_only_view_range() const
{
    return m_impl->is_top_layer_only_view_range();
}

void Viewer::toggle_top_layer_only_view_range()
{
    m_impl->toggle_top_layer_only_view_range();
}

bool Viewer::is_dim_previous_layers() const
{
    return m_impl->is_dim_previous_layers();
}

void Viewer::set_dim_previous_layers(bool value)
{
    m_impl->set_dim_previous_layers(value);
}

float Viewer::get_dim_previous_layers_brightness() const
{
    return m_impl->get_dim_previous_layers_brightness();
}

void Viewer::set_dim_previous_layers_brightness(float value)
{
    m_impl->set_dim_previous_layers_brightness(value);
}

bool Viewer::is_translucent_filaments() const
{
    return m_impl->is_translucent_filaments();
}

void Viewer::set_translucent_filaments(bool value)
{
    m_impl->set_translucent_filaments(value);
}

void Viewer::set_reduced_detail_mode(EReducedDetailMode mode)
{
    m_impl->set_reduced_detail_mode(mode);
}

void Viewer::set_reduced_detail_hide_infill(bool value)
{
    m_impl->set_reduced_detail_hide_infill(value);
}

void Viewer::set_reduced_detail(bool value)
{
    m_impl->set_reduced_detail(value);
}

bool Viewer::is_reduced_detail() const
{
    return m_impl->is_reduced_detail();
}

Interval Viewer::get_reduced_detail_whole_layers() const
{
    return m_impl->get_reduced_detail_whole_layers();
}

bool Viewer::is_option_visible(EOptionType type) const
{
    return m_impl->is_option_visible(type);
}

void Viewer::toggle_option_visibility(EOptionType type)
{
    m_impl->toggle_option_visibility(type);
}

bool Viewer::is_extrusion_role_visible(EGCodeExtrusionRole role) const
{
    return m_impl->is_extrusion_role_visible(role);
}

bool Viewer::is_extrusion_role_drawn(EGCodeExtrusionRole role) const
{
    return m_impl->is_extrusion_role_drawn(role);
}

void Viewer::toggle_extrusion_role_visibility(EGCodeExtrusionRole role)
{
    m_impl->toggle_extrusion_role_visibility(role);
}

const Color& Viewer::get_extrusion_role_color(EGCodeExtrusionRole role) const
{
    return m_impl->get_extrusion_role_color(role);
}

void Viewer::set_extrusion_role_color(EGCodeExtrusionRole role, const Color& color)
{
    m_impl->set_extrusion_role_color(role, color);
}

void Viewer::reset_default_extrusion_roles_colors()
{
    m_impl->reset_default_extrusion_roles_colors();
}

const Color& Viewer::get_option_color(EOptionType type) const
{
    return m_impl->get_option_color(type);
}

void Viewer::set_option_color(EOptionType type, const Color& color)
{
    m_impl->set_option_color(type, color);
}

void Viewer::reset_default_options_colors()
{
    m_impl->reset_default_options_colors();
}

size_t Viewer::get_tool_colors_count() const
{
    return m_impl->get_tool_colors_count();
}

const PaletteWithAlpha& Viewer::get_tool_colors() const
{
    return m_impl->get_tool_colors();
}

void Viewer::set_tool_colors(const PaletteWithAlpha& colors)
{
    m_impl->set_tool_colors(colors);
}

size_t Viewer::get_color_print_colors_count() const
{
    return m_impl->get_color_print_colors_count();
}

const PaletteWithAlpha& Viewer::get_color_print_colors() const
{
    return m_impl->get_color_print_colors();
}

void Viewer::set_color_print_colors(const PaletteWithAlpha& colors)
{
    m_impl->set_color_print_colors(colors);
}

const ColorRange& Viewer::get_color_range(EViewType type) const
{
    return m_impl->get_color_range(type);
}

void Viewer::set_color_range_palette(EViewType type, const Palette& palette)
{
    m_impl->set_color_range_palette(type, palette);
}

float Viewer::get_travels_radius() const
{
    return m_impl->get_travels_radius();
}

void Viewer::set_travels_radius(float radius)
{
    m_impl->set_travels_radius(radius);
}

float Viewer::get_wipes_radius() const
{
    return m_impl->get_wipes_radius();
}

void Viewer::set_wipes_radius(float radius)
{
    m_impl->set_wipes_radius(radius);
}

size_t Viewer::get_layers_count() const
{
    return m_impl->get_layers_count();
}

const Interval& Viewer::get_layers_view_range() const
{
    return m_impl->get_layers_view_range();
}

void Viewer::set_layers_view_range(const Interval& range)
{
    m_impl->set_layers_view_range(range);
}

void Viewer::set_layers_view_range(Interval::value_type min, Interval::value_type max)
{
    m_impl->set_layers_view_range(min, max);
}

const Interval& Viewer::get_view_visible_range() const
{
    return m_impl->get_view_visible_range();
}

void Viewer::set_view_visible_range(Interval::value_type min, Interval::value_type max)
{
    m_impl->set_view_visible_range(min, max);
}

const Interval& Viewer::get_view_full_range() const
{
    return m_impl->get_view_full_range();
}

const Interval& Viewer::get_view_enabled_range() const
{
    return m_impl->get_view_enabled_range();
}

bool Viewer::is_spiral_vase_mode() const
{
    return m_impl->is_spiral_vase_mode();
}

float Viewer::get_layer_z(size_t layer_id) const
{
    return m_impl->get_layer_z(layer_id);
}

Interval Viewer::get_layer_vertex_range(size_t layer_id) const
{
    return m_impl->get_layer_vertex_range(layer_id);
}

std::vector<float> Viewer::get_layers_zs() const
{
    return m_impl->get_layers_zs();
}

size_t Viewer::get_layer_id_at(float z) const
{
    return m_impl->get_layer_id_at(z);
}

size_t Viewer::get_used_extruders_count() const
{
    return m_impl->get_used_extruders_count();
}

std::vector<uint8_t> Viewer::get_used_extruders_ids() const
{
    return m_impl->get_used_extruders_ids();
}

std::vector<ETimeMode> Viewer::get_time_modes() const
{
    return m_impl->get_time_modes();
}

size_t Viewer::get_vertices_count() const
{
    return m_impl->get_vertices_count();
}

const PathVertex& Viewer::get_current_vertex() const
{
    return m_impl->get_current_vertex();
}

size_t Viewer::get_current_vertex_id() const
{
    return m_impl->get_current_vertex_id();
}

const PathVertex& Viewer::get_vertex_at(size_t id) const
{
    return m_impl->get_vertex_at(id);
}

std::shared_ptr<const std::vector<PathVertex>> Viewer::get_vertices_snapshot() const
{
    return m_impl->get_vertices_snapshot();
}

std::shared_ptr<const std::vector<ColorWithAlpha>> Viewer::get_colors_snapshot()
{
    return m_impl->get_colors_snapshot();
}

float Viewer::get_estimated_time() const
{
    return m_impl->get_estimated_time();
}

float Viewer::get_estimated_time_at(size_t id) const
{
    return m_impl->get_estimated_time_at(id);
}

Color Viewer::get_vertex_color(const PathVertex& vertex) const
{
    return m_impl->get_vertex_color(vertex);
}

uint8_t Viewer::get_vertex_alpha(const PathVertex& vertex) const
{
    return m_impl->get_vertex_alpha(vertex);
}

LayerShading Viewer::get_layer_shading() const
{
    return m_impl->get_layer_shading();
}

size_t Viewer::find_extrusion_vertex(const Interval& layers, EGCodeExtrusionRole role, const XYBox& box) const
{
    return m_impl->find_extrusion_vertex(layers, role, box);
}

size_t Viewer::get_extrusion_roles_count() const
{
    return m_impl->get_extrusion_roles_count();
}

std::vector<EGCodeExtrusionRole> Viewer::get_extrusion_roles() const
{
    return m_impl->get_extrusion_roles();
}

size_t Viewer::get_options_count() const
{
    return m_impl->get_options_count();
}

const std::vector<EOptionType>& Viewer::get_options() const
{
    return m_impl->get_options();
}

size_t Viewer::get_color_prints_count(uint8_t extruder_id) const
{
    return m_impl->get_color_prints_count(extruder_id);
}

std::vector<ColorPrint> Viewer::get_color_prints(uint8_t extruder_id) const
{
    return m_impl->get_color_prints(extruder_id);
}

float Viewer::get_extrusion_role_estimated_time(EGCodeExtrusionRole role) const
{
    return m_impl->get_extrusion_role_estimated_time(role);
}

float Viewer::get_travels_estimated_time() const
{
    return m_impl->get_travels_estimated_time();
}

std::vector<float> Viewer::get_layers_estimated_times() const
{
    return m_impl->get_layers_estimated_times();
}

AABox Viewer::get_bounding_box(const std::vector<EMoveType>& types) const
{
    return m_impl->get_bounding_box(types);
}

AABox Viewer::get_extrusion_bounding_box(const std::vector<EGCodeExtrusionRole>& roles) const
{
    return m_impl->get_extrusion_bounding_box(roles);
}

size_t Viewer::get_used_cpu_memory() const
{
    return m_impl->get_used_cpu_memory();
}

size_t Viewer::get_used_gpu_memory() const
{
    return m_impl->get_used_gpu_memory();
}

#if VGCODE_ENABLE_COG_AND_TOOL_MARKERS
Vec3 Viewer::get_cog_position() const
{
    return m_impl->get_cog_marker_position();
}

float Viewer::get_cog_marker_scale_factor() const
{
    return m_impl->get_cog_marker_scale_factor();
}

void Viewer::set_cog_marker_scale_factor(float factor)
{
    m_impl->set_cog_marker_scale_factor(factor);
}

const Vec3& Viewer::get_tool_marker_position() const
{
    return m_impl->get_tool_marker_position();
}

float Viewer::get_tool_marker_offset_z() const
{
    return m_impl->get_tool_marker_offset_z();
}

void Viewer::set_tool_marker_offset_z(float offset_z)
{
    m_impl->set_tool_marker_offset_z(offset_z);
}

float Viewer::get_tool_marker_scale_factor() const
{
    return m_impl->get_tool_marker_scale_factor();
}

void Viewer::set_tool_marker_scale_factor(float factor)
{
    m_impl->set_tool_marker_scale_factor(factor);
}

const Color& Viewer::get_tool_marker_color() const
{
    return m_impl->get_tool_marker_color();
}

void Viewer::set_tool_marker_color(const Color& color)
{
    m_impl->set_tool_marker_color(color);
}

float Viewer::get_tool_marker_alpha() const
{
    return m_impl->get_tool_marker_alpha();
}

void Viewer::set_tool_marker_alpha(float alpha)
{
    m_impl->set_tool_marker_alpha(alpha);
}
#endif // VGCODE_ENABLE_COG_AND_TOOL_MARKERS

} // namespace libvgcode
