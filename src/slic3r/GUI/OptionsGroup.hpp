#ifndef slic3r_OptionsGroup_hpp_
#define slic3r_OptionsGroup_hpp_

#include <exception>
#include <wx/sizer.h>
#include <memory>
#include <string>
#include <cstddef>
#include <vector>
#include <utility>
#include <boost/any.hpp>
#include <wx/stattext.h>
#include <wx/settings.h>

#include <map>
#include <functional>
#include <optional>
#include <wx/string.h>

#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"

#include "Field.hpp"
#include "I18N.hpp"

// Translate the ifdef
#ifdef __WXOSX__
    #define wxOSX true
#else
    #define wxOSX false
#endif

#define BORDER(a, b) ((wxOSX ? a : b))

namespace Slic3r { namespace GUI {

// Thrown if the building of a parameter page is canceled.
class UIBuildCanceled : public std::exception {};
class OG_CustomCtrl;

/// Widget type describes a function object that returns a wxWindow (our widget) and accepts a wxWidget (parent window).
using widget_t = std::function<wxSizer*(wxWindow*)>;//!std::function<wxWindow*(wxWindow*)>;

/// Wraps a ConfigOptionDef and adds function object for creating a side_widget.
struct Option {
	ConfigOptionDef			opt { ConfigOptionDef() };
	t_config_option_key		opt_id;//! {""};
    widget_t				side_widget {nullptr};
    bool					readonly {false};

	bool operator==(const Option& rhs) const {
		return  (rhs.opt_id == this->opt_id);
	}

	Option(const ConfigOptionDef& _opt, t_config_option_key id) :
		opt(_opt), opt_id(id) {}
};

// Opt-in toggle drawn at the start of the row, in the left-hand column the settings Tabs do not use.
// Null on every sidebar Tab row, so tab painting and hit testing are unchanged.
struct RowToggle
{
    bool                      checked{false};
    bool                      enabled{true};
    std::function<void(bool)> on_change;
};

/// Represents option lines
class Line : public UndoValueUIManager
{
	bool		m_is_separator{ false };
public:
    wxString	label;
    wxString	label_en; // untranslated English of `label`, searchable by the Speed Dial in any UI language
    wxString	label_tooltip;
	std::string	label_path;
    bool        undo_to_sys{false}; // BBS: object config
    bool        toggle_visible{true}; // BBS: hide some line
    std::optional<RowToggle> row_toggle;
    // Draws the per-extruder icon left of the label, for a caller that keys every row by a column
    // and so cannot be detected from the option ids the way the Tab does it.
    bool        multi_extruder{false};

    size_t		full_width {0};
    widget_t	widget {nullptr};
    std::function<wxWindow*(wxWindow*)>	near_label_widget{ nullptr };
	wxWindow*	near_label_widget_win {nullptr};
    wxStaticText* label_widget {nullptr};
    wxSizer*	widget_sizer {nullptr};
    wxSizer*	extra_widget_sizer {nullptr};
    //BBS: export the extra colume widget
    wxWindow*	extra_widget_win {nullptr};
    //BBS: add api to get the first option's key
    std::string& get_first_option_key() {
        return m_options[0].opt_id;
    }

    void append_option(const Option& option) {
        m_options.push_back(option);
    }
	void append_widget(const widget_t widget) {
		m_extra_widgets.push_back(widget);
    }
	// `label` and `tooltip` are the untranslated English msgids; they are translated for display.
	Line(wxString label, wxString tooltip) :
		label(_(label)), label_en(label), label_tooltip(_(tooltip)) {}
	Line() : m_is_separator(true) {}

    // `new_label` is the untranslated English msgid (an L("...") string), like the ctor's label:
    // it is translated for display and kept as label_en.
    void set_label(const wxString& new_label) {
        label    = _(new_label);
        label_en = new_label;
        if (label_widget != nullptr) {
            label_widget->SetLabel(label + (label.IsEmpty() ? "" : ": "));
            label_widget->Refresh();
        }
    }

