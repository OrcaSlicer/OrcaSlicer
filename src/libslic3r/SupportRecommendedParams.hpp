#ifndef slic3r_SupportRecommendedParams_hpp_
#define slic3r_SupportRecommendedParams_hpp_

#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace Slic3r {

// Recommended parameters for support filament combination
struct FilamentCombinationParams
{
    using ParamValue = std::variant<double, bool, std::string, std::vector<double>>;
    std::map<std::string, ParamValue> params;  // parameter values by key
    bool hasRecommendedParams() const {
        return !params.empty();
    }

    // Value of a parameter, if present and of type T.
    template<typename T>
    std::optional<T> get(const std::string& key) const {
        auto it = params.find(key);
        if (it != params.end()) {
            if (auto* val = std::get_if<T>(&it->second)) {
                return *val;
            }
        }
        return std::nullopt;
    }
};

// Recommended support parameters, looked up by (support_material, model_material, printer_model)
struct SupportRecommendedParams
{
    std::string model_material;                     // model material (type or name)
    std::string model_material_type;                // "name" or "type"
    std::vector<std::string> support_material_list; // support materials (types or names)
    std::string support_material_type;              // "name" or "type"
    std::vector<std::string> printer_models;        // printer_model names it applies to; an entry without any is ignored
    int priority{0};                                // higher wins
    FilamentCombinationParams params;               // recommended parameters
};

struct SupportMaterialProperties
{
    std::string name;
    std::string type;
    bool        soluble { false };
    bool        support { false };
};

enum class BuiltInSupportMaterialRule
{
    None,
    Soluble,
    DedicatedSupport,
    PetgForPla,
    PlaForPetg,
    PlaForTpu
};

struct SupportMaterialCombination
{
    const SupportRecommendedParams *recommended_params { nullptr };
    BuiltInSupportMaterialRule      built_in_rule      { BuiltInSupportMaterialRule::None };
    bool                            zero_top           { false };
    bool                            zero_bottom        { false };
};

std::string support_recommended_material_name(std::string preset_name);
void        load_support_recommended_params();

// Resolves the JSON recommendation and built-in material-pair rules in one place. An explicit JSON
// top/bottom distance overrides the corresponding built-in decision; a missing field inherits it.
SupportMaterialCombination evaluate_support_material_combination(
    const SupportMaterialProperties &support_material,
    const SupportMaterialProperties &model_material,
    const std::string &printer_model);

} // namespace Slic3r

#endif // slic3r_SupportRecommendedParams_hpp_
