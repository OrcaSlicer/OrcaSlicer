#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "Field.hpp"
#include "ColorPickerDialog.hpp"
#include "libslic3r/GCode/Thumbnails.hpp"
#include "wxExtensions.hpp"
#include "Plater.hpp"
#include "MainFrame.hpp"
#include "format.hpp"
#include "GUI_Utils.hpp"

#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/AppConfig.hpp"

#include <algorithm>
#include <boost/algorithm/string/erase.hpp>
#include <cfloat>
#include <boost/any.hpp>
#include <climits>
#include <boost/filesystem/operations.hpp>
#include <cmath>
#include "libslic3r/LocalesUtils.hpp"
#include <cstddef>
#include "libslic3r/Point.hpp"
#include "libslic3r/Config.hpp"
#include <cstdlib>
#include "libslic3r/Preset.hpp"
#include <limits>
#include "libslic3r/enum_bitmask.hpp"
#include <deque>
#include "libslic3r/libslic3r.h"
#include <map>
#include "libslic3r/Utils.hpp"
#include <functional>
#include <cstring>
#include "libslic3r/Color.hpp"
#include <regex>
#include <string>
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include "slic3r/GUI/Widgets/DropDown.hpp"
#include <utility>
#include <cstdint>
#include <vector>
#include <wx/event.h>
#include <wx/chartype.h>
#include <wx/gdicmn.h>
#include <wx/arrstr.h>
#include <wx/anybutton.h>
#include <wx/colour.h>
#include <wx/button.h>
#include <wx/brush.h>
#include <wx/pen.h>
#include <optional>
#include <variant>
#include <wx/image.h>
#include <wx/dcmemory.h>
#include <wx/dc.h>
#include <wx/dcgraph.h>
#include <wx/font.h>
#include <wx/numformatter.h>
#include <wx/settings.h>
#include <wx/string.h>
#include <wx/textctrl.h>
#include <wx/tglbtn.h>
#include <wx/spinctrl.h>
#include <wx/panel.h>
#include <wx/stattext.h>
#include <wx/tooltip.h>
#include <wx/notebook.h>
#include <wx/listbook.h>
#include <wx/tokenzr.h>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/format.hpp>
#include <wx/types.h>
#include "OG_CustomCtrl.hpp"
#include "MsgDialog.hpp"
#include "BitmapComboBox.hpp"
#include "PluginsConfigDialog.hpp"
#include "Widgets/Button.hpp"

// BBS
#include "Notebook.hpp"
#include "Widgets/CheckBox.hpp"
#include "Widgets/TextInput.hpp"
#include "Widgets/SpinInput.hpp"
#include "Widgets/ComboBox.hpp"
#include "Widgets/TextCtrl.h"

#include "../Utils/ColorSpaceConvert.hpp"
#include "../Utils/NetworkAgentFactory.hpp"
#include <wx/sizer.h>
#include <nlohmann/json.hpp>
#ifdef __WXOSX__
#define wxOSX true
#else
#define wxOSX false
#endif

namespace Slic3r { namespace GUI {

wxString double_to_string(double const value, const int max_precision /*= 4*/)
{
// Style_NoTrailingZeroes does not work on OSX. It also does not work correctly with some locales on Windows.
//	return wxNumberFormatter::ToString(value, max_precision, wxNumberFormatter::Style_NoTrailingZeroes);

	wxString s = wxNumberFormatter::ToString(value, max_precision, wxNumberFormatter::Style_None);

	// The following code comes from wxNumberFormatter::RemoveTrailingZeroes(wxString& s).
    // If number is in scientific format, trailing zeroes belong to the exponent and cannot be removed.
    if (s.find_first_of("eE") == wxString::npos) {
        // The separator ToString() wrote, from the UI locale, which can differ from the C locale's.
        const size_t posDecSep = s.find(wxNumberFormatter::GetDecimalSeparator());
	    // No decimal point => removing trailing zeroes irrelevant for integer number.
	    if (posDecSep != wxString::npos) {
		    // Find the last character to keep.
		    size_t posLastNonZero = s.find_last_not_of("0");
            // If it's the decimal separator itself, don't keep it either.
		    if (posLastNonZero == posDecSep)
		        -- posLastNonZero;
		    s.erase(posLastNonZero + 1);
		    // Remove sign from orphaned zero.
		    if (s.compare("-0") == 0)
		        s = "0";
		}
	}

    return s;
}

bool string_to_double_any_separator(wxString str, double* value)
{
    // The text may carry the UI locale's separator or the C locale's, and the two can differ.
    const char dec_sep = is_decimal_separator_point() ? '.' : ',';
    str.Replace(dec_sep == '.' ? ',' : '.', dec_sep, false);
    return str.ToDouble(value);
}

wxString get_thumbnail_string(const Vec2d& value)
{
    wxString ret_str = wxString::Format("%.2fx%.2f", value[0], value[1]);
    return ret_str;
}

wxString get_thumbnails_string(const std::vector<Vec2d>& values)
{
    wxString ret_str;
	for (size_t i = 0; i < values.size(); ++ i) {
		const Vec2d& el = values[i];
		ret_str += wxString::Format((i == 0) ? "%ix%i" : ", %ix%i", int(el[0]), int(el[1]));
	}
    return ret_str;
}

ThumbnailErrors validate_thumbnails_string(wxString& str, const wxString& def_ext = "PNG")
{
    std::string input_string = into_u8(str);

    str.Clear();

    auto [thumbnails_list, errors] = GCodeThumbnails::make_and_check_thumbnail_list(input_string);
    if (!thumbnails_list.empty()) {
        const auto& extentions = ConfigOptionEnum<GCodeThumbnailsFormat>::get_enum_names();
        for (const auto& [format, size] : thumbnails_list)
            str += format_wxstr("%1%x%2%/%3%, ", size.x(), size.y(), extentions[int(format)]);
        str.resize(str.Len() - 2);
    }

    return errors;
}

// Orca
wxString get_formatted_tooltip_text(const ConfigOptionDef& opt, const t_config_option_key& id)
{
    wxString tooltip = _(opt.tooltip);

    std::string parameter_name = id;
    std::string opt_key = id;
    int opt_idx = 0;

    const size_t hash_pos = static_cast<std::string>(id).find("#");

    if (hash_pos != std::string::npos) {
        parameter_name.replace(hash_pos, 1, "[");
        parameter_name += "]";

        std::string temp_str = id;
        boost::erase_head(temp_str, hash_pos + 1);
        size_t orig_opt_idx = atoi(temp_str.c_str());
        opt_idx = orig_opt_idx >= 0 ? orig_opt_idx : 0;

        boost::erase_tail(opt_key, opt_key.size() - hash_pos);
    }

    tooltip += (tooltip.empty() ? "" : "\n\n") + _(L("parameter name")) + ": " + parameter_name;

    // Orca:
    // We can't use Orca's default values as-is because they sometimes depend on other values.
    // Parent preset configuration values will be used instead.
    if (const Preset* print_parent_preset = wxGetApp().preset_bundle->prints.get_selected_preset_parent()) {
        const DynamicPrintConfig& parent_config = print_parent_preset->config;

        if (!parent_config.has(opt_key))
            return tooltip;

        wxString side_text = from_u8(opt.sidetext);

        // Orca: a small hack for `layers` side text: adding a space before it for better looking text
        if (opt.sidetext == L("layers"))
            side_text = " " + _(side_text);

        if (opt.type == coFloat || opt.type == coInt || opt.type == coPercent || opt.type == coFloatOrPercent || 
            opt.type == coFloats || opt.type == coInts || opt.type == coPercents || opt.type == coFloatsOrPercents) {
            double default_value = std::numeric_limits<double>::quiet_NaN();

            if (opt.type == coFloat)
                default_value = parent_config.option<ConfigOptionFloat>(opt_key)->value;
            else if (opt.type == coFloats) {
                if (opt.nullable) {
                    auto opt_floats_nullable = parent_config.option<ConfigOptionFloatsNullable>(opt_key);
                    if (!opt_floats_nullable->values.empty())
                        default_value = opt_floats_nullable->get_at(opt_idx);
                } else {
                    auto opt_floats = parent_config.option<ConfigOptionFloats>(opt_key);
                    if (!opt_floats->values.empty())
                        default_value = opt_floats->get_at(opt_idx);
                }
            }
            else if (opt.type == coInt)
                default_value = parent_config.option<ConfigOptionInt>(opt_key)->value;
            else if(opt.type == coInts) {
                if (opt.nullable) {
                    auto opt_ints_nullable = parent_config.option<ConfigOptionIntsNullable>(opt_key);
                    if (!opt_ints_nullable->values.empty())
                        default_value = opt_ints_nullable->get_at(opt_idx);
                } else {
                    auto opt_ints = parent_config.option<ConfigOptionInts>(opt_key);
                    if (!opt_ints->values.empty())
                        default_value = opt_ints->get_at(opt_idx);
                }
            }
            else if (opt.type == coPercent)
                default_value = parent_config.option<ConfigOptionPercent>(opt_key)->value;
            else if (opt.type == coPercents) {
                if (opt.nullable) {
                    auto opt_percents_nullable = parent_config.option<ConfigOptionPercentsNullable>(opt_key);
                    if (!opt_percents_nullable->values.empty())
                        default_value = opt_percents_nullable->get_at(opt_idx);
                } else {
                    auto opt_percents = parent_config.option<ConfigOptionPercents>(opt_key);
                    if (!opt_percents->values.empty())
                        default_value = opt_percents->get_at(opt_idx);
                }
            }
            else if (opt.type == coFloatOrPercent || opt.type == coFloatsOrPercents) {
                bool is_percent = false;
                if (opt.type == coFloatOrPercent) {
                    default_value = parent_config.option<ConfigOptionFloatOrPercent>(opt_key)->value;
                    is_percent = parent_config.option<ConfigOptionFloatOrPercent>(opt_key)->percent;
                } else if (opt.type == coFloatsOrPercents) {
                    if (opt.nullable) {
                        auto opt_floats_or_percents_nullable = parent_config.option<ConfigOptionFloatsOrPercentsNullable>(opt_key);
                        if (!opt_floats_or_percents_nullable->values.empty()) {
                            default_value = opt_floats_or_percents_nullable->get_at(opt_idx).value;
                            is_percent    = opt_floats_or_percents_nullable->get_at(opt_idx).percent;
                        }
                    } else {
                        auto opt_floats_or_percents = parent_config.option<ConfigOptionFloatsOrPercents>(opt_key);
                        if (!opt_floats_or_percents->values.empty()) {
                            default_value = opt_floats_or_percents->get_at(opt_idx).value;
                            is_percent    = opt_floats_or_percents->get_at(opt_idx).percent;
                        }
                    }
                }
                
                if (is_percent)
                    side_text = "%";
                else if (!side_text.empty()) {
                    static std::string postfix = " or %";
                    auto postfix_pos = side_text.find(postfix);
                    if (postfix_pos != std::string::npos)
                        side_text.erase(postfix_pos, postfix.length());
                }
            }

            if (!std::isnan(default_value))
                tooltip += "\n\n" + _(L("Default")) + ": " + _(double_to_string(default_value)) + _(side_text);

            if (opt.min > -FLT_MAX && opt.max < FLT_MAX) {
                tooltip += "\n" + _(L("Range")) + ": [" +
                    _(double_to_string(opt.min)) + _(side_text) + ", " +
                    _(double_to_string(opt.max)) + _(side_text) + "]";
            }
        } else if (opt.type == coBool || opt.type == coBools || opt.type == coString || opt.type == coStrings) {
            std::string default_value = "";

            if (opt.type == coString)
                default_value = parent_config.option<ConfigOptionString>(opt_key)->value;
            else if (opt.type == coStrings) {
                auto opt_strings = parent_config.option<ConfigOptionStrings>(opt_key);

                if (!opt_strings->values.empty())
                    default_value = opt_strings->get_at(opt_idx);
            }
            else if (opt.type == coBool)
                default_value = parent_config.option<ConfigOptionBool>(opt_key)->value != 0 ? "true" : "false";
            else if (opt.type == coBools) {
                if (opt.nullable) {
                    auto opt_bools_nullable = parent_config.option<ConfigOptionBoolsNullable>(opt_key);
                    if (!opt_bools_nullable->values.empty())
                        default_value = opt_bools_nullable->get_at(opt_idx) != 0 ? "true" : "false";
                } else {
                    auto opt_bools = parent_config.option<ConfigOptionBools>(opt_key);
                    if (!opt_bools->values.empty())
                        default_value = opt_bools->get_at(opt_idx) != 0 ? "true" : "false";
                }
            }

            tooltip += "\n\n" + _(L("Default")) + ": " +
                (default_value.empty() ? _(L("Empty string")) : _(default_value) + _(side_text));
        }
    }

    edit_tooltip(tooltip);

    return tooltip;
}

Field::~Field()
{
	if (m_on_kill_focus)
		m_on_kill_focus = nullptr;
	if (m_on_change)
		m_on_change = nullptr;
	if (m_back_to_initial_value)
		m_back_to_initial_value = nullptr;
	if (m_back_to_sys_value)
		m_back_to_sys_value = nullptr;
}

void Field::PostInitialize()
{
	auto color = wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOW);

	switch (m_opt.type)
	{
	case coPercents:
	case coFloats:
	case coStrings:
	case coBools:
	case coInts:
    // BBS
    case coEnums: {
		auto tag_pos = m_opt_id.find("#");
		if (tag_pos != std::string::npos)
			m_opt_idx = stoi(m_opt_id.substr(tag_pos + 1, m_opt_id.size()));
		break;
	}
	default:
		break;
	}

    // initialize m_unit_value
    m_em_unit = em_unit(m_parent);
    parent_is_custom_ctrl = dynamic_cast<OG_CustomCtrl*>(m_parent) != nullptr;

	BUILD();

