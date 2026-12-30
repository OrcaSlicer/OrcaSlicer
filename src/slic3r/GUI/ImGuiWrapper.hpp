#ifndef slic3r_ImGuiWrapper_hpp_
#define slic3r_ImGuiWrapper_hpp_

#include "libslic3r/Technologies.hpp"
#include <optional>
#include <string>
#include <map>
#include <string_view>
#include <tuple>
#include <vector>
#include <cstdlib>
#include <chrono>

#include <imgui/imgui.h>

#include <wx/colour.h>
#include <wx/string.h>

#include "libslic3r/Point.hpp"
#include "libslic3r/Color.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/GCode/ThumbnailData.hpp"

namespace Slic3r {
namespace Search {
struct OptionViewParameters;
} // namespace Search
} // namespace Slic3r

class wxString;
class wxMouseEvent;
class wxKeyEvent;
struct ImRect;


namespace Slic3r {
namespace GUI {

struct KeyChord;

bool get_data_from_svg(const std::string &filename, unsigned int max_size_px, ThumbnailData &thumbnail_data);

bool slider_behavior(ImGuiID id, const ImRect& region, const ImS32 v_min, const ImS32 v_max, ImS32* out_value, ImRect* out_handle, ImGuiSliderFlags flags = 0, const int fixed_value = -1, const ImVec4& fixed_rect = ImVec4());
bool button_with_pos(ImTextureID   user_texture_id,
                     const ImVec2 &size,
                     const ImVec2 &pos,
                     const ImVec2 &uv0           = ImVec2(0, 0),
                     const ImVec2 &uv1           = ImVec2(1, 1),
                     int           frame_padding = -1,
                     const ImVec4 &bg_col        = ImVec4(0, 0, 0, 0),
                     const ImVec4 &tint_col      = ImVec4(1, 1, 1, 1),
                     const ImVec2 &margin        = ImVec2(0, 0));
bool begin_menu(const char *label, bool enabled = true);
void end_menu();
bool menu_item_with_icon(const char *label, const char *shortcut, ImVec2 icon_size = ImVec2(0, 0), ImU32 icon_color = 0, bool selected = false, bool enabled = true, bool* hovered = nullptr);


class ImGuiWrapper
{
public:
    // Automation lists and clicks ImGui items, which have no window handles. While recording is on,
    // every item a frame adds is recorded with its id, label, window and rectangle (in ImGui
    // coordinates), along with the values fields show and the text the frame draws, per canvas: the
    // canvas calls set_frame_owner() before new_frame(), and end_frame() publishes the frame's items as
    // that owner's latest. Off unless the GUI instruments are on (`enable_gui_instruments()`); ImGui
    // then skips the hooks with one branch per item.
    struct RecordedItem
    {
        unsigned    id = 0;
        std::string label;  // as passed to ImGui, "##" suffix included
        std::string name;   // given by record_named_item(), for a control whose label names nothing
        std::string window; // name of the ImGui window the item belongs to
        std::string window_name; // given by name_window(), for a window whose ImGui name says nothing (a popup)
        std::string kind;   // slider, drag, input, multiline, combo, or a named control's kind; empty for buttons and checkboxes
        std::string value;  // what a field or a combo shows
        float       x = 0.f, y = 0.f, w = 0.f, h = 0.f;
        int         flags   = 0;     // ImGuiItemStatusFlags
        bool        clipped = false; // its centre, where a click lands, is outside the visible part of its window
        bool        focused = false; // the text field typed keys went to when the frame ended
        bool        disabled = false; // drawn under ImGuiItemFlags_Disabled, so it takes no clicks
    };
    // Text a frame draws with ImGui::Text() and the like; never an item.
    struct RecordedText
    {
        std::string window;
        std::string window_name; // as RecordedItem::window_name
        std::string text;
        float       x = 0.f, y = 0.f, w = 0.f, h = 0.f;
    };

private:
    const ImWchar* m_glyph_ranges{ nullptr };
    const ImWchar* m_glyph_basic_ranges { nullptr };
    // Chinese, Japanese, Korean
    bool m_font_cjk{ false };
    bool m_is_korean{ false };
    float m_font_size{ 18.0 };
    unsigned m_font_texture{ 0 };
    unsigned m_font_another_texture{ 0 };
    float m_style_scaling{ 1.0 };
    unsigned m_mouse_buttons{ 0 };
    bool m_disabled{ false };
    bool m_new_frame_open{ false };
    // ORCA Start of the previous frame, see new_frame().
    std::chrono::steady_clock::time_point m_last_frame_time{};
#if ENABLE_ENHANCED_IMGUI_SLIDER_FLOAT
    bool m_requires_extra_frame{ false };
#endif // ENABLE_ENHANCED_IMGUI_SLIDER_FLOAT
    std::map<wchar_t, int> m_custom_glyph_rects_ids;
    std::string m_clipboard_text;
    // Keys held down, each with whether ImGui claimed its press.
    std::map<int, bool> m_key_claims;
    // Item recording for automation, see set_item_recording(). UI thread only.
    struct RecordedFrame
    {
        std::vector<RecordedItem> items;
        std::vector<RecordedText> texts;
        // Root window's ImGui name -> name_window()'s name, applied to the items and texts when the frame ends
        std::map<std::string, std::string> window_names;
    };
    bool                                                m_item_recording{ false };
    const void*                                         m_frame_owner{ nullptr };
    RecordedFrame                                       m_frame;
    std::map<const void*, RecordedFrame>                m_recorded;
    // The last string ImGui hashed into an id, the label of the item it is about to add.
    unsigned                                            m_last_string_id{ 0 };
    std::string                                         m_last_string;
    // Whether ImGui claimed the last key-down, for the char event that follows it.
    std::optional<bool> m_char_claim;

public:
    struct LastSliderStatus {
        bool hovered { false };
        bool edited  { false };
        bool clicked { false };
        bool deactivated_after_edit { false };
        // flag to indicate possibility to take snapshot from the slider value
        // It's used from Gizmos to take snapshots just from the very beginning of the editing
        bool can_take_snapshot { false };
        // When Undo/Redo snapshot is taken, then call this function
        void invalidate_snapshot() { can_take_snapshot = false; }
    };

