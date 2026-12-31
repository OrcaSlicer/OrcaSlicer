#include "CalibrationBuiltins.hpp"
#include "CalibrationBuiltinsHelpers.hpp"
#include "CalibrationInterface.hpp"
#include "Operations/Outcome.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "GUI_ObjectList.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "Plater.hpp"
#include "Tab.hpp"
#include "calib_dlg.hpp"
#include "slic3r/Utils/WxFontUtils.hpp"

#include "libslic3r/Config.hpp"
#include "libslic3r/CutUtils.hpp"
#include "libslic3r/Emboss.hpp"
#include "libslic3r/EmbossShape.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/MeshBoolean.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TextConfiguration.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/calib.hpp"
#include "libslic3r/libslic3r.h"

#include <Eigen/Core>
#include <Eigen/Geometry>

#include <algorithm>
#include <cstddef>
#include <cmath>
#include <exception>
#include <limits>
#include <math.h>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <wx/defs.h>
#include <wx/font.h>
#include <wx/string.h>
#include <wx/dialog.h>

#include "PartPlate.hpp"
#include "format.hpp"
#include "MsgDialog.hpp"

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/CustomGCode.hpp"
#include "libslic3r/Point.hpp"

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>

namespace Slic3r { namespace GUI {

namespace {

// ORCA-Belt: sectioned temperature test. Each temperature gets its own block
// cut out of the temperature tower model, printed in native belt orientation
// (no counter-rotation, no support wedge) and spaced along the belt so the
// blocks' layer ranges are disjoint — they print strictly one after another,
// starting with the start temperature closest to the gantry. The temperature
// is encoded in the object name ("temp_230") and applied per object by the
// Calib_Temp_Tower handler at G-code time, replacing the per-layer-band ramp
// that only makes sense for a monolithic upright tower.
bool prepare_temp_belt_sectioned(Plater& plater, const Calib_Params& params, double belt_angle_rad, Ops::Prompts prompts)
{
    constexpr double base_temp_tower_nozzle_diameter = 0.4;
    constexpr double base_temp_tower_block_height = 10.0;
    constexpr int base_temp_tower_temp_step = 5;

    auto printer_config  = &wxGetApp().preset_bundle->printers.get_edited_preset().config;
    auto filament_config = &wxGetApp().preset_bundle->filaments.get_edited_preset().config;
    auto print_config    = &wxGetApp().preset_bundle->prints.get_edited_preset().config;

    const long start_temp = lround(params.start);
    const long end_temp   = lround(params.end);
    const int  n_blocks   = std::max(1, int((start_temp - end_temp) / base_temp_tower_temp_step) + 1);

    const ConfigOptionFloats* nozzle_diameter_config = printer_config->option<ConfigOptionFloats>("nozzle_diameter");
    size_t nozzle_id = static_cast<size_t>(std::max(params.extruder_id, 0));
    double nozzle_diameter = base_temp_tower_nozzle_diameter;
    if (nozzle_diameter_config && !nozzle_diameter_config->values.empty()) {
        nozzle_id = std::min(nozzle_id, nozzle_diameter_config->values.size() - 1);
        nozzle_diameter = nozzle_diameter_config->values[nozzle_id];
    }
    if (nozzle_diameter <= 0.0)
        nozzle_diameter = base_temp_tower_nozzle_diameter;
    const double nozzle_scale = nozzle_diameter / base_temp_tower_nozzle_diameter;

    std::vector<size_t> obj_idxs;
    for (int i = 0; i < n_blocks; ++i) {
        const long temp = start_temp - long(i) * base_temp_tower_temp_step;
        const size_t count_before = plater.model().objects.size();
        if (!plater.add_model(false, Slic3r::resources_dir() + "/calib/temperature_tower/temperature_tower.drc", prompts) ||
            plater.model().objects.size() <= count_before)
            return false; // model failed to load — don't index into an empty list or finish a partial range
        // The cut replaces the object at the END of the list, so re-acquire
        // the index after every operation.
        size_t obj_idx = plater.model().objects.size() - 1;

        // Isolate this temperature's block (full-tower coordinates, the same
        // 500-down-to-temp indexing the monolithic flow cuts with).
        const double block_bottom = double(lround(double(500 - temp) / base_temp_tower_temp_step)) * base_temp_tower_block_height;
        auto obj_bb = plater.model().objects[obj_idx]->bounding_box_exact();
        if (block_bottom + base_temp_tower_block_height < obj_bb.size().z()) {
            plater.cut_horizontal(obj_idx, 0, block_bottom + base_temp_tower_block_height - EPSILON, ModelObjectCutAttribute::KeepLower);
            obj_idx = plater.model().objects.size() - 1;
        }
        if (block_bottom > 0) {
            plater.cut_horizontal(obj_idx, 0, block_bottom + EPSILON, ModelObjectCutAttribute::KeepUpper);
            obj_idx = plater.model().objects.size() - 1;
        }

        ModelObject* obj = plater.model().objects[obj_idx];
        if (std::abs(nozzle_scale - 1.0) > EPSILON)
            obj->scale(nozzle_scale, nozzle_scale, nozzle_scale);
        obj->name = std::string("temp_") + std::to_string(temp);
        obj->config.set_key_value("layer_height", new ConfigOptionFloat(nozzle_diameter / 2));
        obj->config.set_key_value("alternate_extra_wall", new ConfigOptionBool(false));
        obj->config.set_key_value("seam_slope_type", new ConfigOptionEnum<SeamScarfType>(SeamScarfType::None));
        obj->config.set_key_value("overhang_reverse", new ConfigOptionBool(false));
        obj->config.set_key_value("precise_z_height", new ConfigOptionBool(false));
        obj->ensure_on_bed();
        obj_idxs.emplace_back(obj_idx);
    }

    // Space the blocks along the belt with strictly increasing layer ranges:
    // each block must start past the previous block's highest slicing plane,
    // which trails its far edge by height / tan(angle). Anchor the row near
    // the gantry so the whole test stays in the plate area.
    const double cot_a  = 1. / std::max(0.1, std::tan(belt_angle_rad));
    double       cursor = 20.;
    for (size_t idx : obj_idxs) {
        ModelObject*        obj  = plater.model().objects[idx];
        ModelInstance*      inst = obj->instances.front();
        const BoundingBoxf3 bb   = obj->instance_bounding_box(0);
        inst->set_offset(Y, inst->get_offset(Y) + (cursor - bb.min.y()));
        obj->invalidate_bounding_box();
        cursor += bb.size().y() + bb.size().z() * cot_a + 5.;
    }

    printer_config->set_key_value("resonance_avoidance", new ConfigOptionBool{false});
    filament_config->set_key_value("nozzle_temperature_initial_layer", new ConfigOptionInts(1, (int)start_temp));
    filament_config->set_key_value("nozzle_temperature", new ConfigOptionInts(1, (int)start_temp));
    print_config->set_key_value("enable_wrapping_detection", new ConfigOptionBool(false));
    print_config->set_key_value("initial_layer_print_height", new ConfigOptionFloat(nozzle_diameter / 2));
    print_config->set_key_value("skirt_loops", new ConfigOptionInt(0));

    plater.changed_objects(obj_idxs);
    wxGetApp().get_tab(Preset::TYPE_PRINT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_PRINT)->reload_config();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->reload_config();

    plater._calib_set_active_print_params(params);
    return true;
}

struct TempLabelRegion
{
    Vec3d  surface{Vec3d::Zero()};
    Vec3d  outward{Vec3d::UnitY()};
    Vec3d  up{Vec3d::UnitZ()};
    double width{0.};
    double height{0.};
    double depth{0.};
};

bool ray_aabb_enter(const Vec3d &orig, const Vec3d &dir, const BoundingBoxf3 &bb, Vec3d &hit)
{
    double tmin = -std::numeric_limits<double>::infinity();
    double tmax =  std::numeric_limits<double>::infinity();
    for (int i = 0; i < 3; ++i) {
        if (std::abs(dir[i]) < 1e-12) {
            if (orig[i] < bb.min[i] || orig[i] > bb.max[i])
                return false;
            continue;
        }
        double t1 = (bb.min[i] - orig[i]) / dir[i];
        double t2 = (bb.max[i] - orig[i]) / dir[i];
        if (t1 > t2)
            std::swap(t1, t2);
        tmin = std::max(tmin, t1);
        tmax = std::min(tmax, t2);
        if (tmin > tmax)
            return false;
    }
    if (tmin < 0.)
        return false;
    hit = orig + tmin * dir;
    return true;
}

std::shared_ptr<const Emboss::FontFile> calib_emboss_font()
{
    static std::shared_ptr<const Emboss::FontFile> cached;
    if (cached != nullptr)
        return cached;

    static constexpr const char *preferred[] = {
        "Arial", "Segoe UI", "Noto Sans", "DejaVu Sans", "Liberation Sans", "Helvetica", "FreeSans"};
    for (const char *name : preferred) {
        wxFont wx_font(12, wxFONTFAMILY_SWISS, wxFONTSTYLE_NORMAL, wxFONTWEIGHT_BOLD, false, wxString::FromUTF8(name));
        if (wx_font.IsOk()) {
            if (auto ff = WxFontUtils::create_font_file(wx_font)) {
                cached = std::shared_ptr<const Emboss::FontFile>(std::move(ff));
                return cached;
            }
        }
    }

    wxFont fallback(12, wxFONTFAMILY_SWISS, wxFONTSTYLE_NORMAL, wxFONTWEIGHT_BOLD);
    if (fallback.IsOk()) {
        if (auto ff = WxFontUtils::create_font_file(fallback)) {
            cached = std::shared_ptr<const Emboss::FontFile>(std::move(ff));
            return cached;
        }
    }

    for (const EmbossStyle &style : Emboss::get_font_list()) {
        if (auto ff = Emboss::create_font_file(style.path.c_str())) {
            cached = std::shared_ptr<const Emboss::FontFile>(std::move(ff));
            return cached;
        }
    }
    return cached;
}

bool compute_temp_label_region(const ModelVolume &block, const ModelVolume &label, TempLabelRegion &out)
{
    const Transform3d   label_m    = label.get_matrix();
    const BoundingBoxf3 local_bb   = label.mesh().bounding_box();
    const Vec3d         local_size = local_bb.size();
    if (local_size.minCoeff() <= EPSILON)
        return false;

    Vec3d  axis_world[3];
    double axis_len[3];
    int    thin = 0;
    for (int i = 0; i < 3; ++i) {
        axis_world[i] = label_m.linear().col(i);
        axis_len[i]   = axis_world[i].norm() * local_size[i];
        if (axis_len[i] < axis_len[thin])
            thin = i;
    }

    const BoundingBoxf3 label_bb = label.mesh().transformed_bounding_box(label_m);
    const BoundingBoxf3 block_bb = block.mesh().transformed_bounding_box(block.get_matrix());
    const Vec3d         label_c  = label_bb.center();
    const Vec3d         block_c  = block_bb.center();

    Vec3d inward = axis_world[thin].normalized();
    if (inward.dot(block_c - label_c) < 0.)
        inward = -inward;
    Vec3d outward = -inward;

    Vec3d up_hint = Vec3d::UnitZ();
    if (std::abs(up_hint.dot(inward)) > 0.9)
        up_hint = Vec3d::UnitY();
    Vec3d up = up_hint - inward * inward.dot(up_hint);
    if (up.squaredNorm() < EPSILON)
        return false;
    up.normalize();
    if (up.dot(Vec3d::UnitZ()) < -EPSILON)
        up = -up;

    const int   i1     = (thin + 1) % 3;
    const int   i2     = (thin + 2) % 3;
    const Vec3d a1     = axis_world[i1].normalized();
    const Vec3d a2     = axis_world[i2].normalized();
    double      width  = axis_len[i2];
    double      height = axis_len[i1];
    if (std::abs(a1.dot(up)) < std::abs(a2.dot(up)))
        std::swap(width, height);

    Vec3d surface;
    if (!ray_aabb_enter(label_c, inward, block_bb, surface)) {
        surface = label_c.cwiseMax(block_bb.min).cwiseMin(block_bb.max);
        if ((surface - label_c).squaredNorm() < EPSILON)
            surface = label_c + inward * (0.5 * axis_len[thin]);
    }

    out.surface = surface;
    out.outward = outward;
    out.up      = up;
    out.width   = width;
    out.height  = height;
    out.depth   = axis_len[thin];
    return out.width > EPSILON && out.height > EPSILON && out.depth > EPSILON;
}

TriangleMesh make_temp_label_text_mesh(const std::string &text, const TempLabelRegion &region)
{
    TriangleMesh empty;
    if (text.empty() || region.depth <= EPSILON)
        return empty;

    const auto font_file = calib_emboss_font();
    if (!font_file)
        return empty;

    Emboss::FontFileWithCache fwc;
    fwc.font_file = font_file;
    fwc.cache     = std::make_shared<Emboss::Glyphs>();

    FontProp         prop(float(region.height));
    HealedExPolygons healed = Emboss::text2shapes(fwc, text.c_str(), prop);
    if (healed.expolygons.empty())
        return empty;

    const double scale = Emboss::get_text_shape_scale(prop, *font_file);
    if (!(scale > 0.))
        return empty;

    Emboss::ProjectScale project(std::make_unique<Emboss::ProjectZ>(region.depth / scale), scale);
    TriangleMesh         mesh(Emboss::polygons2model(healed.expolygons, project));
    if (mesh.facets_count() == 0)
        return empty;

    const Vec3d mesh_c = mesh.bounding_box().center();
    mesh.translate(float(-mesh_c.x()), float(-mesh_c.y()), float(-mesh_c.z()));

    const Vec3d  sz = mesh.bounding_box().size();
    const double sx = 0.85 * region.width / std::max(sz.x(), EPSILON);
    const double sy = 0.85 * region.height / std::max(sz.y(), EPSILON);
    const double s  = std::min(sx, sy);
    if (s > EPSILON && std::abs(s - 1.) > EPSILON)
        mesh.scale(Vec3f(float(s), float(s), 1.f));

    Vec3d    axis;
    double   phi;
    Matrix3d rotation;
    Geometry::rotation_from_two_vectors(Vec3d::UnitZ(), region.outward, axis, phi, &rotation);
    mesh.rotate(phi, axis);

    Vec3d old_up = rotation * Vec3d::UnitY();
    Vec3d new_up = region.up - region.outward * region.outward.dot(region.up);
    if (new_up.squaredNorm() > EPSILON) {
        new_up.normalize();
        Geometry::rotation_from_two_vectors(old_up, new_up, axis, phi, &rotation);
        if (std::abs(phi - PI) < EPSILON)
            axis = region.outward;
        mesh.rotate(phi, axis);
    }

    const Vec3d origin = region.surface - 0.5 * region.depth * region.outward;
    mesh.translate(float(origin.x()), float(origin.y()), float(origin.z()));
    return mesh;
}

bool mesh_geometry_changed(const TriangleMesh &a, const TriangleMesh &b)
{
    return a.facets_count() != b.facets_count() || a.its.vertices.size() != b.its.vertices.size();
}

// mcut splits both meshes and ignores do_boolean_single failures, so A_NOT_B on
// glyph tessellations often returns the original block. CGAL/igl actually fail or rewrite A.
bool subtract_temp_label_mesh(const TriangleMesh &blank, const TriangleMesh &text, TriangleMesh &out)
{
    try {
        TriangleMesh a = blank;
        MeshBoolean::cgal::minus(a, text);
        if (!a.empty() && mesh_geometry_changed(a, blank)) {
            out = std::move(a);
            return true;
        }
    } catch (const std::exception &) {}

    try {
        TriangleMesh a = blank;
        MeshBoolean::minus(a, text);
        if (!a.empty() && mesh_geometry_changed(a, blank)) {
            out = std::move(a);
            return true;
        }
    } catch (const std::exception &) {}

    return false;
}

// text_mesh is in object space; map it into the original block's local frame before the boolean.
bool engrave_temp_label(const TriangleMesh &blank, TriangleMesh text_mesh,
                        const Transform3d &to_local, TriangleMesh &out)
{
    if (text_mesh.facets_count() == 0)
        return false;

    text_mesh.transform(to_local);
    if (text_mesh.volume() < 0.f)
        text_mesh.flip_triangles();

    return subtract_temp_label_mesh(blank, text_mesh, out);
}

} // namespace

CalibTempTower::CalibTempTower()
    : BuiltinCalibration(kBuiltinCalibrationIdTemperature, false)
{}
wxDialog* CalibTempTower::create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const
{
    return new Temp_Calibration_Dlg(parent, wxID_ANY, plater, entry);
}

Ops::Outcome<Ops::Done> CalibTempTower::prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const
{
    if (params.mode != CalibMode::Calib_Temp_Tower)
        return calibration_wrong_mode_refusal();
    constexpr double base_temp_tower_nozzle_diameter = 0.4;

    // A belt provini tower exists only for the ranges it was embossed for, and another
    // range's model would print numbers that do not match its temperatures.  Refuse
    // before the current project is replaced.
    if (params.mode == CalibMode::Calib_Temp_Tower && params.test_model >= 1) {
        const auto &printer_config = wxGetApp().preset_bundle->printers.get_edited_preset().config;
        if (printer_config.has("belt_printer") && printer_config.opt_bool("belt_printer") &&
            ! boost::filesystem::exists(belt_temp_tower_asset(params)))
            return calibration_belt_temperature_tower_refusal(params);
    }

    const auto calib_temp_name = _L("Nozzle temperature test");
    if (plater.new_project(prompts, /*silent=*/false, calib_temp_name) == wxID_CANCEL)
        return calibration_cancelled_refusal();
    wxGetApp().mainframe->select_tab(TAB_ID_PREPARE);
    if (!plater._calib_select_filament(params.filament_id))
        return calibration_filament_refusal();

    // Belt printers build along the conveyor, not vertically — a tall tower cannot
    // be sliced. Instead lay a row of DISCRETE provini (one per temperature) along
    // the belt and change temperature in discrete steps via custom per-layer G-code
    // (M104), injected in the empty gap just before each provino so the nozzle is
    // settled by the time that provino prints. We deliberately do NOT call
    // set_calib_params here: its per-layer interpolation (interpolate_value_across_
    // layers) would overwrite these discrete M104 events.
    {
        auto belt_printer_config = &wxGetApp().preset_bundle->printers.get_edited_preset().config;
        if (belt_printer_config->has("belt_printer") && belt_printer_config->opt_bool("belt_printer")) {
            // Belt temperature-tower model selector (Calib_Params::test_model):
            //   0 = "Standard"  -> Joe's counter-rotated sectioned tower.
            //   1 = "Overhang"  -> engraved inverted-L provini that stress overhang
            //                      print-quality at each discrete temperature (below).
            if (params.test_model < 1) {
                double belt_angle_rad = 0.; Vec3d belt_axis = Vec3d::UnitX();
                belt_calib_rotation_params(belt_angle_rad, belt_axis);
                if (!prepare_temp_belt_sectioned(plater, params, std::abs(belt_angle_rad), prompts))
                    return calibration_model_not_loaded_refusal();
                plater._calib_assign_filament(params.filament_id);
                return Ops::Done{};
            }
            constexpr int    TEMP_STEP = 5;        // matches Temp_Calibration_Dlg
            // Shared geometry contract with the offline asset generator
            // (resources/calib/temperature_tower/gen_belt_temp_tower.py): provini are
            // replicated along the belt (designed Y) at this pitch. The slicing plane
            // is oblique (belt_slice_rotation_angle), so the per-zone advance in the
            // layer print_z space the custom-gcode matcher uses is PITCH*cos(theta).
            constexpr double PITCH_Y = 74.718;     // designed-Y pitch == gen PITCH
            const double angle = belt_printer_config->has("belt_slice_rotation_angle")
                ? belt_printer_config->opt_float("belt_slice_rotation_angle") : 45.0;
            const double zone_topz = PITCH_Y * std::cos(angle * M_PI / 180.0);
            // The custom-gcode matcher attaches each event to a real sliced layer. The
            // empty inter-provino gap has NO layers, so an event placed there is silently
            // dropped. Fire it 70 layers ABOVE provino i's start instead — inside the
            // provino body, past the gap and the overlap with provino i-1's tail, so the
            // temperature change attaches and applies cleanly. (layer print_z steps by the
            // process layer height.)
            auto belt_print_config = &wxGetApp().preset_bundle->prints.get_edited_preset().config;
            const double layer_h = belt_print_config->has("layer_height")
                ? belt_print_config->opt_float("layer_height") : 0.2;
            const double into_provino = 70.0 * layer_h;

            const int t_start = (int) lround(params.start);
            const int t_end   = (int) lround(params.end);
            std::vector<int> temps;
            const int tstep = (t_start >= t_end) ? -TEMP_STEP : TEMP_STEP;
            for (int t = t_start; (tstep < 0) ? (t >= t_end) : (t <= t_end); t += tstep)
                temps.push_back(t);
            if (temps.empty()) temps.push_back(t_start);

            const std::string asset = belt_temp_tower_asset(params);
            if (!boost::filesystem::exists(asset))   // refused above, before new_project()
                return calibration_belt_temperature_tower_refusal(params);
            if (!plater.add_model(false, asset, prompts) || plater.model().objects.empty())
                return calibration_model_not_loaded_refusal();

            // Place keel-first asset at the belt entry (designed Y = 0) so Z_gcode
            // starts at 0, centered laterally on the bed, resting on the conveyor.
            ModelObject* obj = plater.model().objects[0];
            obj->ensure_on_bed();
            BoundingBoxf3 obb = obj->bounding_box_exact();
            auto bed_shape = belt_printer_config->option<ConfigOptionPoints>("printable_area")->values;
            BoundingBoxf bed_ext = get_extents(bed_shape);
            obj->translate_instances(Vec3d(bed_ext.center().x() - obb.center().x(), -obb.min.y(), 0.0));

            auto belt_filament_config = &wxGetApp().preset_bundle->filaments.get_edited_preset().config;
            belt_filament_config->set_key_value("nozzle_temperature_initial_layer", new ConfigOptionInts(1, temps.front()));
            belt_filament_config->set_key_value("nozzle_temperature", new ConfigOptionInts(1, temps.front()));
            obj->config.set_key_value("brim_type", new ConfigOptionEnum<BrimType>(btNoBrim));
            obj->config.set_key_value("seam_slope_type", new ConfigOptionEnum<SeamScarfType>(SeamScarfType::None));
            obj->config.set_key_value("overhang_reverse", new ConfigOptionBool(false));
            belt_printer_config->set_key_value("resonance_avoidance", new ConfigOptionBool{false});

            const int plate_idx = plater.get_partplate_list().get_curr_plate_index();
            plater.model().curr_plate_index = plate_idx;
            CustomGCode::Info &cg_info = plater.model().plates_custom_gcodes[plate_idx];
            cg_info.mode = CustomGCode::Mode::SingleExtruder;
            cg_info.gcodes.clear();
            for (size_t i = 1; i < temps.size(); ++i) {
                const double pz = double(i) * zone_topz + into_provino;   // 70 layers into provino i
                cg_info.gcodes.push_back(CustomGCode::Item{
                    pz, CustomGCode::Custom, 1, "",
                    "M104 S" + std::to_string(temps[i]) + " ; belt temp zone " + std::to_string(temps[i]) });
            }

            plater._calib_assign_filament(params.filament_id);
            plater.changed_objects({ 0 });
            wxGetApp().get_tab(Preset::TYPE_FILAMENT)->update_dirty();
            wxGetApp().get_tab(Preset::TYPE_FILAMENT)->reload_config();
            return Ops::Done{};
        }
    }

    if (!plater.add_model(false, Slic3r::resources_dir() + "/calib/temperature_tower/temp_tower_block.3mf", prompts) ||
        plater.model().objects.empty())
        return calibration_model_not_loaded_refusal();
    auto printer_config = &wxGetApp().preset_bundle->printers.get_edited_preset().config;
    auto filament_config = &wxGetApp().preset_bundle->filaments.get_edited_preset().config;
    auto start_temp = lround(params.start);
    const ConfigOptionFloats* nozzle_diameter_config = printer_config->option<ConfigOptionFloats>("nozzle_diameter");
    size_t nozzle_id = static_cast<size_t>(std::max(params.extruder_id, 0));
    double nozzle_diameter = base_temp_tower_nozzle_diameter;
    if (nozzle_diameter_config && !nozzle_diameter_config->values.empty()) {
        nozzle_id = std::min(nozzle_id, nozzle_diameter_config->values.size() - 1);
        nozzle_diameter = nozzle_diameter_config->values[nozzle_id];
    }
    if (nozzle_diameter <= 0.0)
        nozzle_diameter = base_temp_tower_nozzle_diameter;

    const double nozzle_scale = nozzle_diameter / base_temp_tower_nozzle_diameter;

    auto        *obj        = plater.model().objects[0];
    ModelVolume *block      = nullptr;
    ModelVolume *temp_label = nullptr;
    for (ModelVolume *v : obj->volumes) {
        if (block == nullptr && v && v->name == "temp_tower_block")
            block = v;
        else if (temp_label == nullptr && v && (v->name == "temp_tower_block_2" || v->name == "temp_label"))
            temp_label = v;
    }
    if (block == nullptr || temp_label == nullptr) {
        show_error(&plater, _L("The temperature tower model must contain parts named temp_tower_block and temp_tower_block_2."));
        return calibration_model_not_loaded_refusal();
    }

    TempLabelRegion label_region;
    if (!compute_temp_label_region(*block, *temp_label, label_region)) {
        show_error(&plater, _L("Failed to read the temperature label region from the model."));
        return calibration_model_not_loaded_refusal();
    }

    const double temp_step    = params.step > EPSILON ? params.step : 5.0;
    const long   block_count  = std::max(1L, lround((params.start - params.end) / temp_step) + 1);
    const double block_height = block->mesh().transformed_bounding_box(block->get_matrix()).size().z();

    auto temp_name = [&](long i) {
        return std::to_string(lround(params.start - i * temp_step));
    };

    const Geometry::Transformation block_trafo    = block->get_transformation();
    const Vec3d                    block_offset   = block->get_offset();
    const Transform3d              to_block_local = block->get_matrix().inverse();
    const TriangleMesh             blank_mesh     = block->mesh();
    const long                     emit_count     = (block_count > 1 && block_height > EPSILON) ? block_count : 1;

    // Clone each block and boolean-subtract its temperature label in one pass.
    bool engraved = false;
    bool had_text = false;
    for (long i = 0; i < emit_count; ++i) {
        const std::string name      = temp_name(i);
        TriangleMesh      text_mesh = make_temp_label_text_mesh(name, label_region);
        if (text_mesh.facets_count() > 0)
            had_text = true;

        TriangleMesh engraved_mesh;
        const bool   this_engraved = engrave_temp_label(blank_mesh, std::move(text_mesh), to_block_local, engraved_mesh);
        if (this_engraved)
            engraved = true;
        else
            engraved_mesh = blank_mesh;

        if (i == 0) {
            if (this_engraved) {
                block->set_mesh(std::move(engraved_mesh));
                block->calculate_convex_hull();
                block->invalidate_convex_hull_2d();
                block->set_new_unique_id();
            }
            block->name = name;
            continue;
        }

        ModelVolume *vol = obj->add_volume(std::move(engraved_mesh), ModelVolumeType::MODEL_PART, false);
        vol->set_transformation(block_trafo);
        vol->set_offset(block_offset + Vec3d(0., 0., i * block_height));
        vol->name = name;
        vol->calculate_convex_hull();
    }
    obj->invalidate_bounding_box();

    if (!engraved) {
        show_error(&plater, had_text
            ? _L("Failed to engrave temperature labels onto the tower blocks.")
            : _L("Failed to generate temperature labels. Check that a system font such as Arial is installed."));
        return calibration_model_not_loaded_refusal();
    }

    auto label_it = std::find(obj->volumes.begin(), obj->volumes.end(), temp_label);
    if (label_it != obj->volumes.end())
        obj->delete_volume(size_t(label_it - obj->volumes.begin()));

    // Instance scale keeps cloned block offsets proportional. ModelObject::scale
    // would leave those Z offsets unscaled and open gaps or overlaps between blocks.
    if (params.nozzle_based_resize && std::abs(nozzle_scale - 1.0) > EPSILON) {
        for (ModelInstance *inst : obj->instances)
            inst->set_scaling_factor(inst->get_scaling_factor() * nozzle_scale);
        obj->invalidate_bounding_box();
    }

    wxGetApp().obj_list()->add_volumes_to_object_in_list(0);
    obj->ensure_on_bed();

    printer_config->set_key_value("resonance_avoidance", new ConfigOptionBool{false});
    set_config_values<int, ConfigOptionInts>(filament_config, "nozzle_temperature_initial_layer", (int) start_temp);
    set_config_values<int, ConfigOptionInts>(filament_config, "nozzle_temperature", (int) start_temp);
    // When resizing is disabled the 0.4 mm / 0.2 mm reference model is printed as-is (preset layer height kept).
    if (params.nozzle_based_resize)
        plater.model().objects[0]->config.set_key_value("layer_height", new ConfigOptionFloat(nozzle_diameter/2));
    plater.model().objects[0]->config.set_key_value("brim_type", new ConfigOptionEnum<BrimType>(btOuterOnly));
    plater.model().objects[0]->config.set_key_value("brim_width", new ConfigOptionFloat(5.0));
    plater.model().objects[0]->config.set_key_value("brim_object_gap", new ConfigOptionFloat(0.0));
    plater.model().objects[0]->config.set_key_value("alternate_extra_wall", new ConfigOptionBool(false));
    plater.model().objects[0]->config.set_key_value("seam_slope_type", new ConfigOptionEnum<SeamScarfType>(SeamScarfType::None));
    plater.model().objects[0]->config.set_key_value("overhang_reverse", new ConfigOptionBool(false));
    plater.model().objects[0]->config.set_key_value("precise_z_height", new ConfigOptionBool(false));

    auto print_config = &wxGetApp().preset_bundle->prints.get_edited_preset().config;
    print_config->set_key_value("enable_wrapping_detection", new ConfigOptionBool(false));
    if (params.nozzle_based_resize)
        print_config->set_key_value("initial_layer_print_height", new ConfigOptionFloat(nozzle_diameter/2));


    plater.changed_objects({ 0 });
    wxGetApp().get_tab(Preset::TYPE_PRINT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_PRINT)->reload_config();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->reload_config();

    plater._calib_assign_filament(params.filament_id);
    plater._calib_set_active_print_params(params);
    return Ops::Done{};
}

}} // namespace Slic3r::GUI
