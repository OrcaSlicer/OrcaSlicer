#include "SupportComparison.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <exception>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

#include <boost/filesystem.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <tbb/blocked_range.h>
#include <tbb/parallel_reduce.h>

#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/libslic3r.h"

namespace Slic3r {

// How much of the time goes to slicing, before the G-code is written.
static constexpr double SLICING_SHARE = 0.6;

SupportVariant support_variant(const ConfigBase &config)
{
    SupportVariant variant;
    variant.enabled = config.option<ConfigOptionBool>("enable_support")->value;
    variant.type    = config.option<ConfigOptionEnum<SupportType>>("support_type")->value;
    variant.style   = config.option<ConfigOptionEnum<SupportMaterialStyle>>("support_style")->value;
    // The same fallback as SupportParameters: a style of the other family counts as the default.
    const bool tree_style = variant.style != smsDefault && variant.style != smsGrid && variant.style != smsSnug;
    if (variant.style == smsDefault || tree_style != is_tree(variant.type))
        variant.style = is_tree(variant.type) ? smsTreeOrganic : smsGrid;
    return variant;
}

std::vector<SupportVariant> support_variants(const ConfigBase &config)
{
    const bool        automatic = is_auto(config.option<ConfigOptionEnum<SupportType>>("support_type")->value);
    const SupportType normal    = automatic ? stNormalAuto : stNormal;
    const SupportType tree      = automatic ? stTreeAuto : stTree;
    return { { false, normal, smsGrid },
             { true, normal, smsGrid },
             { true, normal, smsSnug },
             { true, tree, smsTreeSlim },
             { true, tree, smsTreeStrong },
             { true, tree, smsTreeHybrid },
             { true, tree, smsTreeOrganic } };
}

template<class Config> static void set_variant(Config &config, const SupportVariant &variant, bool only_present)
{
    const auto set = [&config, only_present](const char *key, ConfigOption *option) {
        std::unique_ptr<ConfigOption> owned(option);
        if (! only_present || config.has(key))
            config.set_key_value(key, owned.release());
    };
    set("enable_support", new ConfigOptionBool(variant.enabled));
    // Without supports the type still decides how bridges are sliced, so it is left as it is.
    if (variant.enabled) {
        set("support_type", new ConfigOptionEnum<SupportType>(variant.type));
        set("support_style", new ConfigOptionEnum<SupportMaterialStyle>(variant.style));
    }
}

void set_support_variant(ModelConfig &config, const SupportVariant &variant, bool only_present) { set_variant(config, variant, only_present); }
void set_support_variant(DynamicPrintConfig &config, const SupportVariant &variant) { set_variant(config, variant, false); }

bool follows_support_variant(const ModelConfig &object_config)
{
    const ConfigOption *enabled = object_config.option("enable_support");
    return enabled == nullptr || enabled->getBool();
}

double support_contact_area(const Print &print)
{
    double area = 0.;
    for (const PrintObject *object : print.objects()) {
        const auto  &layers  = object->layers();
        const auto  &support = object->support_layers();
        const double above   = object->slicing_parameters().gap_support_object;
        const double below   = object->slicing_parameters().gap_object_support;
        if (layers.empty() || support.empty())
            continue;
        const double object_area = tbb::parallel_reduce(tbb::blocked_range<size_t>(0, support.size()), 0.,
            [&](const tbb::blocked_range<size_t> &range, double sum) {
                for (size_t i = range.begin(); i < range.end(); ++ i) {
                    const SupportLayer &support_layer = *support[i];
                    if (support_layer.support_fills.empty())
                        continue;
                    // The layer resting on this support layer, and the one it rests on. The gap is rounded to whole layers
                    // unless supports have their own layer height, hence the half layer of slack.
                    const Layer *upper = nullptr;
                    const Layer *lower = nullptr;
                    for (const Layer *layer : layers) {
                        if (std::abs(layer->bottom_z() - (support_layer.print_z + above)) < 0.5 * layer->height)
                            upper = layer;
                        if (std::abs(layer->print_z - (support_layer.bottom_z() - below)) < 0.5 * layer->height)
                            lower = layer;
                    }
                    if (upper == nullptr && lower == nullptr)
                        continue;
                    const Polygons printed = support_layer.support_fills.polygons_covered_by_width(float(SCALED_EPSILON));
                    for (const Layer *layer : { upper, lower })
                        if (layer != nullptr)
                            for (const ExPolygon &touching : intersection_ex(printed, layer->lslices))
                                sum += touching.area();
                }
                return sum;
            }, std::plus<double>());
        area += object_area * SCALING_FACTOR * SCALING_FACTOR * double(object->instances().size());
    }
    return area;
}

double support_overhangs_held(const Print &print)
{
    using Areas = std::pair<double, double>; // of the overhangs, and of what is held
    // How far past its edge a support holds.
    const float reach = float(scale_(1.));
    Areas       areas{ 0., 0. };
    for (const PrintObject *object : print.objects()) {
        const auto  &layers  = object->layers();
        const auto  &support = object->support_layers();
        const double above   = object->slicing_parameters().gap_support_object;
        // Between supports, or the object itself, what is no wider than this is bridged. Tree supports leave such gaps.
        const float  bridge  = float(scale_(std::max(object->config().max_bridge_length.value, 5.)));
        const double angle   = object->config().support_threshold_angle.value > 0 ? object->config().support_threshold_angle.value : 30.;
        if (layers.size() < 2)
            continue;
        const Areas object_areas = tbb::parallel_reduce(tbb::blocked_range<size_t>(1, layers.size()), Areas{ 0., 0. },
            [&](const tbb::blocked_range<size_t> &range, Areas sum) {
                for (size_t i = range.begin(); i < range.end(); ++ i) {
                    const Layer     &layer     = *layers[i];
                    const float      step      = float(scale_(layer.height / std::tan(Geometry::deg2rad(std::min(angle, 89.)))));
                    const ExPolygons overhangs = diff_ex(layer.lslices, offset_ex(layers[i - 1]->lslices, step));
                    if (overhangs.empty())
                        continue;
                    sum.first += area(overhangs);
                    Polygons under;
                    for (const SupportLayer *support_layer : support)
                        if (std::abs(layer.bottom_z() - (support_layer->print_z + above)) < 0.5 * layer.height)
                            polygons_append(under, support_layer->support_fills.polygons_covered_by_width(float(SCALED_EPSILON)));
                    ExPolygons holding = layers[i - 1]->lslices;
                    append(holding, offset_ex(union_ex(under), reach));
                    sum.second += area(intersection_ex(overhangs, closing_ex(union_ex(holding), 0.5f * bridge)));
                }
                return sum;
            }, [](const Areas &a, const Areas &b) { return Areas{ a.first + b.first, a.second + b.second }; });
        areas.first  += object_areas.first * double(object->instances().size());
        areas.second += object_areas.second * double(object->instances().size());
    }
    return areas.first > 0. ? areas.second / areas.first : 1.;
}

std::optional<size_t> best_support_variant(const std::vector<SupportVariant> &variants, const std::vector<SupportVariantResult> &results)
{
    const size_t count          = std::min(variants.size(), results.size());
    double       most_held = 0.;
    for (size_t i = 0; i < count; ++ i)
        if (results[i].error.empty())
            most_held = std::max(most_held, results[i].overhangs_held);
    const auto holds_enough = [&results, most_held](size_t i) { return results[i].error.empty() && results[i].overhangs_held >= most_held - 0.05; };
    double quickest = std::numeric_limits<double>::max();
    for (size_t i = 0; i < count; ++ i)
        if (holds_enough(i))
            quickest = std::min(quickest, results[i].print_time);
    const auto rank = [&results](size_t i) { return std::make_tuple(results[i].contact_area, results[i].print_time, results[i].total_weight); };
    std::optional<size_t> best;
    for (size_t i = 0; i < count; ++ i)
        if (holds_enough(i) && results[i].print_time <= 1.03 * quickest && (! best || rank(i) < rank(*best)))
            best = i;
    return best;
}

SupportComparison::SupportComparison(const Print &source, const DynamicPrintConfig &config)
    : m_model(std::make_unique<Model>(source.model())), m_print(std::make_unique<Print>()), m_config(config)
{
    for (ModelObject *object : m_model->objects)
        if (follows_support_variant(object->config))
            m_objects.push_back(object);
    m_print->set_status_silent();
    m_print->set_machine(source.machine());
    m_print->set_plate_origin(source.get_plate_origin());
    m_print->set_plate_index(source.get_plate_index());
    m_print->set_plate_name(source.get_plate_name());
    m_print->set_no_check_flag(source.get_no_check_flag());
    m_print->set_check_multi_filaments_compatibility(source.need_check_multi_filaments_compatibility());
    m_print->set_extruder_filament_info(source.get_extruder_filament_info());
    m_print->set_nozzle_loaded_filament_info(source.get_nozzle_loaded_filament_info());
    m_print->set_geometric_unprintable_filaments(source.get_geometric_unprintable_filaments());
}

SupportComparison::~SupportComparison() = default;

void SupportComparison::cancel() { m_print->cancel(); }

SupportVariantResult SupportComparison::slice(const SupportVariant &variant, const std::function<void(double)> &progress)
{
    SupportVariantResult result;
    // Generated G-code is only read for its statistics.
    const boost::filesystem::path path = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("orca-supports-%%%%-%%%%-%%%%.gcode");
    const ScopeGuard              remove_file([&path]() {
        boost::system::error_code ignored;
        boost::filesystem::remove(path, ignored);
    });
    try {
        set_support_variant(m_config, variant);
        for (ModelObject *object : m_objects)
            set_support_variant(object->config, variant, true);
        m_print->apply(*m_model, m_config);
        if (const StringObjectException invalid = m_print->validate(); ! invalid.string.empty() && ! invalid.is_warning) {
            result.error = invalid.string;
            return result;
        }
        // Steps report a fixed percentage up to 80, and G-code reports that for every layer.
        std::atomic<bool> exporting{ false };
        size_t            exported = 0, layers = 1;
        double            done     = 0.;
        if (progress)
            m_print->set_status_callback([&](const PrintBase::SlicingStatus &status) {
                if (status.percent < 0)
                    return;
                const double now = exporting ? SLICING_SHARE + (1. - SLICING_SHARE) * std::min(1., double(exported ++) / double(layers)) :
                                               SLICING_SHARE * std::min(1., status.percent / 80.);
                if (now > done)
                    progress(done = now);
            });
        const ScopeGuard silence([this]() { m_print->set_status_silent(); });
        m_print->process();
        std::set<coord_t> heights;
        for (const PrintObject *object : m_print->objects()) {
            for (const Layer *layer : object->layers())
                heights.insert(scaled(layer->print_z));
            for (const SupportLayer *layer : object->support_layers())
                heights.insert(scaled(layer->print_z));
        }
        layers    = std::max<size_t>(1, heights.size());
        exporting = true;
        GCodeProcessorResult gcode;
        m_print->export_gcode(path.string(), &gcode, nullptr);

        const PrintEstimatedStatistics &statistics = gcode.print_statistics;
        result.print_time   = statistics.modes[size_t(PrintEstimatedStatistics::ETimeMode::Normal)].time;
        result.total_weight = m_print->print_statistics().total_weight;
        for (const auto &[filament, volume] : statistics.support_volumes_per_extruder)
            if (filament < gcode.filament_densities.size())
                result.support_weight += volume * gcode.filament_densities[filament] * 0.001;
        result.contact_area   = support_contact_area(*m_print);
        result.overhangs_held = support_overhangs_held(*m_print);
    } catch (const CanceledException &) {
        throw;
    } catch (const std::exception &e) {
        // One type that can't be generated doesn't end the comparison.
        result.error = e.what();
    }
    return result;
}

} // namespace Slic3r