    ImGuiWrapper();
    ~ImGuiWrapper();

    void read_glsl_version();

    void set_language(const std::string &language);
    void set_display_size(float w, float h);
    void set_scaling(float font_size, float scale_style, float scale_both);
    bool update_mouse_data(wxMouseEvent &evt);
    bool update_key_data(wxKeyEvent &evt);

    float get_font_size() const { return m_font_size; }
    float get_style_scaling() const { return m_style_scaling; }
    const ImWchar *get_glyph_ranges() const { return m_glyph_ranges; } // language specific

    void new_frame();
    // Ends the frame and returns its draw data without drawing it.
    ImDrawData* end_frame();

    void                      set_item_recording(bool on);
    bool                      item_recording() const { return m_item_recording; }
    void                      set_frame_owner(const void* owner) { m_frame_owner = owner; }
    std::vector<RecordedItem> recorded_items(const void* owner) const;
    std::vector<RecordedText> recorded_texts(const void* owner) const;
    // Names the control just drawn for automation when its ImGui label names nothing: an empty or
    // "##"-only label, or no item at all (Dummy, Image, a hand-made click test). A real item (an
    // image button, an empty-label combo) is named in its own record; anything else gets a record of
    // its own at the last item's rectangle, or at [min, max], with the id `name` hashes to in the
    // current ID scope (and its place among same-named ones there). Changes nothing ImGui does, and
    // costs one branch while recording is off.
    // `checked` (0 or 1) makes it a toggle that reports its state; -1 leaves it a plain control.
    // `value` is what a control that is no ImGui field shows (a hand-drawn slider's position).
    void record_named_item(const std::string& name, const char* kind = "button", int checked = -1);
    void record_named_item(const std::string& name, const char* kind, const ImVec2& min, const ImVec2& max, int checked = -1,
                           const std::string& value = {});
    // Names the current root window and its child windows for automation, for a window ImGui names by an
    // id hash (a popup).
    void name_window(const std::string& name);
    // Names the item `id` drawn earlier this frame, for a control that is no longer the current
    // window's last item (a combo, whose popup is the current window while it is open). Returns
    // whether this frame recorded that item.
    bool record_item_name(unsigned id, const std::string& name, const char* kind, int checked = -1);
    // Called by the ImGui test-engine hooks; not for other use.
    void record_item_add(unsigned id, float x0, float y0, float x1, float y1, const char* window, bool clipped, bool disabled);
    void record_item_info(unsigned id, const char* label, int flags);
    void record_item_value(unsigned id, const char* kind, const char* value, int flags);
    void record_text(const char* window, float x0, float y0, float x1, float y1, const char* text, const char* text_end);
    void record_string_id(unsigned id, const char* str, const char* str_end);
    void render(ImDrawData* draw_data);
    // Hash of every draw list's vertices, indices and commands.
    static ImGuiID draw_data_signature(const ImDrawData* draw_data);

