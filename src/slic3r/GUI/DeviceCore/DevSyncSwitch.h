#pragma once

#include <algorithm>
#include <cctype>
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
    std::vector<std::string> nozzles;           // the model's nozzle variants, in profile order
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

// The plan for a printer reporting `printer_model_id` (and `printer_model_name`, where it reports a name) with a nozzle
// of `printer_diameter` mm (0: not reported), given how it differs from the preset (`compat`), whether an installed
// profile knows the preset's model, and every model the vendor profiles offer. A different known model switches to that
// model's preset; so does a model no installed profile knows when a vendor offers it and the preset's model is known,
// after installing it. Anything else (an agent-only difference, an unidentified model, a model no vendor offers) keeps
// the best-effort sync. Where several models share the id, the one named as the printer names itself wins, then an
// installed one, then the first in profile order. The nozzle is the printer's where the model has it, else
// `default_nozzle` where the model has that, else the model's first; switching takes only an installed one.
inline SyncSwitch plan_sync_switch(const SyncCompatibility& compat, bool preset_model_known, const std::string& printer_model_id,
                                   const std::string& printer_model_name, float printer_diameter, const std::string& default_nozzle,
                                   const std::vector<SyncModelOffer>& offers)
{
    SyncSwitch plan;
    if (printer_model_id.empty() || !(compat.model_mismatch || (compat.unknown_model && preset_model_known)))
        return plan;
    auto lower = [](std::string text) {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        return text;
    };
    auto rank = [&](const SyncModelOffer& offer) {
        const bool named = !printer_model_name.empty() && lower(offer.model) == lower(printer_model_name);
        return (named ? 2 : 0) + (offer.installed_nozzles.empty() ? 0 : 1);
    };
    const SyncModelOffer* found = nullptr;
    for (const SyncModelOffer& offer : offers)
        if ((offer.model_id == printer_model_id || offer.model == printer_model_id) && !offer.nozzles.empty() &&
            (found == nullptr || rank(offer) > rank(*found)))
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
    const bool         offers_default = std::find(found->nozzles.begin(), found->nozzles.end(), default_nozzle) != found->nozzles.end();
    const std::string& fallback       = offers_default ? default_nozzle : found->nozzles.front();

    plan.vendor = found->vendor;
    plan.model  = found->model;
    if (found->installed_nozzles.empty()) {
        plan.action = SyncAction::Install;
        plan.nozzle = matching.empty() ? fallback : matching;
    } else {
        plan.action = SyncAction::Switch;
        if (!matching.empty() && installed(matching))
            plan.nozzle = matching;
        else if (installed(fallback))
            plan.nozzle = fallback;
        else
            plan.nozzle = found->installed_nozzles.front();
    }
    return plan;
}

} // namespace Slic3r
