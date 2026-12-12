#include "slic3r/GUI/SettingsPageSwitch.hpp"
#include <catch2/catch_test_macros.hpp>
#include <functional>

using Slic3r::GUI::SettingsPageSwitch;

TEST_CASE("A selection arriving as a page finishes is processed after the current switch", "[SettingsPageSwitch][Regression]")
{
    SettingsPageSwitch dispatch;
    int first, second;
    int* selected = &first;
    int* active = nullptr;
    int builds = 0;
    std::function<bool()> build = [&] {
        active = selected;
        if (++builds == 1) {
            selected = &second;
            dispatch.run(active, build);
        }
        return false;
    };
    dispatch.run(active, build);
    CHECK(active == &second);
    CHECK(builds == 2);
}

TEST_CASE("An interrupted page is rebuilt when it becomes the last selection again", "[SettingsPageSwitch][Regression]")
{
    SettingsPageSwitch dispatch;
    int page, other;
    int* selected = &page;
    int* active = nullptr;
    int builds = 0;
    std::function<bool()> build = [&] {
        if (active == selected)
            return false;
        active = selected;
        if (++builds == 1) {
            selected = &other;
            dispatch.run(active, build);
            selected = &page;
            dispatch.run(active, build);
            return dispatch.pending();
        }
        return false;
    };
    dispatch.run(active, build);
    CHECK(active == &page);
    CHECK(builds == 2);
}