    float scaled(float x) const { return x * m_font_size; }
    ImVec2 scaled(float x, float y) const { return ImVec2(x * m_font_size, y * m_font_size); }
    /// <summary>
    /// Extend ImGui::CalcTextSize to use string_view
    /// </summary>
    static ImVec2 calc_text_size(std::string_view text, bool  hide_text_after_double_hash = false, float wrap_width = -1.0f);
    static ImVec2 calc_text_size(const std::string& text, bool  hide_text_after_double_hash = false, float wrap_width = -1.0f);
    static ImVec2 calc_text_size(const wxString &text, bool  hide_text_after_double_hash = false, float wrap_width = -1.0f);
    ImVec2 calc_button_size(const wxString &text, const ImVec2 &button_size = ImVec2(0, 0)) const;
    float find_widest_text(std::vector<wxString> &text_list);
    ImVec2 get_item_spacing() const;
    float  get_slider_float_height() const;
    const LastSliderStatus& get_last_slider_status() const { return m_last_slider_status; }
    LastSliderStatus& get_last_slider_status() { return m_last_slider_status; }

    void set_next_window_pos(float x, float y, int flag, float pivot_x = 0.0f, float pivot_y = 0.0f);
    void set_next_window_bg_alpha(float alpha);
	void set_next_window_size(float x, float y, ImGuiCond cond);

    /* BBL style widgets */
    bool bbl_combo_with_filter(const char* label, const std::string& preview_value, const std::vector<std::string>& all_items, std::vector<int>* filtered_items_idx, bool* is_filtered, float item_height = 0.0f);
    bool bbl_input_double(const wxString &label, const double &value, const std::string &format = "%0.2f");
    bool bbl_slider_float(const std::string &label, float* v, float v_min, float v_max, const char* format = "%.3f", float power = 1.0f, bool clamp = true, const wxString& tooltip = {});
    bool bbl_slider_float_style(const std::string &label, float* v, float v_min, float v_max, const char* format = "%.3f", float power = 1.0f, bool clamp = true, const wxString& tooltip = {});

    bool begin(const std::string &name, int flags = 0);
    bool begin(const wxString &name, int flags = 0);
    bool begin(const std::string& name, bool* close, int flags = 0);
    bool begin(const wxString& name, bool* close, int flags = 0);
    void end();

    bool button(const wxString &label, const wxString& tooltip = {});
    bool bbl_button(const wxString &label, const wxString& tooltip = {});
    bool button(const wxString& label, float width, float height);
    bool button(const wxString& label, const ImVec2 &size, bool enable); // default size = ImVec2(0.f, 0.f)
    // `name` names the button for automation (see record_named_item()).
    bool glyph_button(wchar_t icon_char, ImVec2 icon_size, const std::string& name = {}); // ORCA
    bool radio_button(const wxString &label, bool active);
    static ImVec4          to_ImVec4(const ColorRGB &color);
    bool input_double(const std::string &label, const double &value, const std::string &format = "%.3f");
    bool input_double(const wxString &label, const double &value, const std::string &format = "%.3f");
    bool input_vec3(const std::string &label, const Vec3d &value, float width, const std::string &format = "%.3f");
    bool checkbox(const wxString &label, bool &value);
    bool bbl_checkbox(const wxString &label, bool &value);
    bool bbl_radio_button(const char *label, bool active);
    bool bbl_sliderin(const char *label, int *v, int v_min, int v_max, const char *format = "%d", ImGuiSliderFlags flags = 0);
    static void text(const char *label);
    static void text(const std::string &label);
    static void text(const wxString &label);
    void warning_text(const char *all_text);
    void warning_text(const wxString &all_text);
    static void text_colored(const ImVec4& color, const char* label);
    static void text_colored(const ImVec4& color, const std::string& label);
    static void text_colored(const ImVec4& color, const wxString& label);
    void text_wrapped(const char *label, float wrap_width);
    void text_wrapped(const std::string &label, float wrap_width);
    void text_wrapped(const wxString &label, float wrap_width);
    void tooltip(const char *label, float wrap_width);
    void tooltip(const std::string &label, float wrap_width);
    void tooltip(const wxString &label, float wrap_width);
    void filament_group(const std::string &filament_type, const char *hex_color, unsigned char filament_id, float align_width);

