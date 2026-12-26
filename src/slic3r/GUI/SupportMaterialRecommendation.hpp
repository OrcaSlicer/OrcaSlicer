#ifndef slic3r_GUI_SupportMaterialRecommendation_hpp_
#define slic3r_GUI_SupportMaterialRecommendation_hpp_

#include <cstddef>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include <wx/string.h>

namespace Slic3r {
class DynamicPrintConfig;
class ModelObject;

namespace GUI {
enum class SupportRecommendation { NoMatch, Advice, Automatic };
enum class SupportRecommendationScope { Global, SingleObject, AdviceOnly };
using SupportRecommendationPlates = std::map<int, const DynamicPrintConfig*>;
using SupportRecommendationObjectChanges = std::vector<std::pair<ModelObject*, DynamicPrintConfig>>;

// `objects` and `plates` describe the entire scope affected by applying the recommendation.
// Automatic requires a proven opposite-material pairing across that scope. Advice never writes settings.
// Material IDs are one-based. `material_types` describes physical slots; `total_filaments` includes virtual slots.
SupportRecommendation assess_pla_petg_support(int interface_filament,
    const std::vector<ModelObject*>& objects, const DynamicPrintConfig& process,
    const std::vector<std::string>& material_types, size_t total_filaments,
    SupportRecommendationScope scope, const SupportRecommendationPlates& plates = {});

DynamicPrintConfig support_recommendation_changes(bool dedicated_support, const DynamicPrintConfig& current);
DynamicPrintConfig pla_petg_global_support_changes(const DynamicPrintConfig& process,
    const std::vector<ModelObject*>& objects);
DynamicPrintConfig pla_petg_object_support_changes(const DynamicPrintConfig& process, const ModelObject& object);
void apply_pla_petg_support_object_settings(const SupportRecommendationObjectChanges& changes);

wxString format_support_recommendation_distance(double value);
}
}

#endif