    if (getWindow()) {
        if (m_opt.readonly) {
            this->disable();
        } else {
            this->enable();
        }
    }
}

// Values of width to alignments of fields
int Field::def_width()			{ return 8; }
int Field::def_width_wider()	{ return 12; }
int Field::def_width_thinner()	{ return 4; }

void Field::on_kill_focus()
{
	// call the registered function if it is available
    if (m_on_kill_focus!=nullptr)
        m_on_kill_focus(m_opt_id);
}

void Field::on_change_field()
{
//       std::cerr << "calling Field::_on_change \n";
    if (m_on_change != nullptr && !m_disable_change_event)
        m_on_change(m_opt_id, get_value());
}

void Field::on_back_to_initial_value()
{
	if (m_back_to_initial_value != nullptr && m_is_modified_value)
		m_back_to_initial_value(m_opt_id);
}

void Field::on_back_to_sys_value()
{
	if (m_back_to_sys_value != nullptr && m_is_nonsys_value)
		m_back_to_sys_value(m_opt_id);
}

void Field::on_edit_value()
{
    if (m_fn_edit_value)
        m_fn_edit_value(m_opt_id);
}

/// Fires the enable or disable function, based on the input.

void Field::toggle(bool en) { en && !m_opt.readonly ? enable() : disable(); }

wxString Field::get_tooltip_text(const wxString &default_string)
{
    wxString tooltip_text = get_formatted_tooltip_text(m_opt, m_opt_id);

    return tooltip_text.length() > 0 ? tooltip_text : default_string;
}

bool Field::is_matched(const std::string& string, const std::string& pattern)
{
	std::regex regex_pattern(pattern, std::regex_constants::icase); // use ::icase to make the matching case insensitive like /i in perl
	return std::regex_match(string, regex_pattern);
}

void Field::get_value_by_opt_type(wxString& str, const bool check_value/* = true*/)
{
	switch (m_opt.type) {
    case coInts:
    case coInt: {
        long val = 0;

        bool is_na_value = m_opt.nullable && str == m_na_value;

        if (is_na_value)
            val = ConfigOptionIntsNullable::nil_value();
        else if (!str.ToLong(&val)) {
            if (!check_value) {
                m_value.clear();
                break;
            }
            show_error(m_parent, _(L("Invalid number.")));
            set_value(int(val), true);
        }

        if (!m_opt.is_value_valid(double(val))) {
            if (!check_value) {
                m_value.clear();
                break;
            }

            if (!is_na_value) {
                // Orca: no need to check ranges for the nil value
                show_error(m_parent, _L("Value is out of range."));

                int min = static_cast<int>(m_opt.min);
                int max = static_cast<int>(m_opt.max);

                if (min > val) val = min;
                if (val > max) val = max;

                set_value(int(val), true);
            }
        }

        m_value = int(val);
        break;
    }
	case coPercent:
	case coPercents:
	case coFloats:
	case coFloat:{
		if (m_opt.type == coPercent && !str.IsEmpty() &&  str.Last() == '%')
			str.RemoveLast();
		else if (!str.IsEmpty() && str.Last() == '%')
        {
            if (!check_value) {
                m_value.clear();
                break;
            }

			wxString label = m_opt.full_label.empty() ? _(m_opt.label) : _(m_opt.full_label);
            show_error(m_parent, from_u8((boost::format(_utf8(L("%s can\u2019t be a percentage"))) % into_u8(label)).str()));
			set_value(double_to_string(m_opt.min), true);
			m_value = double(m_opt.min);
			break;
		}
        double val;

        bool is_na_value = m_opt.nullable && str == m_na_value;

        const char dec_sep = is_decimal_separator_point() ? '.' : ',';
        const char dec_sep_alt = dec_sep == '.' ? ',' : '.';
        // Replace the first incorrect separator in decimal number,
        // if this value doesn't "N/A" value in some language
        if (!is_na_value && str.Replace(dec_sep_alt, dec_sep, false) != 0)
            set_value(str, false);

        if (str == dec_sep)
            val = 0.0;
        else
        {
            if (is_na_value)
                val = ConfigOptionFloatsNullable::nil_value();
            else if (!str.ToDouble(&val))
            {
                if (!check_value) {
                    m_value.clear();
                    break;
                }
                show_error(m_parent, _(L("Invalid number.")));
                set_value(double_to_string(val), true);
            }
            if (!m_opt.is_value_valid(val))
            {
                if (!check_value) {
                    m_value.clear();
                    break;
                }
                std::string opt_key_without_idx = m_opt_id.substr(0, m_opt_id.find('#'));
                if (m_opt_id == "filament_flow_ratio") {
                    if (m_value.empty() || boost::any_cast<double>(m_value) != val) {
                        wxString msg_text = format_wxstr(_L("Value %s is out of range, continue?"), str);
//                        wxMessageDialog dialog(m_parent, msg_text, _L("Parameter validation") + ": " + m_opt_id, wxICON_WARNING | wxYES | wxNO);
                        WarningDialog dialog(m_parent, msg_text, _L("Parameter validation") + ": " + m_opt_id, wxYES | wxNO);
                        if (dialog.ShowModal() == wxID_NO) {
                            if (m_value.empty()) {
                                if (m_opt.min > val) val = m_opt.min;
                                if (val > m_opt.max) val = m_opt.max;
                            }
                            else
                                val = boost::any_cast<double>(m_value);
                            set_value(double_to_string(val), true);
                        }
                    }
                }
                else if(m_opt_id == "filament_retraction_distances_when_cut" || opt_key_without_idx == "retraction_distances_when_cut"){
                    if (m_value.empty() || boost::any_cast<double>(m_value) != val) {
                        wxString msg_text = format_wxstr(_L("Value %s is out of range. The valid range is from %d to %d."), str, m_opt.min, m_opt.max);
                        WarningDialog dialog(m_parent, msg_text, _L("Parameter validation") + ": " + m_opt_id, wxOK);
                        if (dialog.ShowModal()) {
                            if (m_value.empty()) {
                                if (m_opt.min > val) val = m_opt.min;
                                if (val > m_opt.max) val = m_opt.max;
                            }
                            else
                                val = boost::any_cast<double>(m_value);
                            set_value(double_to_string(val), true);
                        }
                    }
                }
                else if (!is_na_value) {
                    // Orca: no need to check ranges for the nil value
                    show_error(m_parent, _L("Value is out of range."));
                    if (m_opt.min > val) val = m_opt.min;
                    if (val > m_opt.max) val = m_opt.max;
                    set_value(double_to_string(val), true);
                }
            }
        }
        m_value = val;
		break; }
	case coString:
    case coStrings:
    case coFloatOrPercent:
    case coFloatsOrPercents: {
        if ((m_opt.type == coFloatOrPercent || m_opt.type == coFloatsOrPercents) && !str.IsEmpty() &&
            !(m_opt.nullable && str == m_na_value)) {
            bool update_control = false;
            wxString numeric_str = str;
            double val = 0.;

            const char dec_sep = is_decimal_separator_point() ? '.' : ',';
            const char dec_sep_alt = dec_sep == '.' ? ',' : '.';
            // Orca: normalize the decimal separator and optional unit before
            // detecting the percentage suffix and parsing the numeric part.
            update_control |= numeric_str.Replace(dec_sep_alt, dec_sep, false) != 0;
            update_control |= numeric_str.Replace(" ", "", true) != 0;
            const bool has_literal_unit = numeric_str.EndsWith("mm");
            if (has_literal_unit) {
                numeric_str.RemoveLast(2);
                update_control = true;
            }
            bool is_percent = !numeric_str.IsEmpty() && numeric_str.Last() == '%';
            if (is_percent)
                numeric_str.RemoveLast();

            if ((has_literal_unit && is_percent) || !numeric_str.ToDouble(&val) || !std::isfinite(val)) {
                if (!check_value) {
                    m_value.clear();
                    break;
                }
                show_error(m_parent, _L("Invalid number."));
                numeric_str = double_to_string(std::clamp(0., double(m_opt.min), double(m_opt.max)));
                is_percent = false;
                update_control = true;
            } else {
                const bool looks_like_missing_percent = !is_percent && !has_literal_unit &&
                    ((m_opt.sidetext.rfind("mm/s") != std::string::npos && val > m_opt.max) ||
                     (m_opt.sidetext.rfind("mm ") != std::string::npos && val > m_opt.max_literal));
                // Orca: validate explicit percentages and literal values before
                // asking whether an otherwise valid literal was meant as a percentage.
                const bool out_of_range = !m_opt.is_value_valid(val);
                if (out_of_range) {
                    if (!check_value) {
                        m_value.clear();
                        break;
                    }
                    show_error(m_parent, _L("Value is out of range."));
                    val = std::clamp(val, double(m_opt.min), double(m_opt.max));
                    // Orca: retain the inferred percent unit when clamping a
                    // suspicious unitless value, so 2000 becomes 100%, not 100 mm.
                    is_percent |= looks_like_missing_percent;
                    numeric_str = double_to_string(val);
                    update_control = true;
                } else {
                    const bool value_changed = m_value.empty() || into_u8(str) != boost::any_cast<std::string>(m_value);
                    if (looks_like_missing_percent && value_changed) {
                        if (!check_value) {
                            m_value.clear();
                            break;
                        }

                        const std::string sidetext = m_opt.sidetext.rfind("mm/s") != std::string::npos ? "mm/s" : "mm";
                        const wxString stVal       = numeric_str;
                        const wxString msg_text    = from_u8((boost::format(_utf8(L("Is it %s%% or %s %s?"))) %
                                                              stVal % stVal % sidetext).str());
                        WarningDialog dialog(m_parent, msg_text, _L("Parameter validation") + ": " + m_opt_id, wxYES | wxNO);
                        dialog.SetButtonLabel(wxID_YES, stVal + "%");
                        dialog.SetButtonLabel(wxID_NO, stVal + " " + _L(sidetext));
                        dialog.GetSizer()->SetSizeHints(&dialog);
                        dialog.Fit();
                        dialog.CenterOnParent();
                        is_percent = dialog.ShowModal() == wxID_YES;
                        update_control = true;
                    }
                }

                // Orca: also enforce the literal limit after clamping an explicit mm input.
                if (!is_percent && m_opt.sidetext.rfind("mm ") != std::string::npos && val > m_opt.max_literal) {
                    if (!check_value) {
                        m_value.clear();
                        break;
                    }
                    if (!out_of_range)
                        show_error(m_parent, _L("Value is out of range."));
                    val = m_opt.max_literal;
                    numeric_str = double_to_string(val);
                    update_control = true;
                }
            }

            if (update_control) {
                str = numeric_str + (is_percent ? "%" : "");
                set_value(str, true);
            }
        }
        if (m_opt.opt_key == "thumbnails") {
            wxString        str_out = str;
            ThumbnailErrors errors  = validate_thumbnails_string(str_out);
            if (errors != enum_bitmask<ThumbnailError>()) {
                set_value(str_out, true);
                wxString error_str;
                if (errors.has(ThumbnailError::InvalidVal))
                    error_str += format_wxstr(_L("Invalid input format. Expected vector of dimensions in the following format: \"%1%\""),
                                              "XxY/EXT, XxY/EXT, ...");
                if (errors.has(ThumbnailError::OutOfRange)) {
                    if (!error_str.empty())
                        error_str += "\n\n";
                    error_str += _L("Input value is out of range");
                }
                if (errors.has(ThumbnailError::InvalidExt)) {
                    if (!error_str.empty())
                        error_str += "\n\n";
                    error_str += _L("Some extension in the input is invalid");
                }
                show_error(m_parent, error_str);
            } else if (str_out != str) {
                str = str_out;
                set_value(str, true);
            }
        } else if (m_opt.opt_key == "sparse_infill_rotate_template" || m_opt.opt_key == "solid_infill_rotate_template") {
            std::string ustr(str.utf8_string());
            if (!ConfigOptionFloats::validate_string(ustr)) {
                
                // Orca: Keyboard layout corrector
                // A set of meta commands in an incorrect keyboard layout breaks the command structure.
                // There is an attempt to automatically correct this before the string is critically distorted.
                // The layout table contains the correspondence of the pressed national letter in the English layout.
                if (wxGetApp().app_config->get("keyboard_layout_corrector") == "true") {
                    for (char& ch : ustr) { 
                        if (static_cast<unsigned char>(ch) > 127) { // has any unicode symbol
                            std::wstring wstr(str.ToStdWstring());

                            // Orca: AI generated table
                            // It works best with Cyrillic, Greek, and Armenian layouts.
                            // For other world-wide layouts that do not support capitals letters, there may be limitations in the definition.
                            static std::wstring const in_keyboard_layout[]{
                                L"ФΑԱㅁちაשฤओش", L"фαաฟो", // A a
                                L"ИΒԲㅠこბנฺऑذ", L"иβբิॉ", // B b
                                L"СΨՑㅊそცבฉणزؤ", L"сψցแ", // C c
                                L"ВΔԴㅇしდגฏअي", L"вδդก", // D d
                                L"УΕԵㄸいეקฎआث", L"уεำ", // E e
                                L"АΦՖㄹはფכโइب", L"аφֆด", // F f
                                L"ПΓԳㅎきგעฌउل", L"пγգเ", // G g
                                L"РΗՀㅗくჰי็ا", L"рηհ้", // H h
                                L"ШΙԻㅑにიןณه", L"шιիร", // I i
                                L"ОΞՃㅓまჯח๋ت", L"оξճ่", // J j
                                L"ЛΚԿㅏのკלษकن", L"лκկา", // K k
                                L"ДΛԼㅣりლךศतमم", L"дλլส", // L l
                                L"ЬΜՄㅡもმצ؟सپة", L"ьμմท", // M m
                                L"ТΝՆㅜみמ์लدى", L"тνնื", // N n
                                L"ЩЎΟՈㅒらოםฯऐخ", L"щўοոน", // O o
                                L"ЗΠՉㅖせპפญएح", L"зπչㅔย", // P p
                                L"ЙՔㅃたქ๐औض", L"йքㅂๆ", // Q q
                                L"КΡՐㄲすრרฑईق", L"кρրㄱพ", // R r
                                L"ЫІΣՍㄴとსדฆس", L"ыіσսห", // S s
                                L"ЕΤՏㅆかאธऊف", L"еτտㅅะ", // T t
                                L"ГΘՒㅕなუו๊ع", L"гθւี", // U u
                                L"МΩՎㅍひვהฮر", L"мωվอ", // V v
                                L"ЦԾㅉてწص", L"цςծㅈไ", // W w
                                L"ЧΧԽㅌさხסطء", L"чχխป", // X x
                                L"НΥՅㅛんყטํغ", L"нυյั", // Y y
                                L"ЯΖՁㅋつზזظئ", L"яζձผ", // Z z
                                L"ЁҐّろ՜×", L"ёґ÷", // ~ `
                                L"Хほฐढ", L"хบडج", // { [
                                L"ЪЇへฅञ", L"ъїลچ", // } ]
                                L"Жれซछ", L"жวचکك", // : ;
                                L"ЭЄけठ", L"эєงटگ", // " '
                                L"Бねฒषو", L"бม", // < ,
                                L"Юるฬ", L"юใ", // > .
                                L"№" // #
                            };
                            
                            static std::string const out_symbol{"AaBbCcDdEeFfGgHhIiJjKkLlMmNnOoPpQqRrSsTtUuVvWwXxYyZz~`{[}]:;\"'<,>.#"};
                            for (int i = 0; i < out_symbol.size(); i++) {
                                std::wstring kb = in_keyboard_layout[i];
                                std::string out_string(out_symbol.substr(i, 1));
                                std::wstring out_char(out_string.begin(), out_string.end());
                                if (!kb.empty()) {
                                    std::wregex kbstr(L"([" + kb + L"])");
                                    wstr = std::regex_replace(wstr, kbstr, out_char);
                                }
                            }
                            ustr = wxString(wstr).utf8_string();
                            break;
                        }
                    }                
                }
                
                // adjustment of the unnecessary separators
                ustr = std::regex_replace(ustr, std::regex("\\s*;+\\s*;?\\s*"), ";");

                // adjustment of the decimal separator
                if (wxGetApp().app_config->get("decimal_separator_corrector") == "true")
                    ustr = std::regex_replace(ustr, std::regex("(\\d)(,)(\\d+[^,.\\d\\s+\\-])"), "$1.$3");

                // validate density percents
                std::string v;
                std::smatch match;

                // remove all unnecessary zeros 
                std::regex pattern("([Dd][+\\-]?)([\\d.]*[<>]?[:=][+\\-]?)?([\\d.]*%?)"); 
                while (std::regex_search(ustr, match, pattern)) {
                    v += match.prefix().str() + match[1].str() + match[2].str();
                    std::string match_str(match[3].str());
                    if (!match_str.empty()) {
                        if (match_str.back() == '%') {
                            v += match_str;
                        } else {
                            size_t r(match_str.find_first_of("0123456789."));
                            if (r < match_str.length()) {
                                v += match_str.substr(0, r);
                                double number(atof_decimal_point(&match_str[r]));
                                v += get_str_value_wo_zeros(number) + ((number > 1) ? "%" : "");
                            } else
                                v += match_str;
                        }
                    }
                    ustr = match.suffix().str();
                }
                ustr = v + ustr;
                v    = "";

                std::string const a_zone    = u8"[+\\-_]?[\\d.]+(?::[\\d.]+)?%?;?";
                std::string const d_zone    = u8"[Dd](?:[+\\-]?[\\d.]+[<>]?[:=][+\\-]?[\\d.]*%?;?|(?:(?:[+\\-]?[\\d.]+)?[<>]?[:=])?[+\\-]?[\\d.]+%?);?";
                std::string const xy_zone   = u8"(?:X[_\\-]?Y?|x[_\\-]?y?|[Yy])[+\\-_]?[\\d.]+(?::[\\d.]+)?(?:[&@%\'\"]|cm?|mm?)?;?";
                std::string const z_joint   = u8"[\\\\^~/NnZz$LlUuQq#COoM|]";
                std::string const z_zone    = u8"[BT]|" + z_joint + u8"+(?:[+\\-]?[\\d.]*(?::?[\\d.]+)(?:[@&%#\'\"]|cm?|mm?)?|B[#-]?|T[#_-]?)?";
                std::string const r_zone    = u8"\\*?\\d*";
                std::string const rz_zone   = u8"(?:(?:" + z_zone + u8");?(?:" + r_zone + u8")?|(?:" + r_zone + u8");?(?:" + z_zone + u8")|" + r_zone + u8")?!?";
                std::string const ps_sparse = u8"[BT]!?|#[\\d.]+!?|(?:(?:" + a_zone + u8")(?:A" + a_zone + u8"|" + d_zone + u8"|" + xy_zone + u8")*|(?:A" + a_zone + u8"|" + d_zone + u8"|" + xy_zone + u8")+)" + rz_zone;
                std::string const ps_solid  = u8"#[\\d.]+!?|(?:(?:" + a_zone + u8")(?:A" + a_zone + u8"|" + xy_zone + u8")*|(?:A" + a_zone + u8"|" + xy_zone + u8")+)" + rz_zone;
                std::string ps = (m_opt.opt_key == "sparse_infill_rotate_template") ? ps_sparse : ps_solid;

                // remove double joints
                ustr = std::regex_replace(ustr, std::regex("(" + z_joint + ")" + z_joint + "+"), "$1");
                ustr = std::regex_replace(ustr, std::regex("([:=])[:=]+"), "$1");

                // split into separate commands
                while (std::regex_search(ustr, match, std::regex(ps)) && ustr != "") {
                    for (std::ssub_match const &x : match) v += x.str() + ", ";
                    ustr = match.suffix().str();
                }
                v = v.substr(0, v.length() - 2);
                try {
                    this->set_value(from_u8(v), true);
                    m_value = into_u8(v);
                } catch (...) {
                    show_error(m_parent, format_wxstr(_L("This parameter expects a valid template.")));
                    wxString old_value(boost::any_cast<std::string>(m_value));
                    this->set_value(old_value, true); // Revert to previous value
                }
            } else {
                // Valid string, so update m_value with the new string from the control.
                m_value = into_u8(str);
            }
            break;
        } else if (m_opt.opt_key == "bed_exclude_volumes" || m_opt.opt_key == "extruder_bed_exclude_volumes") {
            const std::string definition = into_u8(str);
            if (!is_valid_bed_exclude_volumes_string(definition, std::numeric_limits<double>::max())) {
                show_error(m_parent, _L("Invalid collision volume format. Use XxY, XxY, ... or ZMIN..ZMAX;XxY, XxY, ... and separate multiple volumes with |."));
                const std::string old_value = m_value.empty() ? std::string{} : boost::any_cast<std::string>(m_value);
                set_value(from_u8(old_value), true);
                break;
            }
        } else if (m_opt.opt_key == "extra_solid_infills") {
            std::string ustr(str.utf8_string());
            // New rule: accept either interval form (N or N#K) or explicit list (e.g. 1,7,9), with optional quotes.
            const std::regex rx_interval(u8R"(^\s*['"]?\s*\d+\s*(?:#\s*\d*)?\s*['"]?\s*$)");
            // List entries may be plain numbers or number with optional #K count, e.g., 5, 9#2, 18
            const std::regex rx_list(u8R"(^\s*['"]?\s*\d+(?:\s*#\s*\d*)?(?:\s*,\s*\d+(?:\s*#\s*\d*)?)*\s*['"]?\s*$)");
            bool is_valid = ustr.empty() || std::regex_match(ustr, rx_interval) || std::regex_match(ustr, rx_list);
            if (!is_valid) {
                show_error(m_parent, format_wxstr(_L("Invalid pattern. Use N, N#K, or a comma-separated list with optional #K per entry. Examples: 5, 5#2, 1,7,9, 5,9#2,18.")));
                wxString old_value(boost::any_cast<std::string>(m_value));
                this->set_value(old_value, true); // Revert to previous value
            }
            // Valid string or empty, so update m_value with the new string from the control.
            m_value = into_u8(str);
            break;
        }

        m_value = into_u8(str);
		break; }
    case coPoint:{
        Vec2d out_value;
        str.Replace(" ", wxEmptyString, true);
        if (!str.IsEmpty()) {
            bool              invalid_val      = true;
            double            x, y;
            wxStringTokenizer thumbnail(str, "x");
            if (thumbnail.HasMoreTokens()) {
                wxString x_str = thumbnail.GetNextToken();
                if (x_str.ToDouble(&x) && thumbnail.HasMoreTokens()) {
                    wxString y_str = thumbnail.GetNextToken();
                    if (y_str.ToDouble(&y) && !thumbnail.HasMoreTokens()) {
                        out_value  = Vec2d(x, y);
                        invalid_val = false;
                    }
                }
            }

            if (invalid_val) {
                wxString text_value;
                if (!m_value.empty()) text_value = get_thumbnail_string(boost::any_cast<Vec2d>(m_value));
                set_value(text_value, true);
                show_error(m_parent, format_wxstr(_L("Invalid format. Expected vector format: \"%1%\""), "XxY, XxY, ..."));
            }
        }

        m_value = out_value;
        break; }

    case coPoints: {
        std::vector<Vec2d> out_values;
        str.Replace(" ", wxEmptyString, true);
        const bool bed_exclusion_volume_syntax = m_opt_id == "bed_exclude_area" &&
            (str.Find("|") != wxNOT_FOUND || (str.Find("..") != wxNOT_FOUND && str.Find(";") != wxNOT_FOUND));
        if (bed_exclusion_volume_syntax) {
            // Leave volume validation and the copy prompt to the printer tab.
            m_value = into_u8(str);
            break;
        }
        if (!str.IsEmpty()) {
            bool invalid_val = false;
            wxStringTokenizer points(str, ",");
            while (points.HasMoreTokens()) {
                wxString token = points.GetNextToken();
                double x, y;
                wxStringTokenizer thumbnail(token, "x");
                if (thumbnail.HasMoreTokens()) {
                    wxString x_str = thumbnail.GetNextToken();
                    if (x_str.ToDouble(&x) && thumbnail.HasMoreTokens()) {
                        wxString y_str = thumbnail.GetNextToken();
                        if (y_str.ToDouble(&y) && !thumbnail.HasMoreTokens()) {
                            out_values.push_back(Vec2d(x, y));
                            continue;
                        }
                    }
                }
                invalid_val = true;
                break;
            }

            if (invalid_val) {
                wxString text_value;
                if (!m_value.empty() && boost::any_cast<std::vector<Vec2d>>(&m_value) != nullptr)
                    text_value = get_thumbnails_string(boost::any_cast<std::vector<Vec2d>>(m_value));
                set_value(text_value, true);
                show_error(m_parent, format_wxstr(_L("Invalid format. Expected vector format: \"%1%\""), "XxY, XxY, ..."));
                break;
            }
        }

        if (m_opt_id == "bed_exclude_area" && out_values.size() > 1 && !is_valid_bed_exclude_area(out_values)) {
            wxString text_value;
            if (const auto *previous_values = boost::any_cast<std::vector<Vec2d>>(&m_value); previous_values != nullptr)
                text_value = from_u8(ConfigOptionPoints(*previous_values).serialize());
            set_value(text_value, true);
            show_error(m_parent, _L("The excluded bed area is invalid. It must be a simple, non-self-intersecting polygon."));
            break;
        }

        m_value = out_values;
        break; }

	default:
		break;
	}
}

void Field::msw_rescale()
{
	// update em_unit value
	m_em_unit = em_unit(m_parent);
}

void Field::sys_color_changed()
{
#ifdef _WIN32
	if (wxWindow* win = this->getWindow())
		wxGetApp().UpdateDarkUI(win);
#endif
}

std::vector<std::deque<wxWindow *>**> spools;
std::vector<std::deque<wxWindow *>*> spools2;

void switch_window_pools()
{
    for (auto p : spools) {
        spools2.push_back(*p);
        *p = new std::deque<wxWindow*>;
    }
}

void release_window_pools()
{
    for (auto p : spools2) {
        delete p;
    }
    spools2.clear();
}

// ORCA: wxWidgets updates the fonts and minimum sizes of a window for another scale when its top-level window gets a
// DPI change, but not when the window is moved to a top-level window with another scale. The pools are shared by the
// main window and the settings dialog, which can be on monitors with different scaling. Without the update the sizes
// of such a control stay those of the other scale, and every later DPI change scales them from there.
static void reparent_pooled(wxWindow* win, wxWindow* parent)
{
#ifdef __WXMSW__
    const wxSize old_dpi = win->GetDPI();
#endif
    win->Reparent(parent);
#ifdef __WXMSW__
    const wxSize new_dpi = win->GetDPI();
    if (new_dpi != old_dpi)
        win->MSWUpdateOnDPIChange(old_dpi, new_dpi);
#endif
}

// ORCA: A control from a pool was made for the scale of that time, and nobody rescales it while it waits there
static void rescale_reused(wxWindow*) {} // wxTextCtrl
static void rescale_reused(::TextInput* win) { win->Rescale(); } // ComboBox as well
static void rescale_reused(SpinInput* win) { win->Rescale(); }
static void rescale_reused(::CheckBox* win) { win->Rescale(); }

template<typename T>
struct Builder
{
    Builder()
    {
        pool_ = new std::deque<wxWindow*>;
        spools.push_back(&pool_);
    }

    template<typename... Args>
    T *build(wxWindow * p, Args ...args)
    {
        if (pool_->empty()) {
            auto t = new T(p, args...);
            t->SetClientData(pool_);
            return t;
        }
        auto t = dynamic_cast<T*>(pool_->front());
        pool_->pop_front();
        reparent_pooled(t, p);
        t->Enable();
        t->Show();
        rescale_reused(t);
        return t;
    }
    std::deque<wxWindow*>* pool_;
};

struct wxEventFunctorRef
{
    wxEventFunctor * func;
};

wxEventFunctor & wxMakeEventFunctor(const int, wxEventFunctorRef func)
{
    return *func.func;
}

struct myEvtHandler : wxEvtHandler
{
    void UnbindAll()
    {
        size_t cookie;
        for (wxDynamicEventTableEntry *entry = GetFirstDynamicEntry(cookie);
                entry;
                entry = GetNextDynamicEntry(cookie)) {
            // In Field, All Bind has id, but for TextInput, ComboBox, SpinInput, all not
            if (entry->m_id != wxID_ANY && entry->m_lastId == wxID_ANY)
                Unbind(entry->m_eventType,
                    wxEventFunctorRef{entry->m_fn},
                    entry->m_id,
                    entry->m_lastId,
                    entry->m_callbackUserData);
            //DoUnbind(entry->m_id, entry->m_lastId, entry->m_eventType, *entry->m_fn, entry->m_callbackUserData);
        }
    }
};

static void unbind_events(wxEvtHandler *h)
{
    static_cast<myEvtHandler *>(h)->UnbindAll();
}

void free_window(wxWindow *win)
{
#if !defined(__WXGTK__)
    unbind_events(win);
    for (auto c : win->GetChildren())
        if (dynamic_cast<wxTextCtrl*>(c))
            unbind_events(c);
    win->Hide();
    if (auto sizer = win->GetContainingSizer())
        sizer->Clear();
    reparent_pooled(win, wxGetApp().mainframe);
    if (win->GetClientData())
        reinterpret_cast<std::deque<wxWindow *>*>(win->GetClientData())->push_back(win);
    else
        // Not from a Builder pool, so nothing reuses it. Deferred, as this can run from one of its own event handlers.
        wxGetApp().ScheduleForDestruction(win);
#else
    delete win;
#endif
}

template<class T>
bool is_defined_input_value(wxWindow* win, const ConfigOptionType& type)
{
    if (!win || (static_cast<T*>(win)->GetValue().empty() && type != coString && type != coStrings && type != coPoints && type != coPoint))
        return false;
    return true;
}

void TextCtrl::BUILD() {
    auto size = wxSize(def_width_wider() * m_em_unit, wxDefaultCoord);
    if (m_opt.height >= 0) size.SetHeight(m_opt.height*m_em_unit);
    if (m_opt.width >= 0) size.SetWidth(m_opt.width*m_em_unit);

	wxString text_value = wxString("");

	switch (m_opt.type) {
	case coFloatOrPercent:
	{
		text_value = double_to_string(m_opt.default_value->getFloat());
		if (m_opt.get_default_value<ConfigOptionFloatOrPercent>()->percent)
			text_value += "%";
		break;
	}
	case coPercent:
	{
		text_value = wxString::Format(_T("%i"), int(m_opt.default_value->getFloat()));
		text_value += "%";
		break;
	}
	case coPercents:
	case coFloats:
	case coFloat:
	{
		double val = m_opt.type == coFloats ?
			m_opt.get_default_value<ConfigOptionFloats>()->get_at(m_opt_idx) :
			m_opt.type == coFloat ?
				m_opt.default_value->getFloat() :
				m_opt.get_default_value<ConfigOptionPercents>()->get_at(m_opt_idx);
		text_value = double_to_string(val);
        m_last_meaningful_value = text_value;
		break;
	}
	case coString:
		text_value = m_opt.get_default_value<ConfigOptionString>()->value;
		break;
	case coStrings:
	{
		const ConfigOptionStrings *vec = m_opt.get_default_value<ConfigOptionStrings>();
		if (vec == nullptr || vec->empty()) break; //for the case of empty default value
		text_value = vec->get_at(m_opt_idx);
		// For multiline fields, unescape newlines and other escape sequences
		if (m_opt.multiline) {
			std::string unescaped_value;
			if (unescape_string_cstyle(text_value.ToStdString(), unescaped_value)) {
				text_value = wxString::FromUTF8(unescaped_value);
			}
		}
		break;
	}
    case coPoint:
        text_value = get_thumbnail_string(m_opt.get_default_value<ConfigOptionPoint>()->value);
        break;
    case coPoints:
        text_value = get_thumbnails_string(m_opt.get_default_value<ConfigOptionPoints>()->values);
        break;
	default:
		break;
	}

	// BBS: new param ui style
    // const long style = m_opt.multiline ? wxTE_MULTILINE : wxTE_PROCESS_ENTER/*0*/;
    static Builder<wxTextCtrl> builder1;
    static Builder<::TextInput> builder2;
    auto temp = m_opt.multiline
        ? (wxWindow*)builder1.build(m_parent, wxID_ANY, "", wxDefaultPosition, size, wxTE_MULTILINE)
        : builder2.build(m_parent, "", "", "", wxDefaultPosition, size, wxTE_PROCESS_ENTER);
    // multiline: temp is a plain wxTextCtrl whose SetLabel() asserts in wx 3.3+.
    // Only set the label on the TextInput composite.
    if (!m_opt.multiline)
        temp->SetLabel(_L(m_opt.sidetext));
	auto text_ctrl = m_opt.multiline ? (wxTextCtrl *)temp : ((TextInput *) temp)->GetTextCtrl();
    if (m_opt.multiline) {
        // ORCA: Size it as a new control is sized: the given size is the size and the minimum size, and where no
        // height is given it is the default of an empty control. A control from the pool otherwise keeps those of
        // the field it was used for before, and a field in a sizer gets its height from the minimum size.
        text_ctrl->ChangeValue(wxString());
        temp->InvalidateBestSize();
        temp->SetInitialSize(size);
    }
    text_ctrl->SetValue(text_value);
    if (!m_opt.multiline)
        temp->SetSize(size);
    m_combine_side_text = !m_opt.multiline;
    if (parent_is_custom_ctrl && m_opt.height < 0)
        opt_height = (double) text_ctrl->GetSize().GetHeight() / m_em_unit;
    if (m_opt.is_code)
        temp->SetFont(Slic3r::GUI::wxGetApp().normal_font());

    if(m_opt.multiline){
        temp->SetForegroundColour(StateColor::darkModeColorFor(wxColour("#262E30"))); // only effects wxTextCtrl
        temp->SetBackgroundColour(StateColor::darkModeColorFor(*wxWHITE));
    }

	wxGetApp().UpdateDarkUI(temp);

    if (! m_opt.multiline && !wxOSX)
		// Only disable background refresh for single line input fields, as they are completely painted over by the edit control.
		// This does not apply to the multi-line edit field, where the last line and a narrow frame around the text is not cleared.
		temp->SetBackgroundStyle(wxBG_STYLE_PAINT);
#ifdef __WXOSX__
    textctrl_set_substitutions(text_ctrl, m_opt.is_code);
#endif // __WXOSX__

	temp->SetToolTip(get_tooltip_text(text_value));

    if (!m_opt.multiline) {
        text_ctrl->Bind(wxEVT_TEXT_ENTER, ([
#if !defined(__WXGTK__)
            temp,
#endif // __WXGTK__
            this](wxEvent &e)
        {
#if !defined(__WXGTK__)
            e.Skip();
            temp->GetToolTip()->Enable(true);
#endif // __WXGTK__
            EnterPressed enter(this);
            propagate_value();
        }), text_ctrl->GetId());
    } else {
        // Orca: adds logic that scrolls the parent if the text control doesn't have focus
        text_ctrl->Bind(wxEVT_MOUSEWHEEL, [text_ctrl](wxMouseEvent& event) {
            if (text_ctrl->HasFocus() && text_ctrl->GetScrollRange(wxVERTICAL) != 1)
                event.Skip(); // don't consume the event so that the text control will scroll
            else
                text_ctrl->GetParent()->ScrollLines((event.GetWheelRotation() > 0 ? -1 : 1) * event.GetLinesPerAction());
        });
    }

	text_ctrl->Bind(wxEVT_LEFT_DOWN, ([temp](wxEvent &event)
	{
		//! to allow the default handling
		event.Skip();
		//! eliminating the g-code pop up text description
		bool flag = false;
#ifdef __WXGTK__
		// I have no idea why, but on GTK flag works in other way
		flag = true;
#endif // __WXGTK__
		temp->GetToolTip()->Enable(flag);
	}), text_ctrl->GetId());

	temp->Bind(wxEVT_KILL_FOCUS, ([
#if !defined(__WXGTK__)
		temp,
#endif // __WXGTK__
		this](wxEvent &e)
	{
		e.Skip();
#if !defined(__WXGTK__)
		temp->GetToolTip()->Enable(true);
#endif // __WXGTK__
        if (!bEnterPressed)
            propagate_value();
	}), temp->GetId());
        /*
	// select all text using Ctrl+A
	temp->Bind(wxEVT_CHAR, ([temp](wxKeyEvent& event)
	{
		if (wxGetKeyState(wxKeyCode('A')) && wxGetKeyState(WXK_CONTROL))
			temp->SetSelection(-1, -1); //select all
		event.Skip();
	}));
*/
    // recast as a wxWindow to fit the calling convention
    window = dynamic_cast<wxWindow*>(temp);
}

bool TextCtrl::value_was_changed()
{
    if (m_value.empty())
        return true;

    boost::any val = m_value;
    wxString   ret_str = text_ctrl()->GetValue(); // BBS
    // update m_value!
    // ret_str might be changed inside get_value_by_opt_type
    get_value_by_opt_type(ret_str);

    switch (m_opt.type) {
    case coInt:
        return boost::any_cast<int>(m_value) != boost::any_cast<int>(val);
    case coPercent:
    case coPercents: {
        if (m_opt.nullable && std::isnan(boost::any_cast<double>(m_value)) &&
                              std::isnan(boost::any_cast<double>(val)))
            return false;
        return boost::any_cast<double>(m_value) != boost::any_cast<double>(val);
    }
    case coFloats:
    case coFloat: {
        if (m_opt.nullable && std::isnan(boost::any_cast<double>(m_value)) &&
                              std::isnan(boost::any_cast<double>(val)))
            return false;
        return !is_approx(boost::any_cast<double>(m_value), boost::any_cast<double>(val));
    }
    case coString:
    case coStrings:
    case coFloatOrPercent:
    case coFloatsOrPercents:
        return boost::any_cast<std::string>(m_value) != boost::any_cast<std::string>(val);
    default:
        return true;
    }
}

void TextCtrl::propagate_value()
{
    if (!is_defined_input_value<wxTextCtrl>(text_ctrl(), m_opt.type)) { // BBS
		// on_kill_focus() cause a call of OptionsGroup::reload_config(),
		// Thus, do it only when it's really needed (when undefined value was input)
        if (!m_value.empty()) // BBS: null value
            on_kill_focus();
	} else if (value_was_changed())
        on_change_field();
}

void TextCtrl::set_value(const boost::any& value, bool change_event/* = false*/) {
    m_disable_change_event = !change_event;

    if (m_opt.nullable) {
        const bool m_is_na_val = value.empty() || (boost::any_cast<wxString>(value) == _(L("N/A")));
        if (!m_is_na_val)
            m_last_meaningful_value = value;
    }

    text_ctrl()->SetValue(value.empty() ? wxString() : boost::any_cast<wxString>(value));
    m_disable_change_event = false;

    if (!change_event) {
        wxString ret_str = text_ctrl()->GetValue();
        /* Update m_value to correct work of next value_was_changed().
         * But after checking of entered value, don't fix the "incorrect" value and don't show a warning message,
         * just clear m_value in this case.
         */
        get_value_by_opt_type(ret_str, false);
    }
}

void TextCtrl::set_last_meaningful_value()
{
    text_ctrl()->SetValue(boost::any_cast<wxString>(m_last_meaningful_value)); // BBS
    propagate_value();
}

void TextCtrl::update_na_value(const boost::any& value)
{
    m_na_value = boost::any_cast<wxString>(value);
}

void TextCtrl::set_na_value()
{
    text_ctrl()->SetValue(m_na_value); // BBS
    propagate_value();
}

boost::any& TextCtrl::get_value()
{
    wxString ret_str = text_ctrl()->GetValue(); // BBS
	// update m_value
	get_value_by_opt_type(ret_str);

	return m_value;
}

void TextCtrl::msw_rescale()
{
    Field::msw_rescale();
    auto size = wxSize(def_width_wider() * m_em_unit, wxDefaultCoord);

    if (m_opt.height >= 0)
        size.SetHeight(m_opt.height*m_em_unit);
    else if (parent_is_custom_ctrl && opt_height > 0)
        size.SetHeight(lround(opt_height*m_em_unit));
    if (m_opt.width >= 0) size.SetWidth(m_opt.width*m_em_unit);

    if (size != wxDefaultSize)
    {
        wxTextCtrl *field = text_ctrl(); // BBS
        if (parent_is_custom_ctrl)
            field->SetSize(size);
        else
            field->SetMinSize(size);
        if (field != window) {
            window->SetSize(size);
            window->SetMinSize(size);
            dynamic_cast<::TextInput *>(window)->Rescale();
        }
    }
}

void TextCtrl::enable()
{
    window->Enable();
    text_ctrl()->SetEditable(true); // BBS
}
void TextCtrl::disable()
{
    window->Disable();
    text_ctrl()->SetEditable(false); // BBS
}

 // BBS
wxTextCtrl *TextCtrl::text_ctrl()
{
    auto ctrl = dynamic_cast<wxTextCtrl *>(window);
    if (ctrl == nullptr)
        ctrl = dynamic_cast<::TextInput *>(window)->GetTextCtrl();
    return ctrl;
}

#ifdef __WXGTK__
void TextCtrl::change_field_value(wxEvent& event)
{
    if ((bChangedValueEvent = (event.GetEventType()==wxEVT_KEY_UP)))
		on_change_field();
    event.Skip();
};
#endif //__WXGTK__

void CheckBox::BUILD() {
	auto size = wxSize(wxDefaultSize);
	if (m_opt.height >= 0) size.SetHeight(m_opt.height*m_em_unit);
	if (m_opt.width >= 0) size.SetWidth(m_opt.width*m_em_unit);

	bool check_value =	m_opt.type == coBool ?
						m_opt.default_value->getBool() : m_opt.type == coBools ?
							m_opt.get_default_value<ConfigOptionBools>()->get_at(m_opt_idx) :
    						false;

    m_last_meaningful_value = static_cast<unsigned char>(check_value);

	// BBS: use ::CheckBox
    static Builder<::CheckBox> builder;
	auto temp = builder.build(m_parent);
	if (!wxOSX) temp->SetBackgroundStyle(wxBG_STYLE_PAINT);
	//temp->SetBackgroundColour(*wxWHITE);
	temp->SetValue(check_value);

	temp->Bind(wxEVT_TOGGLEBUTTON, ([this](wxCommandEvent & e) {
        m_is_na_val = false;
	    on_change_field();
		e.Skip();
	}), temp->GetId());

	temp->SetToolTip(get_tooltip_text(check_value ? "true" : "false"));

	// recast as a wxWindow to fit the calling convention
	window = dynamic_cast<wxWindow*>(temp);
}

void CheckBox::set_value(const bool value, bool change_event)
{
	m_disable_change_event = !change_event;
    dynamic_cast<::CheckBox *>(window)->SetValue(value); // BBS
	m_disable_change_event = false;
}

void CheckBox::set_value(const boost::any& value, bool change_event)
{
    m_disable_change_event = !change_event;
    if (m_opt.nullable) {
        const bool is_value_unsigned_char = value.type() == typeid(unsigned char);
        bool bool_value = false;

        m_is_na_val = value.empty() || (is_value_unsigned_char &&
                      boost::any_cast<unsigned char>(value) == ConfigOptionBoolsNullable::nil_value());

        if (!m_is_na_val) {
            bool_value = is_value_unsigned_char ?
                            boost::any_cast<unsigned char>(value) != 0 :
                            boost::any_cast<bool>(value);
            m_last_meaningful_value = is_value_unsigned_char ? value : static_cast<unsigned char>(bool_value);
        }

        dynamic_cast<::CheckBox*>(window)->SetValue(bool_value);
    }
    else if (!value.empty()){ // BBS: null value
        dynamic_cast<::CheckBox*>(window)->SetValue(boost::any_cast<bool>(value)); // BBS
    }

    dynamic_cast<::CheckBox*>(window)->SetHalfChecked(value.empty());
    m_disable_change_event = false;
}

void CheckBox::set_last_meaningful_value()
{
    if (m_opt.nullable) {
        m_is_na_val = false;
        dynamic_cast<::CheckBox*>(window)->SetValue(boost::any_cast<unsigned char>(m_last_meaningful_value) != 0); // BBS
        on_change_field();
    }
}

void CheckBox::set_na_value()
{
    if (m_opt.nullable) {
        m_is_na_val = true;
        dynamic_cast<::CheckBox *>(window)->SetValue(false); // BBS
        on_change_field();
    }
}

boost::any& CheckBox::get_value()
{
// 	boost::any m_value;
	bool value = dynamic_cast<::CheckBox*>(window)->GetValue(); // BBS
	if (m_opt.type == coBool)
		m_value = static_cast<bool>(value);
	else
		m_value = m_is_na_val ? ConfigOptionBoolsNullable::nil_value() : static_cast<unsigned char>(value);
 	return m_value;
}

void CheckBox::msw_rescale()
{
    Field::msw_rescale();

	// BBS: new param style
	::CheckBox* field = dynamic_cast<::CheckBox*>(window);
    //field->SetMinSize(wxSize(-1, int(1.5f*field->GetFont().GetPixelSize().y +0.5f)));
    field->Rescale();
}


void SpinCtrl::BUILD() {
    auto size = wxSize(def_width_wider() * m_em_unit, wxDefaultCoord);
    if (m_opt.height >= 0) size.SetHeight(m_opt.height*m_em_unit);
    if (m_opt.width >= 0) size.SetWidth(m_opt.width*m_em_unit);

	wxString	text_value = wxString("");
	int			default_value = 0;

	switch (m_opt.type) {
	case coInt:
		default_value = m_opt.default_value->getInt();
		text_value = wxString::Format(_T("%i"), default_value);
		break;
	case coInts:
	{
		const ConfigOptionInts *vec = m_opt.get_default_value<ConfigOptionInts>();
		if (vec == nullptr || vec->empty()) break;
		for (size_t id = 0; id < vec->size(); ++id)
		{
			default_value = vec->get_at(id);
			text_value += wxString::Format(_T("%i"), default_value);
		}
		break;
	}
	default:
		break;
	}

    const int min_val = m_opt.min == -FLT_MAX ? 0 : (int)m_opt.min;
	const int max_val = m_opt.max < FLT_MAX ? (int)m_opt.max : INT_MAX;

    static Builder<SpinInput> builder;
	auto temp = builder.build(m_parent, "", "", wxDefaultPosition, size,
		wxSP_ARROW_KEYS);
    temp->SetSize(size);
    temp->SetLabel(_L(m_opt.sidetext));
    temp->SetRange(min_val, max_val);
    temp->SetValue(default_value);
    m_combine_side_text = true;
#ifdef __WXGTK3__
	wxSize best_sz = temp->GetBestSize();
	if (best_sz.x > size.x)
		temp->SetSize(wxSize(size.x + 2 * best_sz.y, best_sz.y));
#endif //__WXGTK3__
	// temp->SetFont(Slic3r::GUI::wxGetApp().normal_font()); // BBS
    if (!wxOSX) temp->SetBackgroundStyle(wxBG_STYLE_PAINT);
	wxGetApp().UpdateDarkUI(temp);

    if (m_opt.height < 0 && parent_is_custom_ctrl)
        opt_height = (double)temp->GetTextCtrl()->GetSize().GetHeight() / m_em_unit;

    temp->Bind(wxEVT_KILL_FOCUS, ([this](wxEvent &e)
	{
        e.Skip();
        if (bEnterPressed) {
            bEnterPressed = false;
            return;
        }

        propagate_value();
	}), temp->GetId());

    temp->Bind(wxEVT_SPINCTRL, ([this](wxCommandEvent e) {  propagate_value();  }), temp->GetId());

    temp->Bind(wxEVT_TEXT_ENTER, ([this](wxCommandEvent & e)
    {
        e.Skip();
        propagate_value();
        bEnterPressed = true;
    }), temp->GetId());

	temp->GetTextCtrl()->Bind(wxEVT_TEXT, ([this](wxCommandEvent e)
	{
// 		# On OSX / Cocoa, SpinInput::GetValue() doesn't return the new value
// 		# when it was changed from the text control, so the on_change callback
// 		# gets the old one, and on_kill_focus resets the control to the old value.
// 		# As a workaround, we get the new value from $event->GetString and store
// 		# here temporarily so that we can return it from get_value()

		long value;
		const bool parsed = e.GetString().ToLong(&value);
        if (!parsed || value < INT_MIN || value > INT_MAX)
            tmp_value = UNDEF_VALUE;
        else {
            tmp_value = (int)value;
        }
	}), temp->GetTextCtrl()->GetId());

	temp->SetToolTip(get_tooltip_text(text_value));

	// recast as a wxWindow to fit the calling convention
	window = dynamic_cast<wxWindow*>(temp);
}

void SpinCtrl::propagate_value()
{
    if (suppress_propagation)
        return;

    suppress_propagation = true;
    if (tmp_value == UNDEF_VALUE) {
        if (!m_value.empty()) // BBS: null value
            on_kill_focus();
	} else {
        auto ctrl = dynamic_cast<SpinInput *>(window);
        tmp_value = std::min(std::max(tmp_value, ctrl->GetMin()), ctrl->GetMax());
        if (ctrl->GetValue() != tmp_value)
            ctrl->SetValue(tmp_value); // Clamp now when the user is done typing (kill focus / Enter / spin arrows)

        if (m_value.empty()
            ? !ctrl->GetTextCtrl()->GetValue().IsEmpty()
            : ctrl->GetValue() != boost::any_cast<int>(m_value))
            on_change_field();
    }
    suppress_propagation = false;
}

void SpinCtrl::set_value(const boost::any& value, bool change_event) {
    m_disable_change_event = !change_event;
    m_value = value;
    if (value.empty()) { // BBS: null value
        dynamic_cast<SpinInput*>(window)->SetValue(dynamic_cast<SpinInput*>(window)->GetMin());
        dynamic_cast<SpinInput*>(window)->GetTextCtrl()->SetValue("");
    }
    else {
        tmp_value = boost::any_cast<int>(value);
        dynamic_cast<SpinInput*>(window)->SetValue(tmp_value);
    }
    m_disable_change_event = false;
}

void SpinCtrl::msw_rescale()
{
    Field::msw_rescale();

    SpinInput* field = dynamic_cast<SpinInput*>(window);
    if (parent_is_custom_ctrl) {
        field->GetTextCtrl()->SetSize(wxSize(def_width_wider() * m_em_unit, lround(opt_height * m_em_unit)));
    } else {
        field->GetTextCtrl()->SetMinSize(wxSize(def_width_wider() * m_em_unit, int(1.9f * field->GetFont().GetPixelSize().y)));
    }
    field->SetSize(wxSize(def_width_wider() * m_em_unit, lround(opt_height * m_em_unit)));
    field->Rescale();
}

#ifdef __WXOSX__
using choice_ctrl = ::ComboBox; // BBS
#else
using choice_ctrl = ::ComboBox; // BBS
#endif // __WXOSX__

static std::map<std::string, DynamicList*> dynamic_lists;

void Choice::register_dynamic_list(std::string const &optname, DynamicList *list) { dynamic_lists.emplace(optname, list); }

void DynamicList::update()
{
    for (auto c : m_choices) apply_on(c);
}

void DynamicList::add_choice(Choice *choice)
{
    auto iter = std::find(m_choices.begin(), m_choices.end(), choice);
    if (iter != m_choices.end()) return;
    apply_on(choice);
    m_choices.push_back(choice);
}

void DynamicList::remove_choice(Choice *choice)
{
    auto iter = std::find(m_choices.begin(), m_choices.end(), choice);
    if (iter != m_choices.end()) m_choices.erase(iter);
}

Choice::~Choice()
{
    if (m_list) { m_list->remove_choice(this); }
}

void Choice::BUILD()
{
    wxSize size(def_width_wider() * m_em_unit, wxDefaultCoord);
    if (m_opt.height >= 0) size.SetHeight(m_opt.height*m_em_unit);
    if (m_opt.width >= 0) size.SetWidth(m_opt.width*m_em_unit);

    if (m_opt.nullable)
        m_last_meaningful_value = dynamic_cast<ConfigOptionEnumsGenericNullable const *>(m_opt.default_value.get())->get_at(0);

    choice_ctrl *              temp;
    auto         dynamic_list = dynamic_lists.find(m_opt.opt_key);
    if (dynamic_list != dynamic_lists.end())
        m_list = dynamic_list->second;
    if (m_opt.gui_type != ConfigOptionDef::GUIType::undefined && m_opt.gui_type != ConfigOptionDef::GUIType::select_open
            && m_list == nullptr) {
        m_is_editable = true;
        static Builder<choice_ctrl> builder1;
        temp = builder1.build(m_parent, wxID_ANY, wxString(""), wxDefaultPosition, size, 0, nullptr, wxTE_PROCESS_ENTER);
    }
    else {
#ifdef UNDEIFNED__WXOSX__ // __WXOSX__ // BBS
        /* wxBitmapComboBox with wxCB_READONLY style return NULL for GetTextCtrl(),
         * so ToolTip doesn't shown.
         * Next workaround helps to solve this problem
         */
        temp = new choice_ctrl();
        temp->SetTextCtrlStyle(wxTE_READONLY);
        temp->Create(m_parent, wxID_ANY, wxString(""), wxDefaultPosition, size, 0, nullptr);
#else
        static Builder<choice_ctrl> builder2;
        temp = builder2.build(m_parent, wxID_ANY, wxString(""), wxDefaultPosition, size, 0, nullptr, wxCB_READONLY);
#endif //__WXOSX__
    }
    temp->SetSize(size); // ORCA a control from the pool keeps the width it had, which is from another scale or option
    temp->Clear();
    temp->GetDropDown().SetUseContentWidth(true);
    if (parent_is_custom_ctrl && m_opt.height < 0)
        opt_height = (double) temp->GetTextCtrl()->GetSize().GetHeight() / m_em_unit;

    // BBS
    temp->SetTextLabel(_L(m_opt.sidetext));
    m_combine_side_text = true;

#ifdef __WXGTK3__
    wxSize best_sz = temp->GetBestSize();
    if (best_sz.x > size.x)
        temp->SetSize(best_sz);
#endif //__WXGTK3__

	//temp->SetFont(Slic3r::GUI::wxGetApp().normal_font());
    if (!wxOSX) temp->SetBackgroundStyle(wxBG_STYLE_PAINT);

	// recast as a wxWindow to fit the calling convention
	window = dynamic_cast<wxWindow*>(temp);

	if (! m_opt.enum_labels.empty() || ! m_opt.enum_values.empty()) {
	    if (m_opt.enum_labels.empty()) {
			// Append non-localized enum_values
			for (auto el : m_opt.enum_values)
				temp->Append(el);
		} else {
			// Append localized enum_labels
            int i = 0;
            boost::filesystem::path image_path(Slic3r::resources_dir());
            image_path /= "images";
            for (auto el : m_opt.enum_labels) {
                auto icon_name = "param_" + m_opt.enum_values[i];
                if (boost::filesystem::exists(image_path / (icon_name + ".svg"))) {
                    ScalableBitmap bm(temp, icon_name, 24);
				    temp->Append(_(el), bm.bmp());
                } else {
                    temp->Append(_(el));
                }
                ++i;
            }
		}
		set_selection();
    } else if (m_list) {
        m_list->add_choice(this);
        set_selection();
    }

    temp->Bind(wxEVT_MOUSEWHEEL, [this](wxMouseEvent& e) {
        if (m_suppress_scroll && !m_is_dropped)
            e.StopPropagation();
        else
            e.Skip();
        }, temp->GetId());
    temp->Bind(wxEVT_COMBOBOX_DROPDOWN, [this](wxCommandEvent&) { m_is_dropped = true; }, temp->GetId());
    temp->Bind(wxEVT_COMBOBOX_CLOSEUP,  [this](wxCommandEvent&) { m_is_dropped = false; }, temp->GetId());

    temp->Bind(wxEVT_COMBOBOX,          [this](wxCommandEvent&) { on_change_field(); }, temp->GetId());

    if (m_is_editable) {
        temp->Bind(wxEVT_KILL_FOCUS, [this](wxEvent& e) {
            e.Skip();
            if (!bEnterPressed)
                propagate_value();
        }, temp->GetId() );

        temp->Bind(wxEVT_TEXT_ENTER, [this](wxEvent& e) {
            EnterPressed enter(this);
            propagate_value();
        }, temp->GetId() );
    }

	temp->SetToolTip(get_tooltip_text(temp->GetValue()));
}

void Choice::propagate_value()
{
    if (m_opt.type == coStrings) {
        on_change_field();
        return;
    }

    if (is_defined_input_value<choice_ctrl>(window, m_opt.type)) {
        switch (m_opt.type) {
        case coFloatOrPercent:
        {
            std::string old_val = !m_value.empty() ? boost::any_cast<std::string>(m_value) : "";
            if (old_val == boost::any_cast<std::string>(get_value()))
                return;
            break;
        }
        case coInt:
        {
            int old_val = !m_value.empty() ? boost::any_cast<int>(m_value) : 0;
            if (old_val == boost::any_cast<int>(get_value()))
                return;
            break;
        }
        default:
        {
            double old_val = !m_value.empty() ? boost::any_cast<double>(m_value) : -99999;
            if (fabs(old_val - boost::any_cast<double>(get_value())) <= 0.0001)
                return;
        }
        }
        on_change_field();
    }
    else if (!m_value.empty()) // BBS: null value
        on_kill_focus();
}

void Choice::suppress_scroll()
{
    m_suppress_scroll = true;
}

void Choice::set_selection()
{
    /* To prevent earlier control updating under OSX set m_disable_change_event to true
     * (under OSX wxBitmapComboBox send wxEVT_COMBOBOX even after SetSelection())
     */
    //m_disable_change_event = true;

	wxString text_value = wxString("");

	choice_ctrl* field = dynamic_cast<choice_ctrl*>(window);
	switch (m_opt.type) {
	case coEnum:{
        const int val = m_opt.default_value->getInt();
        field->SetSelection(val);
		break;
	}
	case coFloat:
	case coPercent:	{
		double val = m_opt.default_value->getFloat();
		text_value = val - int(val) == 0 ? wxString::Format(_T("%i"), int(val)) : wxNumberFormatter::ToString(val, 1);
		break;
	}
	case coInt:{
		text_value = wxString::Format(_T("%i"), int(m_opt.default_value->getInt()));
		break;
	}
	case coStrings:{
		text_value = m_opt.get_default_value<ConfigOptionStrings>()->get_at(m_opt_idx);
		break;
	}
	case coFloatOrPercent: {
		text_value = double_to_string(m_opt.default_value->getFloat());
		if (m_opt.get_default_value<ConfigOptionFloatOrPercent>()->percent)
			text_value += "%";
		break;
	}
    default: break;
	}

	if (!text_value.IsEmpty()) {
        size_t idx = 0;
		for (auto el : m_opt.enum_values) {
			if (el == text_value)
				break;
			++idx;
		}
		idx == m_opt.enum_values.size() ? field->SetValue(text_value) : field->SetSelection(idx);
	}
}

void Choice::set_value(const std::string& value, bool change_event)  //! Redundant?
{
    m_disable_change_event = !change_event;

	size_t idx=0;
	for (auto el : m_opt.enum_values)
	{
		if (el == value)
			break;
		++idx;
	}

	choice_ctrl* field = dynamic_cast<choice_ctrl*>(window);
	if (idx == m_opt.enum_values.size())
		field->SetValue(value);
	else
		field->SetSelection(idx);

	m_disable_change_event = false;
}

void Choice::set_value(const boost::any& value, bool change_event)
{
	m_disable_change_event = !change_event;

    choice_ctrl* field = dynamic_cast<choice_ctrl*>(window);

    // BBS: null value
    if (value.empty()) {
        field->SetValue("");
        m_value = value;
        m_disable_change_event = false;
        return;
    }

	switch (m_opt.type) {
	case coInt:
	case coFloat:
	case coPercent:
	case coFloatOrPercent:
	case coString:
	case coStrings: {
		wxString text_value;
		if (m_opt.type == coInt)
			text_value = wxString::Format(_T("%i"), int(boost::any_cast<int>(value)));
		else
			text_value = boost::any_cast<wxString>(value);
        size_t idx = 0;
        const std::vector<std::string>& enums = m_opt.enum_values.empty() ? m_opt.enum_labels : m_opt.enum_values;
		for (auto el : enums)
		{
			if (el == text_value)
				break;
			++idx;
		}
        if (m_list)
			field->SetSelection(m_list->index_of(text_value));
        else if (idx == enums.size()) {
            // For editable Combobox under OSX is needed to set selection to -1 explicitly,
            // otherwise selection doesn't be changed
            field->SetSelection(-1);
            field->SetValue(text_value);
        }
        else
			field->SetSelection(idx);

        if (!m_value.empty() && m_opt.opt_key == "sparse_infill_density") {
            // If m_value was changed before, then update m_value here too to avoid case
            // when control's value is already changed from the ConfigManipulation::update_print_fff_config(),
            // but m_value doesn't respect it.
            if (double val; text_value.ToDouble(&val))
                m_value = val;
        }

		break;
	}
	case coEnum:
    // BBS
	case coEnums: {
	    int val = boost::any_cast<int>(value);

	    int selection = val;

	    if (m_opt_id == "input_shaping_type") {
	        if (field != nullptr) {
	            const unsigned int count = field->GetCount();
	            int match_index = -1;
	            for (unsigned int idx = 0; idx < count; ++idx) {
	                if (void* data = field->GetClientData(idx)) {
	                    int stored = static_cast<int>(reinterpret_cast<uintptr_t>(data));
	                    if (stored == val) {
	                        match_index = static_cast<int>(idx);
	                        break;
	                    }
	                }
	            }
	            if (match_index >= 0)
	                selection = match_index;
	            else if (val >= 0 && val < static_cast<int>(count))
	                selection = val;
	            else if (count > 0)
	                selection = 0;
	            else
	                selection = -1;
	        }
	    } else {
            // Support ThirdPartyPrinter
            if (m_opt_id.compare("host_type") == 0 && val != 0 &&
                m_opt.enum_values.size() > field->GetCount()) // for case, when PrusaLink isn't used as a HostType
                selection = val - 1;
            else
                selection = val;

            if (m_opt_id == "top_surface_pattern" || m_opt_id == "bottom_surface_pattern" ||
                m_opt_id == "internal_solid_infill_pattern" || m_opt_id == "sparse_infill_pattern" ||
                m_opt_id == "support_base_pattern" || m_opt_id == "support_interface_pattern" ||
                m_opt_id == "bridge_pattern" || m_opt_id == "cantilever_bridge_pattern" ||
                m_opt_id == "ironing_pattern" || m_opt_id == "support_ironing_pattern" ||
                m_opt_id == "support_style" || m_opt_id == "curr_bed_type" || m_opt_id == "wipe_tower_wall_type")
		{
			std::string key;
			const t_config_enum_values& map_names = *m_opt.enum_keys_map;
			for (auto it : map_names)
				if (val == it.second) {
					key = it.first;
					break;
				}

			const std::vector<std::string>& values = m_opt.enum_values;
			auto it = std::find(values.begin(), values.end(), key);
			selection = it == values.end() ? 0 : static_cast<int>(it - values.begin());
		}
        }
        if (m_opt.nullable) {
            if (val != ConfigOptionEnumsGenericNullable::nil_value())
                m_last_meaningful_value = value;
            else
                selection = -1;
        }
		field->SetSelection(selection);
		break;
	}
	default:
		break;
	}

	m_disable_change_event = false;
}

//! it's needed for _update_serial_ports()
void Choice::set_values(const std::vector<std::string>& values)
{
	if (values.empty())
		return;
	m_disable_change_event = true;

// 	# it looks that Clear() also clears the text field in recent wxWidgets versions,
// 	# but we want to preserve it
	auto ww = dynamic_cast<choice_ctrl*>(window);
	auto value = ww->GetValue();
	ww->Clear();
	ww->Append("");
	for (const auto &el : values)
		ww->Append(wxString(el));
	ww->SetValue(value);

	m_disable_change_event = false;
}

void Choice::set_values(const wxArrayString &values)
{
	if (values.empty())
		return;

	m_disable_change_event = true;

	// 	# it looks that Clear() also clears the text field in recent wxWidgets versions,
	// 	# but we want to preserve it
	auto ww = dynamic_cast<choice_ctrl*>(window);
	auto value = ww->GetValue();
	ww->Clear();
//	ww->Append("");
	for (const auto &el : values)
		ww->Append(el);
	ww->SetValue(value);

	m_disable_change_event = false;
}

boost::any& Choice::get_value()
{
    choice_ctrl* field = dynamic_cast<choice_ctrl*>(window);

	wxString ret_str = field->GetValue();

	// options from right panel
	std::vector <std::string> right_panel_options{ "support", "pad", "scale_unit" };
	for (auto rp_option: right_panel_options)
		if (m_opt_id == rp_option)
			return m_value = boost::any(ret_str);

	// BBS
	if (m_opt.type == coEnum || m_opt.type == coEnums)
    {
        if (m_opt.nullable && field->GetSelection() == -1)
            m_value = ConfigOptionEnumsGenericNullable::nil_value();
        else if (m_opt_id == "input_shaping_type")
        {
            int selection = field->GetSelection();
            if (selection >= 0) {
                if (void* data = field->GetClientData(selection))
                    m_value = static_cast<int>(reinterpret_cast<uintptr_t>(data));
                else
                    m_value = selection;
            } else
                m_value = 0;
        }
        else if (   m_opt_id == "top_surface_pattern" || m_opt_id == "bottom_surface_pattern" ||
                    m_opt_id == "internal_solid_infill_pattern" || m_opt_id == "sparse_infill_pattern" ||
                    m_opt_id == "support_base_pattern" || m_opt_id == "support_interface_pattern" ||
                    m_opt_id == "bridge_pattern" || m_opt_id == "cantilever_bridge_pattern" ||
                    m_opt_id == "ironing_pattern" || m_opt_id == "support_ironing_pattern" ||
                    m_opt_id == "support_style" || m_opt_id == "curr_bed_type" || m_opt_id == "wipe_tower_wall_type")
        {
            const std::string &key = m_opt.enum_values[field->GetSelection()];
            m_value = int(m_opt.enum_keys_map->at(key));
        }
        // Support ThirdPartyPrinter
        else if (m_opt_id.compare("host_type") == 0 && m_opt.enum_values.size() > field->GetCount())
        {
            // for case, when PrusaLink isn't used as a HostType
            m_value = field->GetSelection() + 1;
        }
        else
            m_value = field->GetSelection();
    }
    else if (m_opt.gui_type == ConfigOptionDef::GUIType::f_enum_open || m_opt.gui_type == ConfigOptionDef::GUIType::i_enum_open) {
        const int ret_enum = field->GetSelection();
        if (m_list) {
            ret_str = m_list->get_value(ret_enum);
            get_value_by_opt_type(ret_str);
        } else if (ret_enum < 0 || m_opt.enum_values.empty() || m_opt.type == coStrings ||
            (ret_str != m_opt.enum_values[ret_enum] && ret_str != _(m_opt.enum_labels[ret_enum])))
			// modifies ret_string!
            get_value_by_opt_type(ret_str);
        else if (m_opt.type == coFloatOrPercent)
            m_value = m_opt.enum_values[ret_enum];
        else if (m_opt.type == coInt)
            m_value = atoi(m_opt.enum_values[ret_enum].c_str());
        else
            m_value = string_to_double_decimal_point(m_opt.enum_values[ret_enum]);
    }
	else
		// modifies ret_string!
        get_value_by_opt_type(ret_str);

	return m_value;
}

void Choice::set_last_meaningful_value()
{
    if (m_opt.nullable) {
        set_value(m_last_meaningful_value, false);
        on_change_field();
    }
}

void Choice::set_na_value()
{
    dynamic_cast<choice_ctrl *>(window)->SetSelection(-1);
    on_change_field();
}

void Choice::enable()  { dynamic_cast<choice_ctrl*>(window)->Enable(); }
void Choice::disable() { dynamic_cast<choice_ctrl*>(window)->Disable(); }

void Choice::msw_rescale()
{
    Field::msw_rescale();

    auto* field = dynamic_cast<choice_ctrl*>(window)->GetTextCtrl();
#ifdef UNDEFINED__WXOSX__ // BBS
    const wxString selection = field->GetValue();// field->GetString(index);

	/* To correct scaling (set new controll size) of a wxBitmapCombobox
	 * we need to refill control with new bitmaps. So, in our case :
	 * 1. clear control
	 * 2. add content
	 * 3. add scaled "empty" bitmap to the at least one item
	 */
    field->Clear();
    wxSize size(wxDefaultSize);
    size.SetWidth((m_opt.width > 0 ? m_opt.width : def_width_wider()) * m_em_unit);

    // Set rescaled min height to correct layout
    field->SetMinSize(wxSize(-1, int(1.5f*field->GetFont().GetPixelSize().y + 0.5f)));
    // Set rescaled size
    field->SetSize(size);

    size_t idx = 0;
    if (! m_opt.enum_labels.empty() || ! m_opt.enum_values.empty()) {
    	size_t counter = 0;
    	bool   labels = ! m_opt.enum_labels.empty();
        for (const std::string &el : labels ? m_opt.enum_labels : m_opt.enum_values) {
        	wxString text = labels ? _(el) : from_u8(el);
            field->Append(text);
            if (text == selection)
                idx = counter;
            ++ counter;
        }
    }

    idx == m_opt.enum_values.size() ?
        field->SetValue(selection) :
        field->SetSelection(idx);
#else
    if (!m_opt.enum_labels.empty()) {
        boost::filesystem::path image_path(Slic3r::resources_dir());
        image_path /= "images";
        int i = 0;
        auto temp = dynamic_cast<choice_ctrl *>(window);
        for (auto el : m_opt.enum_values) {
            auto icon_name = "param_" + m_opt.enum_values[i];
            if (boost::filesystem::exists(image_path / (icon_name + ".svg"))) {
                ScalableBitmap bm(window, icon_name, 24);
                temp->SetItemBitmap(i, bm.bmp());
            }
            ++i;
        }
    }
    auto size = wxSize(def_width_wider() * m_em_unit, wxDefaultCoord);
    if (m_opt.height >= 0)
        size.SetHeight(m_opt.height * m_em_unit);
    else if (parent_is_custom_ctrl && opt_height > 0)
        size.SetHeight(lround(opt_height * m_em_unit));
    if (m_opt.width >= 0) size.SetWidth(m_opt.width * m_em_unit);

    if (parent_is_custom_ctrl)
        field->SetSize(size);
    else
        field->SetMinSize(size);
    window->SetSize(size);
    window->SetMinSize(size);
    dynamic_cast<choice_ctrl*>(window)->Rescale();
#endif
}

void StarredChoice::BUILD()
{
    Choice::BUILD();
    m_star_filled = ScalableBitmap(window, "score_star_light", 16);
    m_star_empty  = ScalableBitmap(window, "score_star_outline", 16);
    m_rows        = m_opt.enum_values; // as Choice lists them
    update_rows(true);
    set_value(boost::any(m_opt.default_value->getInt()));

    window->Bind(EVT_DROPDOWN_ITEM_ACTION, [this](wxCommandEvent& e) {
        AppConfig*               app_config = wxGetApp().app_config;
        std::vector<std::string> favorites  = app_config->get_favorite_sparse_infill_patterns();
        const std::string&       pattern    = m_rows[e.GetInt()];
        if (const auto it = std::find(favorites.begin(), favorites.end(), pattern); it != favorites.end())
            favorites.erase(it);
        else
            favorites.push_back(pattern);
        app_config->set_favorite_sparse_infill_patterns(favorites);
        app_config->save();
        update_stars();
    }, window->GetId());

    // The favorites are listed just before the list opens, so no row moves under the cursor when a star is clicked.
    // These handlers run ahead of ComboBox's own, which then measure and show the list. The id lets free_window() unbind them.
    auto update_before_opening = [this]() {
        if (!dynamic_cast<choice_ctrl*>(window)->is_drop_down())
            update_rows();
    };
    window->Bind(wxEVT_LEFT_DOWN, [update_before_opening](wxMouseEvent& e) { update_before_opening(); e.Skip(); }, window->GetId());
    window->Bind(wxEVT_LEFT_DCLICK, [update_before_opening](wxMouseEvent& e) { update_before_opening(); e.Skip(); }, window->GetId());
    window->Bind(wxEVT_KEY_DOWN, [update_before_opening](wxKeyEvent& e) {
        if (e.GetKeyCode() == WXK_RETURN || e.GetKeyCode() == WXK_SPACE) // the keys that open the list
            update_before_opening();
        e.Skip();
    }, window->GetId());
}

void StarredChoice::update_rows(bool force)
{
    const std::vector<std::string> favorites = wxGetApp().app_config->get_favorite_sparse_infill_patterns();
    std::vector<std::string>       rows;
    for (const std::string& pattern : m_opt.enum_values)
        if (std::find(favorites.begin(), favorites.end(), pattern) != favorites.end())
            rows.push_back(pattern);
    if (!rows.empty()) {
        rows.insert(rows.begin(), std::string());
        rows.emplace_back();
    }
    rows.insert(rows.end(), m_opt.enum_values.begin(), m_opt.enum_values.end());
    if (rows == m_rows && !force)
        return;

    auto*                         cb     = dynamic_cast<choice_ctrl*>(window);
    const boost::any              value  = cb->GetSelection() < 0 ? boost::any() : get_value();
    const boost::filesystem::path images = boost::filesystem::path(Slic3r::resources_dir()) / "images";
    m_rows = std::move(rows);
    cb->Clear();
    for (const std::string& pattern : m_rows) {
        if (pattern.empty()) {
            cb->Append(cb->GetCount() == 0 ? _L("Favorites") : _L("Patterns"), wxNullBitmap, DD_ITEM_STYLE_SPLIT_ITEM | DD_ITEM_STYLE_DISABLED);
            continue;
        }
        const size_t      i    = std::find(m_opt.enum_values.begin(), m_opt.enum_values.end(), pattern) - m_opt.enum_values.begin();
        const std::string icon = "param_" + pattern;
        cb->Append(_(m_opt.enum_labels[i]), boost::filesystem::exists(images / (icon + ".svg")) ? ScalableBitmap(cb, icon, 24).bmp() : wxNullBitmap);
    }
    update_stars();
    set_value(value);
}

void StarredChoice::update_stars()
{
    auto*                          cb        = dynamic_cast<choice_ctrl*>(window);
    const std::vector<std::string> favorites = wxGetApp().app_config->get_favorite_sparse_infill_patterns();
    for (size_t i = 0; i < m_rows.size(); ++i)
        if (!m_rows[i].empty()) {
            const bool favorite = std::find(favorites.begin(), favorites.end(), m_rows[i]) != favorites.end();
            cb->SetItemActionBitmap(i, (favorite ? m_star_filled : m_star_empty).bmp());
        }
}

void StarredChoice::set_value(const boost::any& value, bool change_event)
{
    if (value.empty()) { // BBS: null value
        Choice::set_value(value, change_event);
        return;
    }
    auto*              cb      = dynamic_cast<choice_ctrl*>(window);
    const std::string& pattern = ConfigOptionEnum<InfillPattern>::get_enum_names()[boost::any_cast<int>(value)];
    // A favorite has two rows. The checked one stays, so the arrow keys can go past the favorites.
    if (const int row = cb->GetSelection(); row < 0 || m_rows[row] != pattern)
        cb->SetSelection(int(std::find(m_rows.begin(), m_rows.end(), pattern) - m_rows.begin()));
}

boost::any& StarredChoice::get_value()
{
    if (const int row = dynamic_cast<choice_ctrl*>(window)->GetSelection(); row >= 0 && !m_rows[row].empty())
        m_value = int(m_opt.enum_keys_map->at(m_rows[row]));
    return m_value;
}

void StarredChoice::msw_rescale()
{
    Choice::msw_rescale();
    m_star_filled.msw_rescale();
    m_star_empty.msw_rescale();
    update_rows(true);
}

// PrinterAgentChoice

void PrinterAgentChoice::reload_rows()
{
    auto* combo = dynamic_cast<choice_ctrl*>(window); // wxWidgets ComboBox
    if (!combo)
        return;

    // clear ComboBox
    combo->Clear();

    // helpers
    const auto agents = NetworkAgentFactory::get_registered_printer_agents();
    const bool has_builtin_agents = std::any_of(agents.begin(), agents.end(),
                                                [](const PrinterAgentInfo& a) { return !a.is_plugin(); });
    const bool has_plugin_agents = std::any_of(agents.begin(), agents.end(),
                                               [](const PrinterAgentInfo& a) { return a.is_plugin(); });

    auto append_agent_rows = [combo](bool is_plugin)
    {
        const auto agents = NetworkAgentFactory::get_registered_printer_agents();
        for (size_t i = 0; i < agents.size(); ++i)
        {
            if (agents[i].is_plugin() != is_plugin)
                continue;
            const int item = combo->Append(_(agents[i].display_name));
            // why: carry the agent-id string on the row. alias is an owned wxString (auto-freed, never rendered)
            combo->SetItemAlias(item, from_u8(agents[i].id));
        }
    };

    // append rows
    if (has_builtin_agents)
    {
        combo->Append(_L("System agents"), wxNullBitmap, DD_ITEM_STYLE_SPLIT_ITEM | DD_ITEM_STYLE_DISABLED);
        append_agent_rows(false); // append rows for agents that are not plugins
    }
    if (has_plugin_agents)
    {
        combo->Append(_L("Plugins"), wxNullBitmap, DD_ITEM_STYLE_SPLIT_ITEM | DD_ITEM_STYLE_DISABLED);
        append_agent_rows(true); // append rows for agents that are plugins
    }
}

void PrinterAgentChoice::BUILD()
{
    wxSize size(def_width_wider() * m_em_unit, wxDefaultCoord);
    if (m_opt.height >= 0) size.SetHeight(m_opt.height * m_em_unit);
    if (m_opt.width >= 0) size.SetWidth(m_opt.width * m_em_unit);

    static Builder<choice_ctrl> builder;
    choice_ctrl* temp = builder.build(m_parent, wxID_ANY, wxString(""), wxDefaultPosition, size, 0, nullptr,
                                      wxCB_READONLY);
    temp->SetSize(size); // ORCA a control from the pool keeps the width it had, which is from another scale or option
    temp->Clear();
    temp->GetDropDown().SetUseContentWidth(true);
    if (parent_is_custom_ctrl && m_opt.height < 0)
        opt_height = (double)temp->GetTextCtrl()->GetSize().GetHeight() / m_em_unit;
    temp->SetTextLabel(_L(m_opt.sidetext));
    m_combine_side_text = true;
#ifdef __WXGTK3__
    wxSize best_sz = temp->GetBestSize();
    if (best_sz.x > size.x) temp->SetSize(best_sz);
#endif
    if (!wxOSX) temp->SetBackgroundStyle(wxBG_STYLE_PAINT);

    window = dynamic_cast<wxWindow*>(temp);

    reload_rows();

    temp->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { on_change_field(); }, temp->GetId());
    temp->SetToolTip(get_tooltip_text(temp->GetValue()));
}

// Resolve CONFIG id string to a matching row in the live REGISTRY. "" uses the vendor default.
// An unregistered id clears selection and shows "<id> (missing)" as free text.
void PrinterAgentChoice::set_value(const std::string& value, bool change_event)
{
    m_disable_change_event = !change_event;

    auto* field = dynamic_cast<choice_ctrl*>(window);

    // check if any row's corresponding id matches the agent id we are attempting to set
    const std::string effective_agent_id = wxGetApp().resolve_printer_agent_id(value);
    const unsigned int count = field->GetCount();
    int match = wxNOT_FOUND;
    for (unsigned int i = 0; i < count; ++i)
    {
        if (into_u8(field->GetItemAlias(i)) == effective_agent_id) // if alias == id
        {
            match = static_cast<int>(i);
            break;
        }
    }

    // based on match or not, set selection and value
    // - SetSelection and SetValue are UI to manipulate the display of the ComboBox
    // - SetSelection automatically calls SetValue for the same value
    // - we can also SetValue separately from SetSelection
    if (match == wxNOT_FOUND)
    {
        field->SetSelection(wxNOT_FOUND); // nothing shows as selected in the dropdown
        // TRN %1% is the ID of a printer agent that is no longer available
        field->SetValue(format_wxstr(_L("%1% (missing)"), value)); // set a value not in the selection (upper display field)
    }
    else
    {
        // display name of agent shows both in upper display field and appears selected in dropdown
        field->SetSelection(match);
    }

    m_disable_change_event = false;
}

// Accept boost::any values from callers (usually to OptionsGroup/Field parent classes) and normalize them to an agent id.
// Then use PrinterAgentChoice::set_value(std::string& value, ...)
void PrinterAgentChoice::set_value(const boost::any& value, bool change_event)
{
    m_disable_change_event = !change_event;

    auto* field = dynamic_cast<choice_ctrl*>(window);
    if (value.empty())
    {
        field->SetValue("");
        m_value = value;
        m_disable_change_event = false;
        return;
    }

    std::string id;
    if (const std::string* s = boost::any_cast<std::string>(&value))
        id = *s;
    else if (const wxString* w = boost::any_cast<wxString>(&value))
        id = into_u8(*w);
    set_value(id, change_event);
}

// A real row returns its alias, which is the agent id. Header rows, missing rows,
// and no selection return empty boost::any so the custom writer leaves config unchanged.
boost::any& PrinterAgentChoice::get_value()
{
    auto* field = dynamic_cast<choice_ctrl*>(window);
    const int sel = field->GetSelection();
    const std::string id = sel < 0 ? std::string{} : into_u8(field->GetItemAlias(sel));
    if (id.empty())
        m_value = boost::any{};
    else
        m_value = id;
    return m_value;
}

void PrinterAgentChoice::enable() { dynamic_cast<choice_ctrl*>(window)->Enable(); }
void PrinterAgentChoice::disable() { dynamic_cast<choice_ctrl*>(window)->Disable(); }

void PrinterAgentChoice::msw_rescale()
{
    Field::msw_rescale();

    auto* field = dynamic_cast<choice_ctrl*>(window)->GetTextCtrl();
    wxSize size(wxDefaultSize);
    size.SetWidth((m_opt.width > 0 ? m_opt.width : def_width_wider()) * m_em_unit);
    field->SetMinSize(wxSize(-1, int(1.5f * field->GetFont().GetPixelSize().y + 0.5f)));
    field->SetSize(size);

    dynamic_cast<choice_ctrl*>(window)->Rescale();
}

void PluginField::BUILD()
{
    auto* panel = new wxPanel(m_parent, wxID_ANY);
    panel->SetBackgroundColour(*wxWHITE);
    wxGetApp().UpdateDarkUI(panel);
    window = panel;

    m_main_sizer = new wxBoxSizer(wxVERTICAL);
    panel->SetSizer(m_main_sizer);

    if (m_opt.type == coStrings) {
        const ConfigOptionStrings* vec = m_opt.get_default_value<ConfigOptionStrings>();
        if (vec != nullptr && !vec->values.empty()) {
            m_values = vec->values;
        }
    }

    rebuild_ui();
    m_value = m_values;
}

void PluginField::set_selector(std::function<std::string()> selector)
{
    m_selector = std::move(selector);
}

static void remove_empty_plugin_values(std::vector<std::string>& values)
{
    for (auto it = values.begin(); it != values.end();) {
        if (it->empty())
            it = values.erase(it);
        else
            ++it;
    }
}

void PluginField::rebuild_ui()
{
    remove_empty_plugin_values(m_values);

    if (m_main_sizer) {
        m_main_sizer->Clear(true);
    }
    m_rows.clear();
    m_standalone_add_btn = nullptr;

    add_empty_state_row();
    if (!m_values.empty()) {
        for (size_t i = 0; i < m_values.size(); ++i)
            add_plugin_row(display_name_for_value(m_values[i]), i == m_values.size() - 1);
    }

    if (window) {
        // Report the stacked rows' size so the option-group / OG_CustomCtrl allocate the right height.
        window->SetMinSize(m_main_sizer->CalcMin());
        window->Layout();
        window->Refresh();
    }
    if (m_parent)
        m_parent->Layout();
}

void PluginField::add_empty_state_row()
{
    auto add_btn = new Button(window, _L("Add plugin"), "param_add", 0, 16);
    add_btn->SetStyle(ButtonStyle::Regular, ButtonType::Parameter);

    add_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { on_add_clicked(); });

    m_main_sizer->Add(add_btn, 0, wxEXPAND | wxBOTTOM, window->FromDIP(SidebarProps::ContentMarginV()));

    m_standalone_add_btn = add_btn;
}

void PluginField::add_plugin_row(const wxString& value, bool is_last)
{
    auto row_sizer = new wxBoxSizer(wxHORIZONTAL);

    ComboBox* display = new ComboBox(window, wxID_ANY, value, wxDefaultPosition, wxDefaultSize, 0, NULL, wxCB_READONLY | CB_NO_DROP_ICON);
    display->SetIcon("edit");
    display->SetToolTip(get_tooltip_text(value));

    ScalableButton* remove_btn = new ScalableButton(window, wxID_ANY, "cross", wxEmptyString,
        wxDefaultSize, wxDefaultPosition, wxBU_EXACTFIT | wxNO_BORDER, true, 16);
    remove_btn->SetToolTip(_L("Remove plugin"));

    if (m_opt.readonly)
        remove_btn->Disable();

    const size_t row_index = m_rows.size();
    display->Bind(wxEVT_LEFT_DOWN, [this, row_index](wxMouseEvent&  ) { on_select_clicked(row_index); });
    remove_btn->Bind(wxEVT_BUTTON, [this, row_index](wxCommandEvent&) { on_remove_clicked(row_index); });

    row_sizer->Add(display   , 1, wxALIGN_CENTER_VERTICAL);
    row_sizer->Add(remove_btn, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, window->FromDIP(SidebarProps::ElementSpacing()));

    m_main_sizer->Add(row_sizer, 0, wxEXPAND | wxBOTTOM, window->FromDIP(is_last ? SidebarProps::ContentMarginV() : 4));

    PluginRow row;
    row.display = display;
    row.remove_btn = remove_btn;
    row.sizer = row_sizer;
    m_rows.push_back(row);
}

wxString PluginField::display_name_for_value(const std::string& value) const
{
    if (value.empty())
        return _L("No plugin selected");

    return from_u8(value);
}

void PluginField::on_select_clicked(size_t index)
{
    if (index >= m_rows.size())
        return;

    if (!m_selector)
        return;

    std::string selected = m_selector();
    if (selected.empty())
        return;

    if (index >= m_values.size())
        m_values.resize(index + 1);

    if (m_values[index] == selected)
        return;

    m_values[index] = selected;
    set_row_value(index, display_name_for_value(selected));
    m_value = m_values;
    on_change_field();
}

void PluginField::on_add_clicked()
{
    if (m_opt.readonly)
        return;

    if (!m_selector)
        return;

    std::string selected = m_selector();
    if (selected.empty())
        return;

    m_values.push_back(selected);
    m_value = m_values;

    // Defer: don't destroy the clicked button from inside its own handler.
    if(window)
        window->CallAfter([this]() {rebuild_ui(); on_change_field();});
}

void PluginField::on_remove_clicked(size_t index)
{
    if (m_opt.readonly || index >= m_values.size())
        return;

    m_values.erase(m_values.begin() + index);
    m_value = m_values;

    // Defer: don't destroy the clicked button from inside its own handler.
    if(window)
        window->CallAfter([this]() {rebuild_ui(); on_change_field();});
}

wxString PluginField::get_row_value(size_t index) const
{
    if (index >= m_rows.size() || !m_rows[index].display)
        return wxEmptyString;
    return m_rows[index].display->GetValue();
}

void PluginField::set_row_value(size_t index, const wxString& value)
{
    if (index >= m_rows.size() || !m_rows[index].display)
        return;
    m_rows[index].display->SetValue(value);
    m_rows[index].display->SetToolTip(get_tooltip_text(value));
}

void PluginField::set_value(const boost::any& value, bool change_event)
{
    m_disable_change_event = !change_event;

    if (value.empty()) {
        m_values.clear();
    } else if (value.type() == typeid(std::vector<std::string>)) {
        m_values = boost::any_cast<std::vector<std::string>>(value);
    } else if (value.type() == typeid(wxString)) {
        m_values.clear();
        wxString text = boost::any_cast<wxString>(value);
        if (!text.IsEmpty())
            m_values.push_back(into_u8(text));
    } else if (value.type() == typeid(std::string)) {
        m_values.clear();
        std::string text = boost::any_cast<std::string>(value);
        if (!text.empty())
            m_values.push_back(text);
    }

    rebuild_ui();

    m_value = m_values;

    m_disable_change_event = false;

    if (change_event)
        on_change_field();
}

boost::any& PluginField::get_value()
{
    m_value = m_values;
    return m_value;
}

void PluginField::enable()
{
    for (auto& row : m_rows) {
        if (row.display)
            row.display->Enable();
        if (row.remove_btn)
            row.remove_btn->Enable();
    }
    if (m_standalone_add_btn)
        m_standalone_add_btn->Enable();
}

void PluginField::disable()
{
    for (auto& row : m_rows) {
        if (row.display)
            row.display->Disable();
        if (row.remove_btn)
            row.remove_btn->Disable();
    }
    if (m_standalone_add_btn)
        m_standalone_add_btn->Disable();
}

void PluginField::msw_rescale()
{
    Field::msw_rescale();
    rebuild_ui();
}

namespace {

// The stored text as a document, or an empty array when it is absent or unparseable.
nlohmann::json plugin_overrides_as_json(const std::string& text)
{
    if (text.empty())
        return nlohmann::json::array();
    return nlohmann::json::parse(text, nullptr, /* allow_exceptions */ false);
}

} // namespace

void PluginConfigField::BUILD()
{
    m_button = new ::Button(m_parent, _L("Configure") + dots);
    // ButtonType::Parameter gives the button the same height as the parameter fields above it.
    m_button->SetStyle(ButtonStyle::Regular, ButtonType::Parameter);

    wxSize size(def_width_wider() * m_em_unit, m_button->GetMinSize().GetHeight());
    if (m_opt.height >= 0) size.SetHeight(m_opt.height * m_em_unit);
    if (m_opt.width >= 0)  size.SetWidth(m_opt.width * m_em_unit);
    m_button->SetMinSize(size);
    m_button->SetSize(size);

    m_button->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { open_dialog(); });
    m_button->SetToolTip(get_tooltip_text(_L("Configure")));