    // text size and is_multi_line
    std::tuple<ImVec2,bool> calculate_filament_group_text_size(const std::string& filament_type);
    void sub_title(const std::string &label);


    // Float sliders: Manually inserted values aren't clamped by ImGui.Using this wrapper function does (when clamp==true).
#if ENABLE_ENHANCED_IMGUI_SLIDER_FLOAT
    ImVec2 get_slider_icon_size() const;
    bool slider_float(const char* label, float* v, float v_min, float v_max, const char* format = "%.3f", float power = 1.0f, bool clamp = true, const wxString& tooltip = {}, bool show_edit_btn = true);
    bool slider_float(const std::string& label, float* v, float v_min, float v_max, const char* format = "%.3f", float power = 1.0f, bool clamp = true, const wxString& tooltip = {}, bool show_edit_btn = true);
    bool slider_float(const wxString& label, float* v, float v_min, float v_max, const char* format = "%.3f", float power = 1.0f, bool clamp = true, const wxString& tooltip = {}, bool show_edit_btn = true);
#else
    bool slider_float(const char* label, float* v, float v_min, float v_max, const char* format = "%.3f", float power = 1.0f, bool clamp = true);
    bool slider_float(const std::string& label, float* v, float v_min, float v_max, const char* format = "%.3f", float power = 1.0f, bool clamp = true);
    bool slider_float(const wxString& label, float* v, float v_min, float v_max, const char* format = "%.3f", float power = 1.0f,  bool clamp = true);
#endif // ENABLE_ENHANCED_IMGUI_SLIDER_FLOAT

    bool image_button(ImTextureID user_texture_id, const ImVec2& size, const ImVec2& uv0 = ImVec2(0.0, 0.0), const ImVec2& uv1 = ImVec2(1.0, 1.0), int frame_padding = -1, const ImVec4& bg_col = ImVec4(0.0, 0.0, 0.0, 0.0), const ImVec4& tint_col = ImVec4(1.0, 1.0, 1.0, 1.0), ImGuiButtonFlags flags = 0);
    // `name` names the button for automation (see record_named_item()).
    bool image_button(const wchar_t icon, const wxString& tooltip = L"", const std::string& name = {});

    // Use selection = -1 to not mark any option as selected
    bool combo(const std::string& label, const std::vector<std::string>& options, int& selection, ImGuiComboFlags flags = 0, float label_width = 0.0f, float item_width = 0.0f);
    bool combo(const wxString& label, const std::vector<std::string>& options, int& selection, ImGuiComboFlags flags = 0, float label_width = 0.0f, float item_width = 0.0f);
    bool undo_redo_list(const ImVec2& size, const bool is_undo, bool (*items_getter)(const bool, int, const char**), int& hovered, int& selected, int& mouse_wheel);
    void search_list(const ImVec2& size, bool (*items_getter)(int, const char** label, const char** tooltip), char* search_str,
                     Search::OptionViewParameters &view_params,
                     int &                         selected,
                     bool &                        edited,
                     int &                         mouse_wheel,
                     bool                          is_localized);
    void bold_text(const std::string &str);
    void title(const std::string& str);
    void title(const std::string &str, bool suppress_seperator);

