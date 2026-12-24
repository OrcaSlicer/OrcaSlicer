#ifndef slic3r_GUI_TickCode_hpp_
#define slic3r_GUI_TickCode_hpp_

#include "libslic3r/CustomGCode.hpp"
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace Slic3r {
namespace GUI {

struct TickCode
{
    // Ordered by layer alone, so codes on one layer are equivalent, not equal.
    bool operator<(const TickCode& other) const { return other.tick > this->tick; }
    bool operator>(const TickCode& other) const { return other.tick < this->tick; }
    bool operator==(const TickCode& other) const
    {
        return other.tick == this->tick && other.type == this->type && other.extruder == this->extruder &&
               other.color == this->color && other.extra == this->extra && other.position == this->position;
    }

    int         tick = 0;
    CustomGCode::Type type = CustomGCode::ColorChange;
    int         extruder = 0;
    std::string color;
    std::string extra;
    // The moves slider's codes: where a stored code runs. Empty for one added since, which runs after its move.
    std::optional<CustomGCode::LayerPosition> position {};
};

class TickCodeInfo
{
    std::string pause_print_msg;
    bool        m_suppress_plus = false;
    bool        m_suppress_minus = false;
    bool        m_use_default_colors = false;

    std::vector<std::string>* m_colors{ nullptr };// reference to IMSlider::m_extruder_colors

    std::string get_color_for_tick(TickCode tick, CustomGCode::Type type, const int extruder);

public:
    // By layer. The codes of one layer keep the order they were added in, which decides which of them prints.
    std::multiset<TickCode> ticks{};
    CustomGCode::Mode   mode = CustomGCode::Undef;

    bool empty() const { return ticks.empty(); }
    void set_pause_print_msg(const std::string& message) { pause_print_msg = message; }

    bool add_tick(const int tick, CustomGCode::Type type, int extruder, double print_z);
    bool edit_tick(std::multiset<TickCode>::iterator it, double print_z);
    void switch_code(CustomGCode::Type type_from, CustomGCode::Type type_to);
    bool switch_code_for_tick(std::multiset<TickCode>::iterator it, CustomGCode::Type type_to, const int extruder);
    // Puts a code in the place of another one of its layer.
    std::multiset<TickCode>::iterator replace_tick(std::multiset<TickCode>::iterator it, const TickCode& code);
    void erase_all_ticks_with_code(CustomGCode::Type type);

    bool            has_tick_with_code(CustomGCode::Type type);
    bool            has_tick(int tick);
    // The last code of a type on a layer, which is the one that prints when there are more; ticks.end() for none.
    std::multiset<TickCode>::iterator find_last(int tick, CustomGCode::Type type);

    void suppress_plus(bool suppress) { m_suppress_plus = suppress; }
    void suppress_minus(bool suppress) { m_suppress_minus = suppress; }
    bool suppressed_plus() { return m_suppress_plus; }
    bool suppressed_minus() { return m_suppress_minus; }
    void set_default_colors(bool default_colors_on) { m_use_default_colors = default_colors_on; }

    void set_extruder_colors(std::vector<std::string>* extruder_colors) { m_colors = extruder_colors; }
};

}} // Slic3r

#endif // slic3r_GUI_TickCode_hpp_