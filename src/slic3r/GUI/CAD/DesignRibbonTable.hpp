#ifndef slic3r_DesignRibbonTable_hpp_
#define slic3r_DesignRibbonTable_hpp_

// The top bar's tab -> group -> tool table, DERIVED from the offer atlas (DesignOffer.hpp), not a
// second registry: every verb the atlas knows lands in exactly one group, in atlas order. Model
// verbs are placed by the small id -> (tab, group) map below; a verb the map has never heard of
// falls into Tools / More, so adding a verb to the atlas can never make it unreachable from the
// top bar, which draws every tab's groups. Sketch-mode verbs go to the Sketch tab, grouped by their family (Rectangle, Circle, ...)
// or, lacking one, by the atlas row. A group of two or more verbs is a split button: the main
// button runs the last-used variant, the arrow opens the others.
//
// Header-only and free of wx / ImGui so the unit tests can walk it.

#include "slic3r/GUI/CAD/DesignOffer.hpp"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace Slic3r { namespace GUI {

struct RibbonGroup {
    std::string                   name;    // the English key; translate at draw time
    std::vector<const DesignTool*> verbs;
};
struct RibbonTab {
    std::string              name;
    std::vector<RibbonGroup> groups;
};

namespace ribbon_detail {
struct Place { const char* verb; int tab; const char* group; };
// tab: 0 Solid, 1 Surface, 3 Tools (2 = Sketch is derived from the sketch-mode verbs).
static const Place kPlace[] = {
    {"sketch_create", 0, L("Sketch")},  {"construct_curve_3d", 0, L("Sketch")},
    {"solid_extrude", 0, L("Add material")}, {"solid_revolve", 0, L("Add material")}, {"solid_sweep", 0, L("Add material")}, {"solid_loft", 0, L("Add material")},
    {"solid_rib", 0, L("Rib / Thicken")}, {"solid_thicken", 0, L("Rib / Thicken")},
    {"solid_boolean", 0, L("Combine")}, {"bool_subtract", 0, L("Combine")}, {"bool_intersect", 0, L("Combine")},
    {"solid_hole", 0, L("Hole / Thread")}, {"solid_thread", 0, L("Hole / Thread")},
    {"solid_split", 0, L("Remove")}, {"solid_shell", 0, L("Remove")},
    {"solid_fillet", 0, L("Dress-up")}, {"solid_chamfer", 0, L("Dress-up")}, {"solid_draft", 0, L("Dress-up")},
    {"solid_pattern", 0, L("Repeat")}, {"pattern_circular", 0, L("Repeat")}, {"pat_curve", 0, L("Repeat")}, {"solid_mirror", 0, L("Repeat")},
    {"body_transform", 0, L("Place")}, {"solid_align", 0, L("Place")}, {"align_to", 0, L("Place")},
    {"solid_sheet_base", 0, L("Sheet metal")}, {"solid_sheet_flange", 0, L("Sheet metal")}, {"solid_sheet_contour", 0, L("Sheet metal")}, {"solid_sheet_hem", 0, L("Sheet metal")},
    {"solid_sheet_unfold", 0, L("Sheet metal")}, {"solid_sheet_refold", 0, L("Sheet metal")}, {"design_sheet_rule", 0, L("Sheet metal")},
    {"surface_extrude", 1, L("Surface")}, {"surface_revolve", 1, L("Surface")}, {"surface_loft", 1, L("Surface")}, {"surface_patch", 1, L("Surface")},
    {"surface_offset", 1, L("Offset / Thicken")}, {"thicken_surf", 1, L("Offset / Thicken")},
    {"construct_plane", 3, L("Reference")}, {"construct_axis", 3, L("Reference")}, {"construct_coordinate_system", 3, L("Reference")}, {"construct_helix", 3, L("Reference")}, {"sketch_project", 3, L("Reference")},
    {"design_measure", 3, L("Inspect")}, {"body_mass_properties", 3, L("Inspect")}, {"design_toggle_dimensions", 3, L("Inspect")}, {"design_interference", 3, L("Inspect")},
    {"feature_edit", 3, L("Edit")}, {"design_rename_selected", 3, L("Edit")}, {"colour", 3, L("Edit")}, {"design_zoom_to_selection", 3, L("Edit")},
    {"solid_delete_face", 3, L("Edit")}, {"feature_delete", 3, L("Edit")}, {"body_delete", 3, L("Edit")},
};
} // namespace ribbon_detail

inline std::vector<RibbonTab> build_ribbon_table()
{
    using namespace ribbon_detail;
    std::vector<RibbonTab> tabs = { {L("Solid"), {}}, {L("Surface"), {}}, {L("Sketch"), {}}, {L("Tools"), {}} };
    auto group_of = [&](int tab, const std::string& name) -> RibbonGroup& {
        for (RibbonGroup& g : tabs[tab].groups) if (g.name == name) return g;
        tabs[tab].groups.push_back({name, {}});
        return tabs[tab].groups.back();
    };
    // Pre-create the model groups in the table's order, so the ribbon reads left to right the way
    // a design is built, whatever order the atlas lists the verbs in.
    for (const Place& p : kPlace) group_of(p.tab, p.group);
    for (int i = 0; i < kDesignToolCount; ++i) {
        const DesignTool& v = kDesignTools[i];
        if (v.row < 0) continue;   // a command with no menu item
        if (v.sketch_mode) {
            const std::string g = v.family ? std::string(v.family) : std::string(kOfferRowNames[v.row]);
            group_of(2, g).verbs.push_back(&v);
            continue;
        }
        const Place* hit = nullptr;
        for (const Place& p : kPlace) if (std::strcmp(p.verb, v.id) == 0) { hit = &p; break; }
        if (hit) group_of(hit->tab, hit->group).verbs.push_back(&v);
        else     group_of(3, L("More")).verbs.push_back(&v);
    }
    // Drop groups nothing landed in (a pre-created group whose verbs the atlas no longer has).
    for (RibbonTab& t : tabs)
        t.groups.erase(std::remove_if(t.groups.begin(), t.groups.end(),
                                      [](const RibbonGroup& g) { return g.verbs.empty(); }), t.groups.end());
    return tabs;
}

}} // namespace Slic3r::GUI

#endif // slic3r_DesignRibbonTable_hpp_