    // ORCA: Row of labeled segments in one rounded track, exactly one of them selected. Returns true when
    // the user picks another segment, whose index is then in "selected". Labels are UTF-8, e.g. from _u8L().
    // The track is drawn in ImGuiCol_FrameBg, the selected segment in ImGuiCol_Button / ImGuiCol_ButtonHovered,
    // and ImGuiStyleVar_FramePadding sets the padding around each label
    bool multi_switch(const char* id, const std::vector<std::string>& labels, int& selected, const float min_btn_width = -1.f);

    // set font
    const std::vector<std::string> get_fonts_names() const { return m_fonts_names; }
    bool push_bold_font();
    bool pop_bold_font();
    bool push_font_by_name(std::string font_name);
    bool pop_font_by_name(std::string font_name);
    void load_fonts_texture();
    void destroy_fonts_texture();

    void disabled_begin(bool disabled);
    void disabled_end();

    bool want_mouse() const;
    bool want_keyboard() const;
    bool want_text_input() const;
    bool want_any_input() const;
    // True while an ImGui InputText is active, without the one-frame lag of want_text_input().
    bool text_input_active() const;
    // True while an ImGui modal popup is on screen.
    bool modal_popup_open() const;
    // True while any ImGui popup is on screen, modal or not.
    bool popup_open() const;
    // Closes the topmost popup on screen unless it is a modal, which handles Esc itself.
    void close_top_popup();
    // True for every key while a modal is open, and for text-editing keys while an InputText is active.
    bool owns_key(const KeyChord& chord) const;
    // True while the left mouse button holds an ImGui item, such as a slider being dragged.
    bool item_held() const;
    // True while a popup is open, an item is held or an InputText is active.
    bool owns_keyboard() const;
    // Returns owns_keyboard() as of the key's key-down, so its repeats, char event and release get the
    // same answer. Call it once per event.
    bool claim_key_event(const wxKeyEvent& evt);
    // Drops the record of held keys, whose key-ups are sent to the window that takes the focus.
    void forget_key_claims();

    // Optional inputs are used for set up value inside of an optional, with default value
    // 
    // Extended function ImGui::InputInt to work with std::optional<int>, when value == def_val optional is released.
    static bool input_optional_int(const char *label, std::optional<int>& v, int step=1, int step_fast=100, ImGuiInputTextFlags flags=0, int def_val = 0);    
    // Extended function ImGui::InputFloat to work with std::optional<float> value near def_val cause release of optional
    static bool input_optional_float(const char* label, std::optional<float> &v, float step = 0.0f, float step_fast = 0.0f, const char* format = "%.3f", ImGuiInputTextFlags flags = 0, float def_val = .0f);
    // Extended function ImGui::DragFloat to work with std::optional<float> value near def_val cause release of optional
    static bool drag_optional_float(const char* label, std::optional<float> &v, float v_speed, float v_min, float v_max, const char* format, float power, float def_val = .0f);
    // Extended function ImGuiWrapper::slider_float to work with std::optional<float> value near def_val cause release of optional
    bool slider_optional_float(const char* label, std::optional<float> &v, float v_min, float v_max, const char* format = "%.3f", float power = 1.0f, bool clamp = true, const wxString& tooltip = {}, bool show_edit_btn = true, float def_val = .0f);
    // Extended function ImGuiWrapper::slider_float to work with std::optional<int>, when value == def_val than optional release its value
    bool slider_optional_int(const char* label, std::optional<int> &v, int v_min, int v_max, const char* format = "%.3f", float power = 1.0f, bool clamp = true, const wxString& tooltip = {}, bool show_edit_btn = true, int def_val = 0);

    /// <summary>
    /// Change position of imgui window
    /// </summary>
    /// <param name="window_name">ImGui identifier of window</param>
    /// <param name="output_window_offset">[output] optional </param>
    /// <param name="try_to_fix">When True Only move to be full visible otherwise reset position</param>
    /// <returns>New offset of window for function ImGui::SetNextWindowPos</returns>
    static std::optional<ImVec2> change_window_position(const char *window_name, bool try_to_fix);

    /// <summary>
    /// Use ImGui internals to unactivate (lose focus) in input.
    /// When input is activ it can't change value by application.
    /// </summary>
    static void left_inputs();

