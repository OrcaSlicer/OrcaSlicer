#ifndef slic3r_GUI_LlmTurn_hpp_
#define slic3r_GUI_LlmTurn_hpp_

// What one Assistant turn did, counted from the commands it ran: how often it changed a feature in place and how often it deleted
// and drew again. The count is shown in the panel and written to the log, so that a model that recreates instead of editing is seen.

#include "slic3r/GUI/CommandCatalog.hpp"

#include <memory>
#include <string>

namespace Slic3r { namespace GUI {

struct LlmTurnStats
{
    int calls     = 0;   // commands run
    int reads     = 0;   // those that only read
    int edits     = 0;   // feature_edit, feature_set_expression, design_set_variable
    int wipes     = 0;   // feature_delete, design_new
    int creates   = 0;   // every other command that changes the design
    int recreated = 0;   // creates after the turn's first wipe: the part drawn again

    // `name` is the command (llm_command_of()); `catalog` says whether it only reads.
    void note(const CommandCatalog& catalog, const std::string& name)
    {
        ++calls;
        const std::shared_ptr<const NativeCommand> def = catalog.lookup(name);
        if (!def || def->read_only) { ++reads; return; }
        if (name == "feature_edit" || name == "feature_set_expression" || name == "design_set_variable") ++edits;
        else if (name == "feature_delete" || name == "design_new") ++wipes;
        else {
            ++creates;
            if (wipes > 0) ++recreated;
        }
    }

    std::string summary() const
    {
        return std::to_string(calls) + " commands: " + std::to_string(reads) + " read, " + std::to_string(edits) + " edit, " + std::to_string(wipes) +
               " delete, " + std::to_string(creates) + " create, " + std::to_string(recreated) + " created after a delete";
    }
};

}} // namespace Slic3r::GUI

#endif