	bool is_separator() const { return m_is_separator; }
	bool has_only_option(const std::string& opt_key) const { return m_options.size() == 1 && m_options[0].opt_id == opt_key; }
    // A widget row has no Field, so the Line holds its label colour, undo icons and search highlight.
    // Narrower than UndoValueUIManager::has_undo_ui(), which it hides on purpose: a widget row shows
    // the icons only when the group can revert it without a Field, that is a list kept as one value
    // (gui_flags "serialized"). Other custom widgets own their revert behavior.
    bool has_undo_ui() const {
        return UndoValueUIManager::has_undo_ui() &&
            (!widget || (m_options.size() == 1 && m_options.front().opt.gui_flags == "serialized"));
    }

    const std::vector<widget_t>&	get_extra_widgets() const {return m_extra_widgets;}
    const std::vector<Option>&		get_options() const { return m_options; }

private:
	std::vector<Option>		m_options;//! {std::vector<Option>()};
    std::vector<widget_t>	m_extra_widgets;//! {std::vector<widget_t>()};
};

using column_t = std::function<wxWindow*(wxWindow* parent, const Line&)>;

using t_optionfield_map = std::map<t_config_option_key, t_field>;
using t_opt_map = std::map< std::string, std::pair<std::string, int> >;

// The option id a group's option map holds for opt_key, and the index it carries. `opt_index` is
// an in/out parameter: a negative value asks for the option's single entry, an explicit one selects
// that index. Returns an empty string when the map does not own the option, or when a negative index
// matches several entries -- a vector option the GUI edits one index at a time, which has no single
// value to commit. A group fills the map while its option lines are created (OptionsGroup::append_line
// / ConfigOptionsGroup::get_option), so this resolves an option even before its controls (and its
// field) have been built.
inline std::string option_id_in_map(const t_opt_map& options, const t_config_option_key& opt_key, int& opt_index)
{
    if (opt_index >= 0) {
        for (const auto& opt : options) {
            if (opt.second.first == opt_key && opt.second.second == opt_index) {
                opt_index = opt.second.second;
                return opt.first;
            }
        }
        return {};
    }

    std::string opt_id;
    for (const auto& opt : options) {
        if (opt.second.first != opt_key)
            continue;
        if (!opt_id.empty())
            return {}; // several entries: a vector option, not one value
        opt_id    = opt.first;
        opt_index = opt.second.second;
    }
    return opt_id;
}

class OptionsGroup {
public:
    const bool staticbox{true};
    bool split_multi_line{false};
    bool option_label_at_right{false};
    // Options registered through get_option / append_line are indexed in the Speed Dial search.
    // Set to false to keep the group's options out of that index.
    bool index_in_search{true};
    // BBS: new layout
    wxWindow *     stb{ nullptr };
    const wxString  icon;
    const wxString  title;
    bool            m_labels_hidden{false};
    size_t			label_width = 20 ;// {200};
    wxSizer*		sizer {nullptr};
	OG_CustomCtrl*  custom_ctrl{ nullptr };
	int				ctrl_horiz_alignment{ wxALIGN_LEFT};
    column_t		extra_column {nullptr};
    t_change		m_on_change { nullptr };
	// To be called when the field loses focus, to assign a new initial value to the field.
	// Used by the relative position / rotation / scale manipulation fields of the Object Manipulation UI.
    t_kill_focus    m_fill_empty_value { nullptr };
	std::function<DynamicPrintConfig()>	m_get_initial_config{ nullptr };
	std::function<DynamicPrintConfig()>	m_get_sys_config{ nullptr };
	std::function<bool()>	have_sys_config{ nullptr };

    std::function<void(wxWindow* win)> rescale_extra_column_item { nullptr };
    std::function<void(wxWindow* win)> rescale_near_label_widget { nullptr };

    std::function<void(const t_config_option_key& opt_key)> edit_custom_gcode { nullptr };

    // Favorite settings: set for the groups of the settings tabs whose rows can be starred
    // (Tab::can_favorite()). OG_CustomCtrl draws a star on such a row, and calls toggle_favorite
    // with the key of the row's first option when the star is clicked.
    std::function<bool(const Line& line)>           can_favorite { nullptr };
    std::function<void(const std::string& opt_key)> toggle_favorite { nullptr };