    window = m_button;

    if (const ConfigOptionString* def = m_opt.get_default_value<ConfigOptionString>())
        m_json = def->value;

    update_button_label();
    m_value = m_json;
}

void PluginConfigField::update_button_label()
{
    if (m_button == nullptr)
        return;

    const nlohmann::json entries = plugin_overrides_as_json(m_json);
    const size_t         count   = entries.is_array() ? entries.size() : 0;

    m_button->SetLabel(count == 0 ? _L("Configure" + dots)
                                  : wxString::Format(_L("Configure (%d)"), int(count)));
}

void PluginConfigField::open_dialog()
{
    const Preset::Type type = static_cast<Preset::Type>(m_preset_type);
    if (type != Preset::TYPE_PRINT && type != Preset::TYPE_FILAMENT && type != Preset::TYPE_PRINTER)
        return;

    std::string edited;
    {
        PluginsConfigDialog dlg(m_button, type, m_json);
        dlg.ShowModal();
        edited = dlg.overrides_json();
    }

    // Compare semantically: a round-trip through the serializer can reorder keys or drop whitespace,
    // and that alone must not dirty the preset.
    if (plugin_overrides_as_json(m_json) == plugin_overrides_as_json(edited))
        return;

    m_json  = edited;
    m_value = m_json;
    update_button_label();
    on_change_field();
}