    /// <summary>
    /// Truncate text by ImGui draw function to specific width
    /// NOTE 1: ImGui must be initialized
    /// NOTE 2: Calculation for actual acive imgui font
    /// </summary>
    /// <param name="text">Text to be truncated</param>
    /// <param name="width">Maximal width before truncate</param>
    /// <param name="tail">String puted on end of text to be visible truncation</param>
    /// <returns>Truncated text</returns>
    static std::string trunc(const std::string &text,
                             float              width,
                             const char        *tail = " ..");

    /// <summary>
    /// Escape ## in data by add space between hashes
    /// Needed when user written text is visualized by ImGui.
    /// </summary>
    /// <param name="text">In/Out text to be escaped</param>
    static void escape_double_hash(std::string &text);

    /// <summary>
    /// Suggest loacation of dialog window,
    /// dependent on actual visible thing on platter
    /// like Gizmo menu size, notifications, ...
    /// To be near of polygon interest and not over it.
    /// And also not out of visible area.
    /// </summary>
    /// <param name="dialog_size">Define width and height of diaog window</param>
    /// <param name="interest">Area of interest. Result should be close to it</param>
    /// <param name="canvas_size">Available space a.k.a GLCanvas3D::get_current_canvas3D()</param>
    /// <returns>Suggestion for dialog offest</returns>
    static ImVec2 suggest_location(const ImVec2          &dialog_size,
                                   const Slic3r::Polygon &interest,
                                   const ImVec2          &canvas_size);

    /// <summary>
    /// Visualization of polygon
    /// </summary>
    /// <param name="polygon">Define what to draw</param>
    /// <param name="draw_list">Define where to draw it</param>
    /// <param name="color">Color of polygon</param>
    /// <param name="thickness">Width of polygon line</param>
    static void draw(const Polygon &polygon,
                     ImDrawList *   draw_list = ImGui::GetOverlayDrawList(),
                     ImU32 color     = ImGui::GetColorU32(COL_ORANGE_LIGHT),
                     float thickness = 3.f);

    /// <summary>
    /// Draw symbol of cross hair
    /// </summary>
    /// <param name="position">Center of cross hair</param>
    /// <param name="radius">Circle radius</param>
    /// <param name="color">Color of symbol</param>
    /// <param name="num_segments">Precission of circle</param>
    /// <param name="thickness">Thickness of Line in symbol</param>
    static void draw_cross_hair(const ImVec2 &position,
                                float         radius       = 16.f,
                                ImU32         color        = ImGui::GetColorU32(ImVec4(1.f, 1.f, 1.f, .75f)),
                                int           num_segments = 0,
                                float         thickness    = 4.f);

    /// <summary>
    /// Fill a rect with a filament gradient ramp, one band per pixel row, ramp.front() along
    /// the bottom edge. Bands rather than one interpolated rect, because the ramp follows the
    /// slot's gradient curve and ImGui's corner interpolation could only draw a straight fade.
    /// </summary>
    /// <param name="draw_list">Define where to draw it</param>
    /// <param name="top_left">Upper left corner of the rect</param>
    /// <param name="bottom_right">Lower right corner of the rect</param>
    /// <param name="ramp">Colours printed, bottom of the model first</param>
    static void draw_gradient_ramp(ImDrawList *          draw_list,
                                   const ImVec2 &        top_left,
                                   const ImVec2 &        bottom_right,
                                   const std::vector<wxColour> &ramp);

    /// <summary>
    /// Check that font ranges contain all chars in string
    /// (rendered Unicodes are stored in GlyphRanges)
    /// </summary>
    /// <param name="font">Contain glyph ranges</param>
    /// <param name="text">Vector of character to check</param>
    /// <returns>True when all glyphs from text are in font ranges</returns>
    static bool contain_all_glyphs(const ImFont *font, const std::string &text);
    static bool is_chars_in_ranges(const ImWchar *ranges, const char *chars_ptr);
    static bool is_char_in_ranges(const ImWchar *ranges, unsigned int letter);

    bool requires_extra_frame() const { return m_requires_extra_frame; }
    void set_requires_extra_frame() { m_requires_extra_frame = true; }
    void reset_requires_extra_frame() { m_requires_extra_frame = false; }
    // ORCA Call right after a widget with +/- buttons. ImGui repeats a held button only on new frames and the
    // canvas renders on events only, so keep frames coming while the widget is held.
    void request_frames_while_held()
    {
        if (ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left))
            set_requires_extra_frame();
    }