    wxFont			sidetext_font {wxSystemSettings::GetFont(wxSYS_DEFAULT_GUI_FONT) };
    wxFont			label_font {wxSystemSettings::GetFont(wxSYS_DEFAULT_GUI_FONT) };
	int				sidetext_width{ -1 };
	int				sublabel_width{ -1 };
	bool			draw_multi_extruder { false };

    /// Returns a copy of the pointer of the parent wxWindow.
    /// Accessor function is because users are not allowed to change the parent
    /// but defining it as const means a lot of const_casts to deal with wx functions.
    inline wxWindow* parent() const { return m_parent; }

    wxWindow*   ctrl_parent() const;

	void		append_line(const Line& line);
	// create controls for the option group
	void		activate_line(Line& line);
	//BBS: get line for opt_key
	Line* get_line(const std::string& opt_key);

	// create all controls for the option group from the m_lines
	bool		activate(std::function<void()> throw_if_canceled = [](){}, int horiz_alignment = wxALIGN_LEFT);
	// delete all controls from the option group
	void		clear(bool destroy_custom_ctrl = false);

    Line		create_single_option_line(const Option& option, const std::string& path = std::string()) const;
    void		append_single_option_line(const Option& option, const std::string& path = std::string()) { append_line(create_single_option_line(option, path)); }
	void		append_separator();

    // return a non-owning pointer reference
    inline Field*	get_field(const t_config_option_key& id) const{
							if (m_fields.find(id) == m_fields.end()) return nullptr;
							return m_fields.at(id).get();
    }

	bool			set_value(const t_config_option_key& id, const boost::any& value, bool change_event = false) {
							if (m_fields.find(id) == m_fields.end()) return false;
							m_fields.at(id)->set_value(value, change_event);
							return true;
    }
	boost::any		get_value(const t_config_option_key& id) {
							boost::any out;
    						if (m_fields.find(id) == m_fields.end()) ;
							else
								out = m_fields.at(id)->get_value();
							return out;
    }

	void			show_field(const t_config_option_key& opt_key, bool show = true);
	void			hide_field(const t_config_option_key& opt_key) {  show_field(opt_key, false);  }

	void enable_field(const t_config_option_key& opt_key, bool enable = true);
    void disable_field(const t_config_option_key& opt_key) { enable_field(opt_key, false); }
    // Enables or disables the windows a widget row built, which has no Field to toggle. Returns
    // false when no built widget row owns `opt_id`.
    bool set_widget_option_enabled(const std::string& opt_id, bool enabled);
    // Enables or disables the windows of every built widget row.
    void set_widget_options_enabled(bool enabled);

	void			set_name(const wxString& new_name);

	inline void		enable() { for (auto& field : m_fields) field.second->enable(); }
    inline void		disable() { for (auto& field : m_fields) field.second->disable(); }
	void			set_grid_vgap(int gap) { m_grid_sizer->SetVGap(gap); }

    void            clear_fields_except_of(const std::vector<std::string> left_fields);

    void            hide_labels() { label_width = 0; m_labels_hidden = true; }

	OptionsGroup(wxWindow *_parent, const wxString &title, const wxString &icon, bool is_tab_opt = false,
                    column_t extra_clmn = nullptr);
	virtual ~OptionsGroup() { clear(true); }

    wxGridSizer*        get_grid_sizer() { return m_grid_sizer; }
	const std::vector<Line>& get_lines() { return m_lines; }
	bool				is_legend_line();
	// if we have to set the same control alignment for different option groups,
    // we have to set same max contrtol width to all of them
	void				set_max_win_width(int max_win_width);

	bool				is_activated() { return sizer != nullptr; }

	virtual void remove_option_if(std::function<bool(std::string const &)> const & comp);
	// Clears the object-config marker remove_option_if() stamps on every surviving line, so a
	// pruned page draws the saved-value revert icon as an unpruned one does.
	void clear_undo_to_sys();
protected:
	std::map<t_config_option_key, Option>	m_options;
    wxWindow*				m_parent {nullptr};
    std::vector<ConfigOptionMode>           m_options_mode;
    std::vector<wxWindow*>                  m_extra_column_item_ptrs;

    std::vector<Line>                       m_lines;

