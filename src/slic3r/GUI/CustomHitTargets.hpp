#pragma once

#include <wx/gdicmn.h>
#include <wx/string.h>

#include <string>
#include <vector>

// A control that draws parts of itself which an input tool reaches as if they were widgets of their own: a setting
// row's publish tick, for one, which no wx control holds and no widget walk can find. A tool lists every part under
// the control, then clicks or sets one by the name `hit_targets()` gives it, so nothing has to know where a row is
// drawn, and a row a rule or the filter hides is never reached by its old position.
class CustomHitTargets
{
public:
    struct Target
    {
        std::string name;           // what a tool names it by: the setting key the part belongs to
        wxString    label;          // what the person reads beside it
        wxRect      rect;           // logical pixels in the control's client area, as it last drew
        bool        checked = false;
        bool        enabled = true;
    };

    virtual ~CustomHitTargets() = default;

    // The parts shown right now, in the order they are drawn.
    virtual std::vector<Target> hit_targets() const = 0;

    // Acts on `name` as a click does, the control's own handler included. False when it has no such part, or the part
    // is disabled.
    virtual bool set_hit_target(const std::string& name, bool checked) = 0;
};
