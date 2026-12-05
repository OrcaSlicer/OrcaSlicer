#pragma once

#include <string>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <vector>
#include "libslic3r/ProductionPlanning.hpp"

namespace Slic3r { namespace GUI {
class Plater;
bool can_align_selection(Plater& plater);
bool can_fill_plate(Plater& plater);
void show_alignment_dialog(Plater& plater);
void show_plate_layout_dialog(Plater& plater, bool fill, bool linked_copies = true);
bool can_optimize_plates(Plater& plater, const std::string& stage_id = {});
void show_optimize_plates_dialog(Plater& plater, const std::string& stage_id = {});
struct ProductionPlanFilter {
    bool apply_directly = false;
    std::set<std::string> needed;
    std::map<std::string, std::vector<LoadedFilament>> printers;
    std::set<ProductionColorApproval> approved_colors;
    std::map<std::string, std::string> overrides; // Part identity -> saved destination.
    std::set<std::string> busy_printers;
    std::function<bool()> still_current; // UI thread only, before review and Apply.
    std::function<void(size_t)> on_applied; // Number of eligible pieces left on their original beds.
    std::function<void(std::string)> on_failed;
};
void show_production_plan(Plater& plater, std::shared_ptr<const ProductionPlanFilter> filter);
}} // namespace Slic3r::GUI
