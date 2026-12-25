#ifndef slic3r_FullSpectrumKSPairResidual_hpp_
#define slic3r_FullSpectrumKSPairResidual_hpp_

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Slic3r {

struct FullSpectrumKSPairResidualColorInput
{
    std::string                color_hex;
    int                        percent = 0;
    std::optional<double>      td_mm;
    std::optional<std::string> material_id;
};

// Spectral sidewall predictor. Exact stable material IDs and unambiguous measured
// colors in the embedded SCE black-backed database (0.08 mm families plus the
// 0.2 mm CYMW V3 family) use measured anchors and learned interaction residuals.
// Generic or unknown valid hex colors are converted to
// estimated anchor spectra and mixed with plain KM/K-S so changing one filament
// color does not silently fall back to the legacy RGB mixer.
std::optional<std::string> full_spectrum_ks_blend_color_multi(
    const std::vector<std::pair<std::string, int>> &color_percents);

std::optional<std::string> full_spectrum_ks_blend_color_multi(
    const std::vector<FullSpectrumKSPairResidualColorInput> &color_percents);

std::optional<std::string> full_spectrum_ks_blend_color(const std::string &color_a,
                                                        const std::string &color_b,
                                                        int                ratio_a,
                                                        int                ratio_b);

std::optional<std::string> full_spectrum_ks_blend_color(const std::string           &color_a,
                                                        const std::string           &color_b,
                                                        int                          ratio_a,
                                                        int                          ratio_b,
                                                        const std::optional<double> &td_a_mm,
                                                        const std::optional<double> &td_b_mm);

bool full_spectrum_ks_profile_matches_color(const std::string &hex);

// Map legacy IDs to the same calibration record. Other IDs pass through as a view of the input.
std::string_view full_spectrum_ks_canonical_material_id(std::string_view id);

// True when the embedded database has a record for this material id.
bool full_spectrum_ks_profile_has_material(const std::string &material_id);

// Identifies the set of materials a record was measured and fitted with.
// Interaction residuals exist only between records of the same group, so a mix
// that stays inside one group is the best predicted. nullopt for an unknown id.
std::optional<std::size_t> full_spectrum_ks_profile_material_group(const std::string &material_id);

// Eligibility for automatic prediction; explicit KS APIs still support
// estimated spectra for callers that deliberately request them.
bool full_spectrum_ks_inputs_are_calibrated(const std::vector<FullSpectrumKSPairResidualColorInput>& inputs);

std::optional<double> full_spectrum_ks_profile_td_mm_for_color(const std::string &hex);

const char* full_spectrum_ks_profile_id();
std::size_t full_spectrum_ks_profile_material_count();
std::size_t full_spectrum_ks_profile_pair_count();
std::size_t full_spectrum_ks_profile_triple_count();
std::size_t full_spectrum_ks_profile_quadruple_count();
std::size_t full_spectrum_ks_profile_higher_order_sample_count();
std::size_t full_spectrum_ks_profile_mixture_sample_count();
const char* full_spectrum_ks_profile_specular_mode();
const char* full_spectrum_ks_profile_backing_condition();

} // namespace Slic3r

#endif // slic3r_FullSpectrumKSPairResidual_hpp_