void PluginConfigField::set_value(const boost::any& value, bool change_event)
{
    m_disable_change_event = !change_event;

    if (value.type() == typeid(wxString))
        m_json = into_u8(boost::any_cast<wxString>(value));
    else if (value.type() == typeid(std::string))
        m_json = boost::any_cast<std::string>(value);

    m_value = m_json;
    update_button_label();

    m_disable_change_event = false;
}

boost::any& PluginConfigField::get_value()
{
    // std::string, not wxString: change_opt_value any_casts a coString to std::string.
    m_value = m_json;
    return m_value;
}

void PluginConfigField::enable()
{
    if (m_button)
        m_button->Enable();
}

void PluginConfigField::disable()
{
    if (m_button)
        m_button->Disable();
}

void PluginConfigField::msw_rescale()
{
    Field::msw_rescale();
    if (m_button == nullptr)
        return;

    m_button->SetStyle(ButtonStyle::Regular, ButtonType::Parameter);

    wxSize size(def_width_wider() * m_em_unit, m_button->GetMinSize().GetHeight());
    if (m_opt.height >= 0) size.SetHeight(m_opt.height * m_em_unit);
    if (m_opt.width >= 0)  size.SetWidth(m_opt.width * m_em_unit);
    m_button->SetMinSize(size);
}

