#pragma once

#include "libslic3r/Utils.hpp"

namespace Slic3r::GUI {

// A selection handler can run again while wxWidgets is updating the previous selection.
class SettingsPageSwitch
{
public:
    bool pending() const { return m_pending; }

    template<class Page, class SwitchPage>
    void run(Page*& active, SwitchPage switch_page)
    {
        if (m_running) {
            m_pending = true;
            return;
        }

        ScopeGuard end_switch([this] { m_running = false; });
        m_running = true;
        bool canceled;
        do {
            m_pending = false;
            canceled = switch_page();
            // The latest selection may point back to the page whose controls were cleared.
            if (canceled)
                active = nullptr;
        } while (canceled || m_pending);
    }

private:
    bool m_running = false;
    bool m_pending = false;
};

} // namespace Slic3r::GUI
