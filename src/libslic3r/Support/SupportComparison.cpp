#include "SupportComparison.hpp"

#include <algorithm>
#include <cmath>

#include <boost/filesystem.hpp>
#include <tbb/blocked_range.h>
#include <tbb/parallel_reduce.h>

#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/Utils.hpp"

namespace Slic3r {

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

SupportVariantResult SupportComparison::slice(const SupportVariant &variant)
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
        m_print->process();
        GCodeProcessorResult gcode;
        m_print->export_gcode(path.string(), &gcode, nullptr);

        const PrintEstimatedStatistics &statistics = gcode.print_statistics;
        result.print_time   = statistics.modes[size_t(PrintEstimatedStatistics::ETimeMode::Normal)].time;
        result.total_weight = m_print->print_statistics().total_weight;
        for (const auto &[filament, volume] : statistics.support_volumes_per_extruder)
            if (filament < gcode.filament_densities.size())
                result.support_weight += volume * gcode.filament_densities[filament] * 0.001;
        result.contact_area = support_contact_area(*m_print);
    } catch (const CanceledException &) {
        throw;
    } catch (const std::exception &e) {
        // One type that can't be generated doesn't end the comparison.
        result.error = e.what();
    }
    return result;
}

} // namespace Slic3r