void ColourPicker::BUILD()
{
    // An empty borderless wxButton is created with zero height on macOS. Give the bitmap
    // field the same height as other parameter buttons before drawing its swatch.
    wxSize size(def_width_wider() * m_em_unit, m_parent->FromDIP(26));
    if (m_opt.height >= 0) size.SetHeight(m_opt.height*m_em_unit);
    if (m_opt.width >= 0) size.SetWidth(m_opt.width*m_em_unit);

    const wxString clr_str(m_opt.type == coString ? m_opt.get_default_value<ConfigOptionString>()->value :
                                                   m_opt.get_default_value<ConfigOptionStrings>()->get_at(m_opt_idx));
    auto* button = new wxButton(m_parent, wxID_ANY, wxEmptyString, wxDefaultPosition, size, wxBORDER_NONE);
    window = button;
    button->SetBitmapMargins(0, 0);
    if (parent_is_custom_ctrl && m_opt.height < 0)
        opt_height = double(button->GetSize().GetHeight()) / m_em_unit;
    button->SetFont(wxGetApp().normal_font());
    if (!wxOSX) button->SetBackgroundStyle(wxBG_STYLE_PAINT);
    set_value(boost::any(clr_str));
    button->Bind(wxEVT_BUTTON, &ColourPicker::on_button_click, this);
    button->Bind(wxEVT_RIGHT_DOWN, [this](wxMouseEvent& event) {
        apply_user_color(wxTransparentColour);
        event.Skip();
    });
    // Native layouts may assign the final field size after construction.
    button->Bind(wxEVT_SIZE, [this](wxSizeEvent& event) {
        draw_bmp_btn();
        event.Skip();
    });
    button->SetToolTip(get_tooltip_text(clr_str));
}

