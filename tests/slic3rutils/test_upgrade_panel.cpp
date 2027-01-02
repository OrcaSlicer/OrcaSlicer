// why: match the GUI include order to avoid rpcndr.h byte/std::byte
// ambiguity in the Windows COM headers.
// why: wx/timer.h must precede DeviceManager.hpp (pulled in by UpgradePanel.hpp)
// because DeviceErrorDialog.hpp uses wxTimerEvent.
#ifdef WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
#endif

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <wx/timer.h>

#include "slic3r/GUI/UpgradePanel.hpp"
#include "slic3r/GUI/Widgets/SideTools.hpp"

using namespace Slic3r::GUI;

TEST_CASE("Update page keeps machine info only for normal connected status", "[UpgradePanel]")
{
    REQUIRE(upgrade_panel_should_show_machine_info(static_cast<int>(MonitorStatus::MONITOR_NORMAL)));
}

TEST_CASE("Update page clears machine info for non-connected monitor statuses", "[UpgradePanel]")
{
    const int status = GENERATE(
        static_cast<int>(MonitorStatus::MONITOR_UNKNOWN),
        static_cast<int>(MonitorStatus::MONITOR_NO_PRINTER),
        static_cast<int>(MonitorStatus::MONITOR_DISCONNECTED),
        static_cast<int>(MonitorStatus::MONITOR_DISCONNECTED_SERVER),
        static_cast<int>(MonitorStatus::MONITOR_DISCONNECTED) | static_cast<int>(MonitorStatus::MONITOR_DISCONNECTED_SERVER),
        static_cast<int>(MonitorStatus::MONITOR_CONNECTING));

    INFO("status = " << status);
    REQUIRE_FALSE(upgrade_panel_should_show_machine_info(status));
}

TEST_CASE("Update page clears machine info when a non-connected flag is combined with normal status", "[UpgradePanel]")
{
    const int non_connected_flag = GENERATE(
        static_cast<int>(MonitorStatus::MONITOR_NO_PRINTER),
        static_cast<int>(MonitorStatus::MONITOR_DISCONNECTED),
        static_cast<int>(MonitorStatus::MONITOR_DISCONNECTED_SERVER),
        static_cast<int>(MonitorStatus::MONITOR_CONNECTING));

    const int combined = static_cast<int>(MonitorStatus::MONITOR_NORMAL) | non_connected_flag;
    INFO("combined status = " << combined);
    REQUIRE_FALSE(upgrade_panel_should_show_machine_info(combined));
}
