#pragma once

#include <algorithm>
#include <cmath>
#include <locale>
#include <sstream>
#include <string>
#include <vector>

#include "DevSyncCompat.h"

namespace Slic3r {

// A printer model a vendor profile offers, installed or not.
struct SyncModelOffer
{
    std::string              vendor;            // the vendor's id ("BBL")
    std::string              model;             // the profile's model id ("Bambu Lab X1 Carbon")
    std::string              model_id;          // the id the printer reports ("BL-P001")
    std::vector<std::string> nozzles;           // the model's nozzle variants, in profile order; the first is the default
    std::vector<std::string> installed_nozzles; // those installed
};

// What a sync started by hand does about a printer of another model than the preset's.
struct SyncSwitch
{
    enum class Action {
        BestEffort, // sync what matches into the current preset
        Switch,     // select the installed system preset of the model and nozzle, then sync
        Install     // install the model with the nozzle, select its preset, then sync
    };
    Action      action = Action::BestEffort;
    std::string vendor, model, nozzle;

    bool operator==(const SyncSwitch& o) const
    {
        return action == o.action && vendor == o.vendor && model == o.model && nozzle == o.nozzle;
    }
};
using SyncAction = SyncSwitch::Action;

// The plan for a printer reporting `printer_model_id` with a nozzle of `printer_diameter` mm (0: not reported), given
// how it differs from the preset (`compat`), whether an installed profile knows the preset's model, and every model the
// vendor profiles offer. A different known model switches to that model's preset; so does a model no installed profile
// knows when a vendor offers it and the preset's model is known, after installing it. Anything else (an agent-only
// difference, an unidentified model, a model no vendor offers) keeps the best-effort sync.
inline SyncSwitch plan_sync_switch(const SyncCompatibility& compat, bool preset_model_known, const std::string& printer_model_id,
                                   float printer_diameter, const std::vector<SyncModelOffer>& offers)
{
    SyncSwitch plan;
    if (printer_model_id.empty() || !(compat.model_mismatch || (compat.unknown_model && preset_model_known)))
        return plan;
    const SyncModelOffer* found = nullptr;
    for (const SyncModelOffer& offer : offers)
        if ((offer.model_id == printer_model_id || offer.model == printer_model_id) && !offer.nozzles.empty() &&
            (found == nullptr || (found->installed_nozzles.empty() && !offer.installed_nozzles.empty())))
            found = &offer;
    if (found == nullptr)
        return plan;

    // The variant of the printer's nozzle, compared as numbers whatever the locale.
    std::string matching;
    if (printer_diameter > 0.f)
        for (const std::string& nozzle : found->nozzles) {
            std::istringstream in(nozzle);
            in.imbue(std::locale::classic());
            float value = 0.f;
            if (in >> value && std::fabs(value - printer_diameter) < 1e-3f) {
                matching = nozzle;
                break;
            }
        }
    auto installed = [found](const std::string& nozzle) {
        return std::find(found->installed_nozzles.begin(), found->installed_nozzles.end(), nozzle) != found->installed_nozzles.end();
    };

    plan.vendor = found->vendor;
    plan.model  = found->model;
    if (found->installed_nozzles.empty()) {
        plan.action = SyncAction::Install;
        plan.nozzle = matching.empty() ? found->nozzles.front() : matching;
    } else {
        plan.action = SyncAction::Switch;
        if (!matching.empty() && installed(matching))
            plan.nozzle = matching;
        else if (installed(found->nozzles.front()))
            plan.nozzle = found->nozzles.front();
        else
            plan.nozzle = found->installed_nozzles.front();
    }
    return plan;
}

} // namespace Slic3r