void ColourPicker::draw_bmp_btn()
{
    if (!window) return;
    auto* btn = static_cast<wxButton*>(window);
    if (btn->GetSize().x <= 0 || btn->GetSize().y <= 0) return;
    wxGetApp().UpdateDarkUI(btn);
    auto create_bitmap = [btn](const wxColour& picker_color,const wxColour& bg_color, bool focus) -> wxBitmap {
        wxSize  btn_sz = btn->GetSize();
        wxImage image(btn_sz);
        image.InitAlpha();
        memset(image.GetAlpha(), 0, image.GetWidth() * image.GetHeight());
        wxBitmap   bmp(std::move(image));
        wxMemoryDC dc(bmp);
        if (!dc.IsOk()) return bmp;
        wxGCDC dc2(dc);

        dc2.SetPen(focus ? wxPen(wxColour(StateColor::darkModeColorFor(wxColour("#009688"))), 1) : *wxTRANSPARENT_PEN);
        dc2.SetBrush(wxBrush(StateColor::darkModeColorFor(bg_color)));
        dc2.DrawRoundedRectangle(wxRect(wxPoint(0, 0), btn_sz), btn->FromDIP(4));

        int padding = btn->FromDIP(5);
        dc2.SetPen(*wxTRANSPARENT_PEN);
        if (picker_color != wxTransparentColour){ // Draw color
            dc2.SetBrush(wxBrush(picker_color));
            dc2.DrawRectangle(wxRect(padding, padding, btn_sz.x - 2 * padding, btn_sz.y - 2 * padding));
        } else { // Draw Pick text
            // Label::Body_14 rendered much bolder with wxGCDC
            dc2.SetFont(wxFont(11, wxFONTFAMILY_DEFAULT, wxFONTSTYLE_NORMAL, wxFONTWEIGHT_NORMAL));
            wxString text    = _L("Pick") + " " + dots;
            wxSize   text_sz = dc2.GetTextExtent(text);
            dc2.SetTextForeground(StateColor::darkModeColorFor(wxColour("#262E30")));
            dc2.DrawText(text, (btn_sz.x - text_sz.x) / 2, (btn_sz.y - text_sz.y) / 2);
        }
        dc.SelectObject(wxNullBitmap);
        return bmp;
    };

    btn->SetBitmap(        create_bitmap(m_colour, wxColour("#DFDFDF"), false)); // Normal
    btn->SetBitmapFocus(   create_bitmap(m_colour, wxColour("#DFDFDF"), true )); // Focus
    btn->SetBitmapCurrent( create_bitmap(m_colour, wxColour("#D4D4D4"), false)); // Hover
}