    /// Field list, contains unique_ptrs of the derived type.
    /// using types that need to know what it is beyond the public interface
    /// need to cast based on the related ConfigOptionDef.
    t_optionfield_map		m_fields;
    wxGridSizer*			m_grid_sizer {nullptr};
	// "true" if option is created in preset tabs
	bool					m_use_custom_ctrl{ false };

	// "true" if control should be created on custom_ctrl
	bool					m_use_custom_ctrl_as_parent { false };

	// This panel is needed for correct showing of the ToolTips for Button, StaticText and CheckBox
	// Tooltips on GTK doesn't work inside wxStaticBoxSizer unless you insert a panel
	// inside it before you insert the other controls.
#if 0//#ifdef__WXGTK__
	wxPanel*				m_panel {nullptr};
#endif /* __WXGTK__ */

    /// Generate a wxSizer or wxWindow from a configuration option
    /// Precondition: opt resolves to a known ConfigOption
    /// Postcondition: fields contains a wx gui object.
	const t_field&		build_field(const t_config_option_key& id, const ConfigOptionDef& opt);
	const t_field&		build_field(const t_config_option_key& id);
	const t_field&		build_field(const Option& opt);

    virtual void		on_kill_focus(const std::string& opt_key) {};
	virtual void		on_change_OG(const t_config_option_key& opt_id, const boost::any& value);
	virtual void		back_to_initial_value(const std::string& opt_key) {}
	virtual void		back_to_sys_value(const std::string& opt_key) {}

	// Preset::Type of a settings group; -1 for groups not tied to a preset. Used by append_line to
	// register each option's wiki path with the searcher. Overridden by ConfigOptionsGroup.
	virtual int			config_type() const { return -1; }

public:
	static wxString		get_url(const std::string& path_end);
	static bool			launch_browser(const std::string& path_end);

protected:
    std::string         pick_plugin(const ConfigOptionDef& opt);
};

class ConfigOptionsGroup: public OptionsGroup {
public:
	ConfigOptionsGroup(	wxWindow* parent, const wxString& title, const wxString& icon, DynamicPrintConfig* config = nullptr,
						bool is_tab_opt = false, column_t extra_clmn = nullptr) :
		OptionsGroup(parent, title, icon, is_tab_opt, extra_clmn), m_config(config) {}
	ConfigOptionsGroup(	wxWindow* parent, const wxString& title, DynamicPrintConfig* config = nullptr,
						bool is_tab_opt = false, column_t extra_clmn = nullptr) :
		ConfigOptionsGroup(parent, title, wxEmptyString, config, is_tab_opt, extra_clmn) {}
	ConfigOptionsGroup(	wxWindow* parent, const wxString& title, ModelConfig* config,
						bool is_tab_opt = false, column_t extra_clmn = nullptr) :
		OptionsGroup(parent, title, wxEmptyString, is_tab_opt, extra_clmn), m_config(&config->get()), m_modelconfig(config) {}
	ConfigOptionsGroup(	wxWindow* parent) :
		OptionsGroup(parent, wxEmptyString, wxEmptyString, true, nullptr) {}

	const wxString& config_category() const throw() { return m_config_category; }
	int config_type() const throw() override { return m_config_type; }
	const t_opt_map&   opt_map() const throw() { return m_opt_map; }
	void		remove_option_if(std::function<bool(std::string const &)> const & comp) override;

	void 		set_config_category_and_type(const wxString &category, int type) { m_config_category = category; m_config_type = type; }
    void        set_config(DynamicPrintConfig* config) {
		m_config = config; m_modelconfig = nullptr; }
	Option		get_option(const std::string& opt_key, int opt_index = -1);
	// Appends a copy of a row that `source` owns, so the same options can be edited from a second
	// place (the Favorites page of a settings tab). See the definition for what is and is not copied.
	void		append_line_copy(const ConfigOptionsGroup& source, const Line& line);
	Line		create_single_option_line(const std::string& title, const std::string& path = std::string(), int idx = -1) /*const*/{
		Option option = get_option(title, idx);
		return OptionsGroup::create_single_option_line(option, path);
	}
	Line		create_single_option_line(const Option& option, const std::string& path = std::string()) const {
		return OptionsGroup::create_single_option_line(option, path);
	}
	void		append_single_option_line(const Option& option, const std::string& path = std::string())	{
		OptionsGroup::append_single_option_line(option, path);
	}
	void		append_single_option_line(const std::string title, const std::string& path = std::string(), int idx = -1)
	{
		Option option = get_option(title, idx);
		append_single_option_line(option, path);
	}