    void disable_background_fadeout_animation();

    static ImU32 to_ImU32(const ColorRGBA& color);
    static ImVec4 to_ImVec4(const ColorRGBA& color);
    static ColorRGBA from_ImU32(const ImU32& color);
    static ColorRGBA from_ImVec4(const ImVec4& color);

    ImFontAtlasCustomRect* GetTextureCustomRect(const wchar_t& tex_id);

    static const ImVec4 COL_GREY_DARK;
    static const ImVec4 COL_GREY_LIGHT;
    static const ImVec4 COL_ORANGE_DARK;
    static const ImVec4 COL_ORANGE_LIGHT;
    static const ImVec4 COL_WINDOW_BACKGROUND;
    static const ImVec4 COL_BUTTON_BACKGROUND;
    static const ImVec4 COL_BUTTON_HOVERED;
    static const ImVec4 COL_BUTTON_ACTIVE;

    //BBS add more colors
    static const ImVec4 COL_RED;
    static const ImVec4 COL_GREEN;
    static const ImVec4 COL_BLUE;
    static const ImVec4 COL_BLUE_LIGHT;
    static const ImVec4 COL_GREEN_LIGHT;
    static const ImVec4 COL_HOVER;
    static const ImVec4 COL_ACTIVE;
    static const ImVec4 COL_TITLE_BG;
    static const ImVec4 COL_WINDOW_BG;
    static const ImVec4 COL_WINDOW_BG_DARK;
    static const ImVec4 COL_TOOLBAR_BG;
    static const ImVec4 COL_TOOLBAR_BG_DARK;
    static const ImVec4 COL_SEPARATOR;
    static const ImVec4 COL_SEPARATOR_DARK;
    static const ImVec4 COL_ORCA;
    static const ImVec4 COL_ORCA_DARK;
    static const ImVec4 COL_ORCA_HOVER;
    static const ImVec4 COL_ORCA_HOVER_DARK;
    static const ImVec4 COL_MODIFIED;
    static const ImVec4 COL_WARNING;

    //BBS
    static void on_change_color_mode(bool is_dark);
    static bool is_dark_mode(); // ORCA allow helper files call m_is_dark_mode without calling wxGetApp().dark_mode()
    static void push_toolbar_style(const float scale);
    static void pop_toolbar_style();
    static void push_menu_style(const float scale);
    static void pop_menu_style();
    static void push_common_window_style(const float scale);
    static void pop_common_window_style();
    static void push_confirm_button_style();
    static void pop_confirm_button_style();
    static void push_cancel_button_style();
    static void pop_cancel_button_style();
    static void push_button_disable_style();
    static void pop_button_disable_style();
    static void push_combo_style(const float scale);
    static void pop_combo_style();
    static void push_radio_style(const float scale);
    static void pop_radio_style();
    static void push_multi_switch_style(const float scale);
    static void pop_multi_switch_style();

    //BBS
    static int TOOLBAR_WINDOW_FLAGS;

    bool display_initialized() const;

private:
    void init_font(bool compress);
    void init_input();
    void init_style();
    void render_draw_data(ImDrawData *draw_data);
    void destroy_font();
    std::vector<unsigned char> load_svg(const std::string& bitmap_name, unsigned target_width, unsigned target_height, unsigned *outwidth, unsigned *outheight);

    static const char* clipboard_get(void* user_data);
    static void clipboard_set(void* user_data, const char* text);

    LastSliderStatus m_last_slider_status;
    ImFont* default_font = nullptr;
    ImFont* bold_font = nullptr;
    std::map<std::string, ImFont*> im_fonts_map;
    std::vector<std::string> m_fonts_names;
};

class IMTexture
{
public:
    // load svg file to thumbnail data, specific width, height is thumbnailData width, height
    static bool load_from_svg_file(const std::string& filename, unsigned width, unsigned height, ImTextureID &texture_id);
};


} // namespace GUI
} // namespace Slic3r

#endif // slic3r_ImGuiWrapper_hpp_