void ColourPicker::set_value(const std::string& value, bool change_event)
{
    set_value(boost::any(wxString::FromUTF8(value)), change_event);
}

void ColourPicker::set_value(const boost::any& value, bool /*change_event*/)
{
    // Like wxColourPickerCtrl::SetColour, programmatic assignment is silent.
    const wxString clr_str = boost::any_cast<wxString>(value);
    const wxColour parsed(clr_str);
    m_colour = clr_str.IsEmpty() || !parsed.IsOk() ? wxTransparentColour : parsed;
    draw_bmp_btn();
}

boost::any& ColourPicker::get_value()
{
    m_value = m_colour == wxTransparentColour ? std::string() :
        encode_color(ColorRGB(m_colour.Red(), m_colour.Green(), m_colour.Blue()));
    return m_value;
}

void ColourPicker::apply_user_color(const std::optional<wxColour>& color)
{
    if (!color || !color->IsOk() || *color == m_colour) return;
    const std::string previous = boost::any_cast<std::string>(get_value());
    m_colour = *color;
    draw_bmp_btn();
    if (previous != boost::any_cast<std::string>(get_value())) on_change_field();
}

void ColourPicker::msw_rescale()
{
    Field::msw_rescale();
    wxSize size(def_width_wider() * m_em_unit, m_parent->FromDIP(26));
    if (m_opt.height >= 0)
        size.SetHeight(m_opt.height * m_em_unit);
    else if (parent_is_custom_ctrl && opt_height > 0)
        size.SetHeight(lround(opt_height * m_em_unit));
    if (m_opt.width >= 0) size.SetWidth(m_opt.width * m_em_unit);
    if (parent_is_custom_ctrl) window->SetSize(size);
    else window->SetMinSize(size);
    draw_bmp_btn();
}

