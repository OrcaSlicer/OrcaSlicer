#ifndef slic3r_SupportComparison_hpp_
#define slic3r_SupportComparison_hpp_

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"

namespace Slic3r {

class Model;
class ModelObject;
class Print;

// One way of supporting a plate: no supports, or supports of a type and style.
struct SupportVariant
{
    bool                 enabled{ false };
    SupportType          type{ stNormalAuto };
    SupportMaterialStyle style{ smsDefault };

    bool operator==(const SupportVariant &rhs) const
    {
        return enabled == rhs.enabled && (! enabled || (type == rhs.type && style == rhs.style));
    }
};

struct SupportVariantResult
{
    // Why the plate can't be sliced this way; empty if it was.
    std::string error;
    // Seconds, in the normal time mode.
    double      print_time{ 0. };
    // Grams, over all filaments; the total includes what is flushed and the prime tower.
    double      total_weight{ 0. };
    double      support_weight{ 0. };
    // mm2 of the model facing a support across the support gap, above and below it: what may need cleaning up.
    double      contact_area{ 0. };
    // The part of the overhangs that has a support under it or is short enough to bridge, 0 to 1.
    double      overhangs_held{ 0. };
};

// The supports a config asks for, with the default style resolved to the one it prints.
SupportVariant support_variant(const ConfigBase &config);

// No supports, and each type and style there is. They keep the choice between automatic and manual supports of `config`.
std::vector<SupportVariant> support_variants(const ConfigBase &config);

// Sets a variant in a config. With `only_present`, just the settings the config has: an object's overrides.
void set_support_variant(ModelConfig &config, const SupportVariant &variant, bool only_present);
void set_support_variant(DynamicPrintConfig &config, const SupportVariant &variant);

// Whether an object follows the comparison. An object with its supports turned off in its own settings stays without.
bool follows_support_variant(const ModelConfig &object_config);

// Area of the model that a print's supports touch, in mm2. The print must have been processed.
double support_contact_area(const Print &print);

// The part of the overhangs of a print's objects that supports hold up or that is short enough to bridge, 0 to 1.
// The print must have been processed.
double support_overhangs_held(const Print &print);

// The variant to recommend. Of those that hold up nearly as much of the overhangs as any does, which can be no supports,
// and print nearly as quickly as the quickest of them, the one that touches the model least. None if nothing could be sliced.
std::optional<size_t> best_support_variant(const std::vector<SupportVariant> &variants, const std::vector<SupportVariantResult> &results);

// Slices the plate of a print once with each variant, in a print of its own: the source isn't changed.
class SupportComparison
{
public:
    // Takes the model as applied to `source` last, and the full config, as given to apply(): a print expands its own copy.
    SupportComparison(const Print &source, const DynamicPrintConfig &config);
    ~SupportComparison();

    // Slices with one variant. Steps shared with the variant before it aren't repeated, so keep the types together.
    // Throws CanceledException once cancel() was called.
    // `progress` is told how much is done, 0 to 1, from the threads that slice.
    SupportVariantResult slice(const SupportVariant &variant, const std::function<void(double)> &progress = {});
    // Stops slice(), from any thread, for good.
    void                 cancel();

private:
    std::unique_ptr<Model> m_model;
    std::unique_ptr<Print> m_print;
    DynamicPrintConfig     m_config;
    // The objects that follow the variants, told before their own settings are changed.
    std::vector<ModelObject*> m_objects;
};

} // namespace Slic3r

#endif // slic3r_SupportComparison_hpp_