	void		on_change_OG(const t_config_option_key& opt_id, const boost::any& value) override;
	void		back_to_initial_value(const std::string& opt_key) override;
	void		back_to_sys_value(const std::string& opt_key) override;
	void		back_to_config_value(const DynamicPrintConfig& config, const std::string& opt_key);
    void		on_kill_focus(const std::string& opt_key) override;
	void		reload_config();
    // return value shows visibility : false => all options are hidden
    void        Hide();
    void        Show(const bool show);
    bool        is_visible(ConfigOptionMode mode);
    bool        update_visibility(ConfigOptionMode mode);
    void        msw_rescale();
    void        sys_color_changed();
    void        refresh();
	boost::any	config_value(const std::string& opt_key, int opt_index, bool deserialize);
	// return option value from config
	boost::any	get_config_value(const DynamicPrintConfig& config, const std::string& opt_key, int opt_index = -1);
	// BBS: restore all pages in preset
	boost::any	get_config_value2(const DynamicPrintConfig& config, const std::string& opt_key, int opt_index = -1);
	// Re-run this group's committed-change path for one of its options without a widget event:
	// build the option's value from the config this group edits (get_config_value2, the same form
	// the option's field reports) and dispatch on_change_OG(), so the group's option-specific
	// conversion (e.g. the printer_agent canonicalization) and its registered change handler run
	// exactly as for a hand edit. The option map is filled while the option lines are created, so
	// this resolves an option whose field is not built yet (a lazy page, or an option the GUI has
	// no field for). Returns false when this group does not own the option, or when opt_index < 0
	// matches several entries (a vector option the GUI edits index by index has no single value).
	bool		commit_config_value(const t_config_option_key& opt_key, int opt_index = -1);
	Field*		get_fieldc(const t_config_option_key& opt_key, int opt_index);
	std::pair<OG_CustomCtrl*, bool*>	get_custom_ctrl_with_blinking_ptr(const t_config_option_key& opt_key, int opt_index/* = -1*/);

	// BBS. Change private to protected to make change_opt_value() method available to
	// its child class.
protected:
    // Reference to libslic3r config or ModelConfig::get(), non-owning pointer.
    // The reference is const, so that the spots which modify m_config are clearly
    // demarcated by const_cast and m_config_changed_callback is called afterwards.
    const DynamicPrintConfig*	m_config {nullptr};
    // If the config is modelconfig, then ModelConfig::touch() has to be called after value change.
    ModelConfig*				m_modelconfig { nullptr };
	t_opt_map					m_opt_map;
    wxString                    m_config_category;
    int                         m_config_type;

    // Change an option on m_config, possibly call ModelConfig::touch().
	void 	change_opt_value(const t_config_option_key& opt_key, const boost::any& value, int opt_index = 0);
};

// BBS. Add ExtruderOptionsGroup to change all members in vector option.
// It is designed for single extruder multiple material machine.
class ExtruderOptionsGroup : public ConfigOptionsGroup {
public:
	ExtruderOptionsGroup(wxWindow* parent, const wxString& title, const wxString& icon, DynamicPrintConfig* config = nullptr, // ORCA: add support for icons
		bool is_tab_opt = false, column_t extra_clmn = nullptr) :
		ConfigOptionsGroup(parent, title, icon, config, is_tab_opt, extra_clmn) {}

	void on_change_OG(const t_config_option_key& opt_id, const boost::any& value) override;
};

//  Static text shown among the options.
class ogStaticText :public wxStaticText{
public:
	ogStaticText() {}
	ogStaticText(wxWindow* parent, const wxString& text);
	~ogStaticText() {}

	void		SetText(const wxString& value, bool wrap = true);
	// Set special path end. It will be used to generation of the hyperlink on info page
	void		SetPathEnd(const std::string& link);
	void		FocusText(bool focus);
};

}}

#endif /* slic3r_OptionsGroup_hpp_ */