void ColourPicker::sys_color_changed()
{
    if (window) wxGetApp().UpdateDarkUI(window, true);
    draw_bmp_btn();
}

void ColourPicker::on_button_click(wxCommandEvent& /*event*/)
{
    const wxColour initial = m_colour == wxTransparentColour ? wxColour(0, 0, 0) : m_colour;
    const ColorRGBA color(initial.Red(), initial.Green(), initial.Blue(), static_cast<unsigned char>(255));
    ColorPickerDialog dialog(m_parent, color, {}, false, window);
    if (dialog.ShowModal() == wxID_OK && dialog.selection()) {
        const auto& result = std::get<ColorRGBA>(*dialog.selection());
        apply_user_color(wxColour(static_cast<unsigned char>(std::lround(result.r() * 255.f)),
                                  static_cast<unsigned char>(std::lround(result.g() * 255.f)),
                                  static_cast<unsigned char>(std::lround(result.b() * 255.f))));
    }
}

void PointCtrl::BUILD()
{
	auto temp = new wxBoxSizer(wxHORIZONTAL);
	m_combine_side_text = true; // Prefer using side text in input box

    //const wxSize field_size(4 * m_em_unit, -1);
    const wxSize  field_size((m_opt.width >= 0 ? m_opt.width : def_width_wider()) * m_em_unit, -1); // ORCA match width with other components
    Slic3r::Vec2d default_pt;
    if(m_opt.type == coPoints)
	    default_pt = m_opt.get_default_value<ConfigOptionPoints>()->values.at(0);
    else
        default_pt = m_opt.get_default_value<ConfigOptionPoint>()->value;
	double val = default_pt(0);
	wxString X = val - int(val) == 0 ? wxString::Format(_T("%i"), int(val)) : wxNumberFormatter::ToString(val, 2, wxNumberFormatter::Style_None);
	val = default_pt(1);
	wxString Y = val - int(val) == 0 ? wxString::Format(_T("%i"), int(val)) : wxNumberFormatter::ToString(val, 2, wxNumberFormatter::Style_None);

	long style = wxTE_PROCESS_ENTER;
//#ifdef _WIN32
//	style |= wxBORDER_SIMPLE;
//#endif
    // ORCA add icons to point control boxes instead of using text for X / Y
    x_input = new ::TextInput(m_parent, X, m_opt.sidetext, "inputbox_x", wxDefaultPosition, field_size, style);
    y_input = new ::TextInput(m_parent, Y, m_opt.sidetext, "inputbox_y", wxDefaultPosition, field_size, style);
    x_textctrl = x_input->GetTextCtrl();
    y_textctrl = y_input->GetTextCtrl();
    if (parent_is_custom_ctrl && m_opt.height < 0)
        opt_height = (double)x_textctrl->GetSize().GetHeight() / m_em_unit;

    x_input->SetFont(Slic3r::GUI::wxGetApp().normal_font());
    x_input->SetBackgroundStyle(wxBG_STYLE_PAINT);
    y_input->SetFont(Slic3r::GUI::wxGetApp().normal_font());
    y_input->SetBackgroundStyle(wxBG_STYLE_PAINT);

	//auto static_text_x = new wxStaticText(m_parent, wxID_ANY, "x : ");
	//auto static_text_y = new wxStaticText(m_parent, wxID_ANY, "   y : ");
	//static_text_x->SetFont(Slic3r::GUI::wxGetApp().normal_font());
	//static_text_x->SetBackgroundStyle(wxBG_STYLE_PAINT);
	//static_text_y->SetFont(Slic3r::GUI::wxGetApp().normal_font());
	//static_text_y->SetBackgroundStyle(wxBG_STYLE_PAINT);

	wxGetApp().UpdateDarkUI(x_input);
	wxGetApp().UpdateDarkUI(y_input);
	//wxGetApp().UpdateDarkUI(static_text_x, false, true);
	//wxGetApp().UpdateDarkUI(static_text_y, false, true);

	//temp->Add(static_text_x, 0, wxALIGN_CENTER_VERTICAL, 0);
	temp->Add(x_input);
	//temp->Add(static_text_y, 0, wxALIGN_CENTER_VERTICAL, 0);
	temp->Add(y_input);

	x_textctrl->Bind(wxEVT_TEXT_ENTER, ([this](wxCommandEvent e) { propagate_input_value(x_textctrl); }), x_textctrl->GetId());
	y_textctrl->Bind(wxEVT_TEXT_ENTER, ([this](wxCommandEvent e) { propagate_input_value(y_textctrl); }), y_textctrl->GetId());

	x_textctrl->Bind(wxEVT_KILL_FOCUS, ([this](wxEvent& e) { e.Skip(); propagate_input_value(x_textctrl); }), x_textctrl->GetId());
	y_textctrl->Bind(wxEVT_KILL_FOCUS, ([this](wxEvent& e) { e.Skip(); propagate_input_value(y_textctrl); }), y_textctrl->GetId());

	// 	// recast as a wxWindow to fit the calling convention
    window = dynamic_cast<wxWindow*>(x_input);
	sizer = dynamic_cast<wxSizer*>(temp);

	x_textctrl->SetToolTip(get_tooltip_text(X+", "+Y));
	y_textctrl->SetToolTip(get_tooltip_text(X+", "+Y));
}

void PointCtrl::msw_rescale()
{
    Field::msw_rescale();

    //wxSize field_size(4 * m_em_unit, -1);
    wxSize  field_size((m_opt.width >= 0 ? m_opt.width : def_width_wider()) * m_em_unit, -1); // ORCA match width with other components

    if (parent_is_custom_ctrl) {
        field_size.SetHeight(lround(opt_height * m_em_unit));
        x_input->SetSize(field_size);
        y_input->SetSize(field_size);
    }
    else {
        x_input->SetMinSize(field_size);
        y_input->SetMinSize(field_size);
    }

    x_input->Rescale(); // for icons
    y_input->Rescale();
}

void PointCtrl::sys_color_changed()
{
#ifdef _WIN32
    for (wxSizerItem* item: sizer->GetChildren())
        if (item->IsWindow())
            wxGetApp().UpdateDarkUI(item->GetWindow());
#endif
}

bool PointCtrl::value_was_changed(wxTextCtrl* win)
{
	if (m_value.empty())
		return true;

	boost::any val = m_value;
	// update m_value!
	get_value();

	return boost::any_cast<Vec2d>(m_value) != boost::any_cast<Vec2d>(val);
}

void PointCtrl::propagate_input_value(wxTextCtrl* win)
{
    if (win->GetValue().empty())
        on_kill_focus();
	else if (value_was_changed(win))
        on_change_field();
}

void PointCtrl::set_value(const Vec2d& value, bool change_event)
{
	m_disable_change_event = !change_event;

	double val = value(0);
	x_textctrl->SetValue(val - int(val) == 0 ? wxString::Format(_T("%i"), int(val)) : wxNumberFormatter::ToString(val, 2, wxNumberFormatter::Style_None));
	val = value(1);
	y_textctrl->SetValue(val - int(val) == 0 ? wxString::Format(_T("%i"), int(val)) : wxNumberFormatter::ToString(val, 2, wxNumberFormatter::Style_None));

	m_disable_change_event = false;
}

void PointCtrl::set_value(const boost::any& value, bool change_event)
{
	Vec2d pt(Vec2d::Zero());
    const Vec2d* ptf = boost::any_cast<Vec2d>(&value);
    if (!ptf) {
        if (m_opt.type == coPoint) {
            ConfigOptionPoint* pts = boost::any_cast<ConfigOptionPoint*>(value);
            pt = pts->value;
        }
        else {
            ConfigOptionPoints* pts = boost::any_cast<ConfigOptionPoints*>(value);
            pt = pts->values.at(0);
        }
    }
    else
        pt = *ptf;
	set_value(pt, change_event);
}

boost::any& PointCtrl::get_value()
{
	double x, y;
	if (!string_to_double_any_separator(x_textctrl->GetValue(), &x) ||
		!string_to_double_any_separator(y_textctrl->GetValue(), &y))
	{
		set_value(m_value.empty() ? Vec2d(0.0, 0.0) : m_value, true);
        show_error(m_parent, _L("Invalid number."));
	}
	else
	if (!m_opt.is_value_valid(x) ||
		!m_opt.is_value_valid(y))
	{
		if (m_opt.min > x) x = m_opt.min;
		if (x > m_opt.max) x = m_opt.max;
		if (m_opt.min > y) y = m_opt.min;
		if (y > m_opt.max) y = m_opt.max;
		set_value(Vec2d(x, y), true);

		show_error(m_parent, _L("Value is out of range."));
	}

	return m_value = Vec2d(x, y);
}

void StaticText::BUILD()
{
	auto size = wxSize(wxDefaultSize);
    if (m_opt.height >= 0) size.SetHeight(m_opt.height*m_em_unit);
    if (m_opt.width >= 0) size.SetWidth(m_opt.width*m_em_unit);

    const wxString legend = from_u8(m_opt.get_default_value<ConfigOptionString>()->value);
    auto temp = new wxStaticText(m_parent, wxID_ANY, legend, wxDefaultPosition, size, wxST_ELLIPSIZE_MIDDLE);
	temp->SetFont(Slic3r::GUI::wxGetApp().normal_font());
	temp->SetBackgroundStyle(wxBG_STYLE_PAINT);
    temp->SetFont(wxGetApp().bold_font());

	wxGetApp().UpdateDarkUI(temp);

	// 	// recast as a wxWindow to fit the calling convention
	window = dynamic_cast<wxWindow*>(temp);

	temp->SetToolTip(get_tooltip_text(legend));
}

void StaticText::msw_rescale()
{
    Field::msw_rescale();

    auto size = wxSize(wxDefaultSize);
    if (m_opt.height >= 0) size.SetHeight(m_opt.height*m_em_unit);
    if (m_opt.width >= 0) size.SetWidth(m_opt.width*m_em_unit);

    if (size != wxDefaultSize)
    {
        wxStaticText* field = dynamic_cast<wxStaticText*>(window);
        field->SetSize(size);
        field->SetMinSize(size);
    }
}

void SliderCtrl::BUILD()
{
	auto size = wxSize(wxDefaultSize);
	if (m_opt.height >= 0) size.SetHeight(m_opt.height);
	if (m_opt.width >= 0) size.SetWidth(m_opt.width);

	auto temp = new wxBoxSizer(wxHORIZONTAL);

	auto def_val = m_opt.get_default_value<ConfigOptionInt>()->value;
	auto min = m_opt.min == -FLT_MAX ? 0   : (int)m_opt.min;
	auto max = m_opt.max ==  FLT_MAX ? 100 : INT_MAX;

	m_slider = new wxSlider(m_parent, wxID_ANY, def_val * m_scale,
							min * m_scale, max * m_scale,
							wxDefaultPosition, size);
	m_slider->SetFont(Slic3r::GUI::wxGetApp().normal_font());
	m_slider->SetBackgroundStyle(wxBG_STYLE_PAINT);
 	wxSize field_size(40, -1);

	m_textctrl = new wxTextCtrl(m_parent, wxID_ANY, wxString::Format("%d", m_slider->GetValue()/m_scale),
								wxDefaultPosition, field_size);
	m_textctrl->SetFont(Slic3r::GUI::wxGetApp().normal_font());
	m_textctrl->SetBackgroundStyle(wxBG_STYLE_PAINT);

	temp->Add(m_slider, 1, wxEXPAND, 0);
	temp->Add(m_textctrl, 0, wxALIGN_CENTER_VERTICAL, 0);

	m_slider->Bind(wxEVT_SLIDER, ([this](wxCommandEvent e) {
		if (!m_disable_change_event) {
			int val = boost::any_cast<int>(get_value());
			m_textctrl->ChangeValue(wxString::Format("%d", val));
			on_change_field();
		}
	}), m_slider->GetId());

	m_textctrl->Bind(wxEVT_TEXT, ([this](wxCommandEvent e) {
		std::string value = e.GetString().utf8_str().data();
		if (is_matched(value, "^-?\\d+(\\.\\d*)?$")) {
			m_disable_change_event = true;
			m_slider->SetValue(stoi(value)*m_scale);
			m_disable_change_event = false;
			on_change_field();
		}
	}), m_textctrl->GetId());

	m_sizer = dynamic_cast<wxSizer*>(temp);
}

void SliderCtrl::set_value(const boost::any& value, bool change_event)
{
	m_disable_change_event = !change_event;

	m_slider->SetValue(boost::any_cast<int>(value)*m_scale);
	int val = boost::any_cast<int>(get_value());
	m_textctrl->ChangeValue(wxString::Format("%d", val));

	m_disable_change_event = false;
}

boost::any& SliderCtrl::get_value()
{
// 	int ret_val;
// 	x_textctrl->GetValue().ToDouble(&val);
	return m_value = int(m_slider->GetValue()/m_scale);
}


}} // Slic3r
