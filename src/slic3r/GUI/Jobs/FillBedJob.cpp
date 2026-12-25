#include "FillBedJob.hpp"

#include "libslic3r/Model.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/GCode/WipeTower.hpp"
#include "libslic3r/IMEXArrange.hpp"
#include "libslic3r/ModelArrange.hpp"
#include "libslic3r/ShapeAwareArrange.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/GLCanvas3D.hpp"
#include "slic3r/GUI/GUI_ObjectList.hpp"
#include "libnest2d/common.hpp"

#include <algorithm>
#include <cmath>
#include <boost/log/trivial.hpp>
#include "libslic3r/BoundingBox.hpp"
#include <cstddef>
#include "libslic3r/libslic3r.h"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Arrange.hpp"
#include "libslic3r/ExPolygon.hpp"
#include <exception>
#include "libslic3r/LifecycleEvents.hpp"
#include <numeric>
#include <set>
#include "slic3r/GUI/Jobs/ArrangeJob.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include <utility>
#include <string>
#include <vector>
#include "slic3r/GUI/Jobs/Job.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/format.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/Selection.hpp"

namespace Slic3r {
namespace GUI {

//BBS: add partplate related logic
void FillBedJob::prepare()
{
    PartPlateList& plate_list = m_plater->get_partplate_list();

    m_locked.clear();
    m_selected.clear();
    m_unselected.clear();
    m_bedpts.clear();
    m_fill_fixed.clear();
    m_fill_template = {};
    m_copy_template = {};
    m_needed_items  = 0;
    m_imex          = {};

    params = init_arrange_params(m_plater);
    // From the config init_arrange_params() read, before the plate changes below.
    const bool sparse_layers_skipped = wipe_tower_sparse_layers_skipped(plate_list.get_current_fff_print().config());

    m_object_idx = m_plater->get_selected_object_idx();
    if (m_object_idx == -1)
        return;

    //select current plate at first
    int sel_id = m_plater->get_selection().get_instance_idx();
    sel_id = std::max(sel_id, 0);
    m_instance_idx = sel_id;

    int sel_ret = plate_list.select_plate_by_obj(m_object_idx, sel_id);
    BOOST_LOG_TRIVIAL(debug) << __FUNCTION__ << boost::format(":select plate obj_id %1%, ins_id %2%, ret %3%}") % m_object_idx % sel_id % sel_ret;

    PartPlate* plate = plate_list.get_curr_plate();
    Model& model = m_plater->model();
    // Shape-aware arrangement applies to plates printed by layer: the plate's own sequence decides.
    // init_arrange_params() read the project's or that of the plate selected before, so what depends on
    // it is set again, as there. With the option off the fill goes by what it read, as it always did.
    if (params.shape_aware) {
        bool       same_as_project = true;
        const bool by_object       = plate->get_real_print_seq(&same_as_project) == PrintSequence::ByObject;
        params.is_seq_print        = by_object;
        params.bed_shrink_x        = by_object ? BED_SHRINK_SEQ_PRINT : arrangement::ArrangeParams().bed_shrink_x;
        params.bed_shrink_y        = by_object ? BED_SHRINK_SEQ_PRINT : arrangement::ArrangeParams().bed_shrink_y;
        // The spacing set is for the project's sequence. The clearance by object is added to it later,
        // by update_selected_items_inflation().
        params.min_obj_distance    = same_as_project ? scaled(m_plater->canvas3D()->get_arrange_settings().distance) : 0;
        params.compacted_tower     = !by_object && sparse_layers_skipped;
    }
    m_shape_aware = arrangement::shape_aware::enabled(params);
    // The convex hull fill goes through arrangement::arrange() too.
    params.shape_aware = m_shape_aware;
    m_plate_origin = Point(scaled(plate->get_origin().x()), scaled(plate->get_origin().y()));
    BoundingBox plate_bb = plate->get_bounding_box_crd();
    const Polygons plate_outline{plate_bb.polygon()};
    int plate_cols = plate_list.get_plate_cols();
    int cur_plate_index = plate->get_index();

    ModelObject *model_object = m_plater->model().objects[m_object_idx];
    if (model_object->instances.empty()) return;

    const Slic3r::DynamicPrintConfig& global_config = wxGetApp().preset_bundle->full_config();
    m_selected.reserve(model_object->instances.size());
    for (size_t oidx = 0; oidx < model.objects.size(); ++oidx)
    {
        ModelObject* mo = model.objects[oidx];
        for (size_t inst_idx = 0; inst_idx < mo->instances.size(); ++inst_idx)
        {
            bool selected = (oidx == m_object_idx);

            ArrangePolygon ap = get_instance_arrange_poly(mo->instances[inst_idx], global_config);
            set_arrange_polygon_bed_exclusion_extruders(ap, *mo, *plate, global_config);
            BoundingBox ap_bb = ap.transformed_poly().contour.bounding_box();
            ap.name = mo->name;
            // Shape-aware fill keeps every instance where it is, the filled object's too, and out of
            // the way of the copies as soon as a part of it is on the plate.
            if (m_shape_aware && !intersection(Polygons{ap.transformed_poly().contour}, plate_outline).empty()) {
                ArrangePolygon fixed   = ap;
                fixed.footprint_source = arrangement::capture_footprint_source(*mo->instances[inst_idx], global_config);
                fixed.translation -= m_plate_origin;
                fixed.bed_idx = 0;
                m_fill_fixed.emplace_back(std::move(fixed));
            }

            if (selected)
            {
                if (mo->instances[inst_idx]->printable)
                {
                    ++ap.priority;
                    ap.itemid = m_selected.size();
                    m_selected.emplace_back(ap);
                }
                else
                {
                    if (plate_bb.contains(ap_bb))
                    {
                        ap.bed_idx = 0;
                        ap.itemid = m_unselected.size();
                        ap.row = cur_plate_index / plate_cols;
                        ap.col = cur_plate_index % plate_cols;
                        ap.translation(X) -= bed_stride_x(m_plater) * ap.col;
                        ap.translation(Y) += bed_stride_y(m_plater) * ap.row;
                        m_unselected.emplace_back(ap);
                    }
                    else
                    {
                        ap.bed_idx = PartPlateList::MAX_PLATES_COUNT;
                        ap.itemid = m_locked.size();
                        m_locked.emplace_back(ap);
                    }
                }
            }
            else
            {
                if (plate_bb.contains(ap_bb))
                {
                    ap.bed_idx = 0;
                    ap.itemid = m_unselected.size();
                    ap.row = cur_plate_index / plate_cols;
                    ap.col = cur_plate_index % plate_cols;
                    ap.translation(X) -= bed_stride_x(m_plater) * ap.col;
                    ap.translation(Y) += bed_stride_y(m_plater) * ap.row;
                    m_unselected.emplace_back(ap);
                }
                else
                {
                    ap.bed_idx = PartPlateList::MAX_PLATES_COUNT;
                    ap.itemid = m_locked.size();
                    m_locked.emplace_back(ap);
                }
            }
        }
    }
    /*
    for (ModelInstance *inst : model_object->instances)
        if (inst->printable) {
            ArrangePolygon ap = get_arrange_poly(inst);
            // Existing objects need to be included in the result. Only
            // the needed amount of object will be added, no more.
            ++ap.priority;
            m_selected.emplace_back(ap);
        }*/

    if (m_selected.empty()) return;

    bool enable_wrapping = global_config.option<ConfigOptionBool>("enable_wrapping_detection")->value;
    //add the virtual object into unselect list if has
    double scaled_exclusion_gap = scale_(1);
    plate_list.preprocess_exclude_areas(params.excluded_regions, global_config, enable_wrapping, 1, scaled_exclusion_gap);
    plate_list.preprocess_exclude_areas(m_unselected, global_config, enable_wrapping);

    m_bedpts = get_bed_shape(*m_plater->config());

    auto &objects = m_plater->model().objects;
    /*BoundingBox bedbb = get_extents(m_bedpts);

    for (size_t idx = 0; idx < objects.size(); ++idx)
        if (int(idx) != m_object_idx)
            for (ModelInstance *mi : objects[idx]->instances) {
                ArrangePolygon ap = get_arrange_poly(mi);
                auto ap_bb = ap.transformed_poly().contour.bounding_box();

                if (ap.bed_idx == 0 && !bedbb.contains(ap_bb))
                    ap.bed_idx = arrangement::UNARRANGED;

                m_unselected.emplace_back(ap);
            }*/
    if (auto wt = get_wipe_tower_arrangepoly(*m_plater, params, m_selected))
        m_unselected.emplace_back(std::move(*wt));

    double sc = scaled<double>(1.) * scaled(1.);

    auto polys = offset_ex(m_selected.front().poly, params.min_obj_distance / 2);
    ExPolygon poly = polys.empty() ? m_selected.front().poly : polys.front();
    double poly_area = poly.area() / sc;
    const ArrangePolygon &fill_template = m_selected.front();
    double unsel_area = std::accumulate(m_unselected.begin(),
                                        m_unselected.end(), 0.,
                                        [cur_plate_index, &fill_template](double s, const auto &ap) {
                                            //BBS: m_unselected instance is in the same partplate
                                            const bool exclusion_applies = !ap.is_bed_exclusion ||
                                                bed_exclusion_applies(fill_template, ap);
                                            return s + (ap.bed_idx == cur_plate_index && exclusion_applies) * ap.poly.area();
                                            //return s + (ap.bed_idx == 0) * ap.poly.area();
                                        }) / sc;

    double fixed_area = unsel_area + m_selected.size() * poly_area;
    double bed_area   = Polygon{m_bedpts}.area() / sc;

    // This is the maximum number of items, the real number will always be close but less. A degenerate
    // template or a full plate needs none, and the count is kept to what an int holds.
    const double room         = poly_area > 0. && std::isfinite(poly_area) ? (bed_area - fixed_area) / poly_area : 0.;
    int          needed_items = room > 0. && std::isfinite(room) ? int(std::min(room, 1e6)) : 0;

    //int sel_id = m_plater->get_selection().get_instance_idx();
    // if the selection is not a single instance, choose the first as template
    //sel_id = std::max(sel_id, 0);
    ModelInstance *mi = model_object->instances[sel_id];
    ArrangePolygon template_ap = get_instance_arrange_poly(mi, global_config);
    set_arrange_polygon_bed_exclusion_extruders(template_ap, *model_object, *plate, global_config);

    // Adds one copy of the source instance, alone in its object when copying objects.
    template_ap.setter = [this, mi](const ArrangePolygon &p) {
        add_fill_copy(m_plater->model(), *m_plater->model().objects[m_object_idx], *mi, p, m_instances);
    };

    if (m_shape_aware) {
        // The scene Arrange prepares: the keep-out areas and the prime tower as prepared, the
        // calibration regions, the plate's IDEX/IQEX zones; the real objects come from m_fill_fixed,
        // in plate-local coordinates.
        for (const ArrangePolygon &ap : m_unselected)
            if (ap.is_virt_object || ap.is_bed_exclusion || ap.is_extrusion_cali_object)
                m_fill_fixed.push_back(ap);
        if (wxGetApp().preset_bundle->is_bbl_vendor() && params.avoid_extrusion_cali_region && global_config.opt_bool("scan_first_layer"))
            plate_list.preprocess_nonprefered_areas(m_fill_fixed, 1);
        // No prime tower drawn yet: the one the plate would get, when its objects and the copies use
        // more than one filament or a smooth timelapse needs it.
        const bool has_tower = std::any_of(m_fill_fixed.begin(), m_fill_fixed.end(), [](const ArrangePolygon &ap) { return ap.is_wipe_tower; });
        const auto *prime_tower = global_config.option<ConfigOptionBool>("enable_prime_tower");
        const auto *timelapse   = global_config.option<ConfigOptionEnum<TimelapseType>>("timelapse_type");
        const auto *belt        = global_config.option<ConfigOptionBool>("belt_printer");
        if (!has_tower && prime_tower && prime_tower->value && !(belt && belt->value)) {
            std::set<int> extruders(template_ap.extrude_ids.begin(), template_ap.extrude_ids.end());
            for (const ArrangePolygon &ap : m_fill_fixed)
                if (!ap.is_virt_object && !ap.is_bed_exclusion)
                    extruders.insert(ap.extrude_ids.begin(), ap.extrude_ids.end());
            if (extruders.size() > 1 || (timelapse && timelapse->value == TimelapseType::tlSmooth)) {
                ArrangePolygon tower = estimate_wipe_tower_info(cur_plate_index, extruders);
                tower.name           = "WipeTower";
                tower.is_virt_object = true;
                tower.is_wipe_tower  = true;
                tower.bed_idx        = 0;
                grow_compacted_wipe_tower(tower, params, m_selected);
                m_fill_fixed.push_back(std::move(tower));
            }
        }
        m_imex                           = capture_imex_zones({plate}, false);
        m_fill_template                  = template_ap;
        m_fill_template.name             = model_object->name;
        m_fill_template.priority         = 0;
        m_fill_template.footprint_source = arrangement::capture_footprint_source(*mi, global_config);
    }

    m_copy_template = template_ap;
    m_copy_template.poly = m_selected.front().poly;
    m_needed_items  = needed_items;
    // The convex hull fill's copies wait for it to run: the shape-aware fill makes its own.
    if (!m_shape_aware)
        add_fill_copies();
    m_status_range = std::max<int>(1, int(m_selected.size()) + (m_shape_aware ? std::max(0, needed_items) : 0));

    // The strides have to be removed from the fixed items. For the
    // arrangeable (selected) items bed_idx is ignored and the
    // translation is irrelevant.
    //BBS: remove logic for unselected object
    /*double stride = bed_stride(m_plater);
    for (auto &p : m_unselected)
        if (p.bed_idx > 0)
            p.translation(X) -= p.bed_idx * stride;*/
}

void FillBedJob::add_fill_copies()
{
    for (int i = 0; i < m_needed_items; ++i) {
        ArrangePolygon ap = m_copy_template;
        ap.bed_idx        = PartPlateList::MAX_PLATES_COUNT;
        ap.itemid         = -1;
        m_selected.emplace_back(std::move(ap));
    }
    m_needed_items = 0;
}

void FillBedJob::process(Ctl &ctl)
{
    auto statustxt = _u8L("Filling");
    ctl.call_on_main_thread([this] { prepare(); }).wait();
    ctl.update_status(0, statustxt);

    if (m_object_idx == -1 || m_selected.empty()) return;

    if (m_shape_aware && process_shape_aware(ctl))
        return;
    add_fill_copies();
    m_status_range = std::max<int>(1, int(m_selected.size()));

    update_arrange_params(params, m_plater->config(), m_selected);

    auto &partplate_list               = m_plater->get_partplate_list();
    auto &print                        = wxGetApp().plater()->get_partplate_list().get_current_fff_print();
    const Slic3r::DynamicPrintConfig& global_config = wxGetApp().preset_bundle->full_config();
    PresetBundle* preset_bundle = wxGetApp().preset_bundle;
    const bool is_bbl = wxGetApp().preset_bundle->is_bbl_vendor();
    if (is_bbl && params.avoid_extrusion_cali_region && global_config.opt_bool("scan_first_layer"))
        partplate_list.preprocess_nonprefered_areas(m_unselected, MAX_NUM_PLATES);

    update_selected_items_inflation(m_selected, m_plater->config(), params);
    update_unselected_items_inflation(m_unselected, m_plater->config(), params);
    // After the inflation, which may give back part of the bed margin.
    m_bedpts = get_shrink_bedpts(m_plater->config(), params);

    bool do_stop = false;
    params.stopcondition = [&ctl, &do_stop]() {
        return ctl.was_canceled() || do_stop;
    };

    params.progressind = [this, &ctl](unsigned st,std::string str="") {
         if (st > 0)
             // TRN Progress status of Fill bed. %1% is the name of the object being copied.
             ctl.update_status(st * 100 / status_range(), GUI::format(_u8L("Filling %1%"), str));
    };

    params.on_packed = [&do_stop] (const ArrangePolygon &ap) {
        do_stop = ap.bed_idx > 0 && ap.priority == 0;
    };
    // final align用的是凸包，在有fixed item的情况下可能找到的参考点位置是错的，这里就不做了。见STUDIO-3265
    params.do_final_align = !is_bbl;

    if (m_selected.size() > 100) {
        // too many items, just find grid empty cells to put them
        std::vector<BoundingBoxf> occupied_boxes;
        for (const ArrangePolygon &fixed : m_unselected) {
            if (fixed.bed_idx != 0 || fixed.is_extrusion_cali_object)
                continue;

            if (fixed.is_bed_exclusion) {
                const bool relevant = std::any_of(
                    m_selected.begin(), m_selected.end(), [&fixed](const ArrangePolygon &item) {
                        return bed_exclusion_applies(item, fixed);
                    });
                if (!relevant)
                    continue;
            }

            BoundingBox bbox = get_extents(fixed.transformed_poly());
            bbox.offset(std::max<coord_t>(0, fixed.inflation));
            occupied_boxes.emplace_back(unscale(bbox.min), unscale(bbox.max));
        }

        // Fill the remaining space without disturbing instances which are
        // already placed. Besides matching the meaning of "Fill bed", this
        // also prevents candidates rejected by the grid from remaining under
        // newly placed copies at their old positions.
        const Vec3d plate_origin = partplate_list.get_curr_plate()->get_origin();
        for (const ArrangePolygon &existing : m_selected) {
            if (existing.priority == 0 || existing.bed_idx != 0)
                continue;

            BoundingBox bbox = get_extents(existing.transformed_poly());
            bbox.offset(std::max<coord_t>(0, existing.inflation));
            BoundingBoxf local_box(unscale(bbox.min), unscale(bbox.max));
            local_box.translate(Vec2d(-plate_origin.x(), -plate_origin.y()));
            occupied_boxes.emplace_back(std::move(local_box));
        }

        const Vec2f step = unscaled<float>(get_extents(m_selected.front().poly).size()) +
                           Vec2f(m_selected.front().brim_width, m_selected.front().brim_width);
        const bool has_conditional_exclusions = has_bed_exclusion_regions(m_unselected);
        const std::vector<Vec2f> empty_cells =
            Plater::get_empty_cells(step, occupied_boxes, !has_conditional_exclusions);

        size_t cell_index = 0;
        for (ArrangePolygon &item : m_selected) {
            if (item.priority != 0)
                continue;

            if (cell_index < empty_cells.size()) {
                item.translation = scaled<coord_t>(empty_cells[cell_index++]);
                item.bed_idx = 0;
                // numbers the copy in its object name
                item.itemid = static_cast<int>(cell_index);
            } else {
                item.bed_idx = arrangement::UNARRANGED;
            }
        }

    } else {
        arrangement::arrange(m_selected, m_unselected, m_bedpts, params);
    }

    // finalize just here.
    ctl.update_status(100, ctl.was_canceled() ?
                                       _u8L("Bed filling canceled.") :
                                       _u8L("Bed filling done."));
}

// The copies prepare() made for the convex hull fill stay in m_selected until this succeeds, so a
// failure here falls back to that fill unchanged.
bool FillBedJob::process_shape_aware(Ctl &ctl)
{
    const auto                 canceled = [&ctl]() { return ctl.was_canceled(); };
    arrangement::ArrangeParams p        = params;
    p.stopcondition                     = canceled;
    p.progressind                       = [](unsigned, std::string) {};
    p.on_packed                         = nullptr;

    ArrangePolygons templ{m_fill_template};
    update_arrange_params(p, m_plater->config(), templ);
    // As Arrange does: turned to the Y axis first, then measured for its inflation.
    update_selected_items_axis_align(templ, m_plater->config(), p);
    update_selected_items_inflation(templ, m_plater->config(), p);
    update_unselected_items_inflation(m_fill_fixed, m_plater->config(), p);
    Points bedpts = get_shrink_bedpts(m_plater->config(), p);

    try {
        // Inside the plate's IDEX/IQEX primary zone and out of its collision strips.
        const ImexArranger imex(m_imex, p, bedpts);
        bedpts = imex.bed_shape();
        ArrangePolygons fixed = m_fill_fixed;
        imex.add_keep_outs(fixed);
        ArrangePolygons copies;
        if (arrangement::build_footprints(templ, canceled) && arrangement::build_footprints(fixed, canceled))
            copies = arrangement::shape_aware::fill_bed(templ.front(), fixed, bedpts, p);
        // Plate-local to world, numbered from 1 in the names of copied objects.
        for (ArrangePolygon &ap : copies) {
            ap.setter = m_copy_template.setter;
            ap.translation += m_plate_origin;
            ap.itemid += 1;
            ap.priority = 0;
        }
        m_selected = ctl.was_canceled() ? ArrangePolygons() : std::move(copies);
        ctl.update_status(100, ctl.was_canceled() ? _u8L("Bed filling canceled.") : _u8L("Bed filling done."));
        return true;
    } catch (const std::exception &e) {
        BOOST_LOG_TRIVIAL(error) << "fill bed: shape-aware arrangement failed, filling by convex hulls: " << e.what();
    }
    m_shape_aware      = false;
    params.shape_aware = false;
    return false;
}

FillBedJob::FillBedJob(bool instances) : m_plater{wxGetApp().plater()}, m_instances{instances} {}

void FillBedJob::finalize(bool canceled, std::exception_ptr &eptr)
{
    // Ignore the arrange result if aborted.
    if (canceled || eptr)
        return;

    if (m_object_idx == -1) return;

    ModelObject *model_object = m_plater->model().objects[m_object_idx];
    if (model_object->instances.empty()) return;

    //BBS: partplate
    PartPlateList& plate_list = m_plater->get_partplate_list();
    int plate_cols = plate_list.get_plate_cols();
    int cur_plate = plate_list.get_curr_plate_index();

    size_t inst_cnt = model_object->instances.size();

    int added_cnt = std::accumulate(m_selected.begin(), m_selected.end(), 0, [](int s, auto &ap) {
        return s + int(ap.priority == 0 && ap.bed_idx == 0);
    });

    int oldSize = m_plater->model().objects.size();

    if (added_cnt > 0) {
        //BBS: adjust the selected instances
        for (ArrangePolygon& ap : m_selected) {
            if (ap.bed_idx != 0) {
                BOOST_LOG_TRIVIAL(debug) << __FUNCTION__ << boost::format(":skipped: bed_id %1%, trans {%2%,%3%}") % ap.bed_idx % unscale<double>(ap.translation(X)) % unscale<double>(ap.translation(Y));
                /*if (ap.itemid == -1)*/
                    continue;
                ap.bed_idx = plate_list.get_plate_count();
            }
            else
                ap.bed_idx = cur_plate;

            if (!m_shape_aware && m_selected.size() <= 100) {
                ap.row = ap.bed_idx / plate_cols;
                ap.col = ap.bed_idx % plate_cols;
                ap.translation(X) += bed_stride_x(m_plater) * ap.col;
                ap.translation(Y) -= bed_stride_y(m_plater) * ap.row;
            }

            ap.apply();

            BOOST_LOG_TRIVIAL(debug) << __FUNCTION__ << boost::format(":selected: bed_id %1%, trans {%2%,%3%}") % ap.bed_idx % unscale<double>(ap.translation(X)) % unscale<double>(ap.translation(Y));
        }

        int   newSize = m_plater->model().objects.size();
        auto obj_list = m_plater->sidebar().obj_list();
        for (size_t i = oldSize; i < newSize; i++) {
            obj_list->add_object_to_list(i, true, true, false);
            obj_list->update_printable_state(i, 0);
        }

        if (m_instances && model_object->instances.size() > inst_cnt) {
            const size_t new_instance_count = model_object->instances.size() - inst_cnt;
            // Register the copies with the plate they land on, which is what plate lookups and
            // object labels read. As new instances they take a spiral-vase plate's settings
            // without asking once per copy, as the objects Fill bed with copies adds do.
            for (size_t i = inst_cnt; i < model_object->instances.size(); ++i)
                plate_list.notify_instance_update(m_object_idx, int(i), true);
            // ORCA: Place the copies in the assembly view, otherwise they all sit on their source.
            m_plater->model().set_assembly_pos_of_copies(model_object, size_t(m_instance_idx), inst_cnt);
            // Match the normal add-instance flow: update the scene before the
            // object tree starts referring to the newly created instances.
            m_plater->update();
            // A single-instance object has no instance children in the object
            // tree yet, so the first refresh must add the original as well.
            obj_list->increase_object_instances(
                m_object_idx, inst_cnt == 1 ? new_instance_count + 1 : new_instance_count);
        }

        BOOST_LOG_TRIVIAL(debug) << __FUNCTION__ << ": paste_objects_into_list";

        /*for (ArrangePolygon& ap : m_selected) {
            if (ap.bed_idx != arrangement::UNARRANGED && (ap.priority != 0 || ap.bed_idx == 0))
                ap.apply();
        }*/

        //model_object->ensure_on_bed();
        //BOOST_LOG_TRIVIAL(debug) << __FUNCTION__ << ": model_object->ensure_on_bed()";

        // FillBedJob has already computed and validated the final positions.
        // The instance tree is synchronized above, so rerunning the general
        // arranger here would only risk discarding a valid fill result.
        m_plater->update();

        {
            Slic3r::LifecycleEventContext ctx;
            ctx.code = Slic3r::LifecycleEvtCode::Ok;
            ctx.msg = "arranged";
            Slic3r::fire_lifecycle_event(Slic3r::LifecycleEvent::ObjectTransformed, ctx);
        }
    }

    m_plater->mark_plate_toolbar_image_dirty();
}

}} // namespace Slic3r::GUI
