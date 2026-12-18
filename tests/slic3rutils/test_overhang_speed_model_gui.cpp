#include <catch2/catch_test_macros.hpp>
#include <boost/any.hpp>
#include <string>
#include <vector>
#include <wx/string.h>

#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/Field.hpp"
#include "slic3r/GUI/GUI.hpp"

using namespace Slic3r;

namespace {

class TestCurveField : public GUI::CurveField
{
public:
    TestCurveField() : GUI::CurveField(*print_config_def.get("overhang_speed_model"), "overhang_speed_model#0") {}
    std::string value() { return boost::any_cast<std::string>(get_value()); }
};

} // namespace

TEST_CASE("The overhang speed model button holds the curve of the variant the tab shows", "[OverhangSpeedModel][GUI]")
{
    TestCurveField field;
    int changes = 0;
    field.m_on_change = [&](const std::string&, const boost::any&) { ++changes; };
    // The option group reads the string of a variant as wxString.
    field.set_value(boost::any(wxString::FromUTF8("10,90%;100,50%")), true);
    CHECK(field.value() == "10,90%;100,50%");
    field.set_value(std::string("25,40;100,20"));
    CHECK(field.value() == "25,40;100,20");
    // Objects whose curves differ show no value.
    field.set_value(boost::any());
    CHECK(field.value().empty());
    // Only the editor changes the curve.
    CHECK(changes == 0);
}

TEST_CASE("The editor of the overhang speed models sets the curve of each nozzle variant", "[OverhangSpeedModel][GUI]")
{
    const std::string key = "overhang_speed_model";
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_key_value(key, new ConfigOptionStrings{"", "10,90%;100,50%"});
    GUI::change_opt_value(config, key, std::vector<std::string>{"25,40;100,20", ""});
    CHECK(config.option<ConfigOptionStrings>(key)->values == std::vector<std::string>{"25,40;100,20", ""});
    // Reverting the button of one variant sets only its own curve.
    GUI::change_opt_value(config, key, std::string("50,30%;100,30%"), 1);
    CHECK(config.option<ConfigOptionStrings>(key)->values ==
          std::vector<std::string>{"25,40;100,20", "50,30%;100,30%"});
}
