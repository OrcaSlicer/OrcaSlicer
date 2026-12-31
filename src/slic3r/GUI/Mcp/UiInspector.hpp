#pragma once

#include "CanvasTarget.hpp"
#include "UiRefs.hpp"
#include "slic3r/GUI/ImGuiWrapper.hpp"

#include <imgui/imgui.h>
#include <nlohmann/json.hpp>

#include <wx/dataview.h>
#include <wx/gdicmn.h>
#include <wx/mousestate.h>
#include <wx/weakref.h>
#include <wx/window.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class wxBookCtrlBase;
class wxWebView;
class wxEventLoopBase;
class wxIdleEvent;
class wxMenu;
class wxMenuItem;
class wxTopLevelWindow;
struct ImGuiWindow;

namespace Slic3r {

class GLVolume;

namespace GUI {

class GLCanvas3D;
class GLToolbar;
class GLToolbarItem;

namespace Mcp {

class ModalTracker;

// What a ref or locator points at.
struct UiTarget
{
    enum class Kind { Window, MenuItem, ToolbarItem, Gizmo, ImGuiItem, Row, PlateIcon, WebElement };
    Kind                kind = Kind::Window;
    wxWeakRef<wxWindow> window;        // Window: the window; others: the frame or GL canvas window
    GLCanvas3D*         canvas = nullptr;
    int                 menu_id = -1;  // MenuItem
    std::string         menu_path;     // "File>Export>Export G-code"
    std::string         name;          // ToolbarItem name, Gizmo name, notebook page text
    int                 page = -1;     // Window: a page of the notebook `window`
    int                 gizmo = -1;
    unsigned            imgui_id = 0;  // ImGuiItem
    std::string         imgui_label, imgui_window; // the label it is listed by (see imgui_display_labels()), its window's full name
    std::string         imgui_name;                // see imgui_item_name()
    int                 imgui_twins = 0;           // items with its name in its window when found (see imgui_find_item())
    float               x = 0.f, y = 0.f, w = 0.f, h = 0.f; // ImGuiItem rectangle in ImGui coordinates
    // Row of the list `window`, by its labels from the top and how many earlier rows of the list have
    // the same labels; found again for each use, since lists rebuild their rows. `column` names the
    // cell to act on, empty for the row's first.
    std::vector<std::string> row_path;
    int                      row_twin = 0;
    std::string              column;
    // A part a window draws itself (CustomHitTargets), by its name, with `window` the control that draws it.
    std::string              part;
    // PlateIcon of the Prepare view's `canvas`: the plate and the icon's picking action (plate_icon_action()).
    int                      plate = -1, plate_action = -1;
    // WebElement of the page in the web view `window`: the page agent's key for it (a number, or
    // "<frame key>/<frame document>/<key>" inside a plugin configuration frame), the page's document
    // token, what the snapshot listed it as, and the title of its window for locators (empty for the
    // main window). The page tells whether the element is still there.
    nlohmann::json           web_key;
    std::string              web_doc, web_kind, web_label, web_within;
    nlohmann::json      locator;
};

// A row of a list, tree, table or drop-down list, as widget_list lists it and row locators find it.
struct ListRow
{
    std::vector<std::string> path;        // labels from the top: the row's own label last
    std::string              value;       // its other cells' text, joined with " | "
    std::string              note;        // what the row stands for (object list rows, by model indices)
    int                      checked = -1; // its checkbox cell: 0/1; -1 for none
    bool                     enabled = true, selected = false;
    bool                     shown   = true; // every tree branch above it is expanded
    int                      depth   = 0;    // nesting below the list
    int                      twin    = 0;    // earlier rows of the list with the same path
    wxDataViewItem           item;           // a data view's row
    int                      index   = -1;   // the position of a row of any other list
};

struct SnapshotOptions
{
    std::string root = "all";   // all | main | dialog | popup | <ref of a window>
    int         max_nodes = 400;
    bool        include_imgui = true;
    bool        include_menus = true;
    bool        visible_only  = true;
    std::string query;
    // Web pages: their elements are listed under their web view, with a budget of their own so a
    // large page never crowds the widgets out. `pages` holds what the tool read from each page
    // (UiInspector::snapshot_pages() names them) before the walk: the agent's snapshot, or {note}
    // for a page that was not read.
    bool                                      include_web   = true;
    int                                       max_web_nodes = 300;
    std::map<const wxWindow*, nlohmann::json> pages;
};

struct ClickOptions
{
    std::string button = "left"; // left | right | middle
    bool        double_click = false;
    std::vector<std::string> modifiers; // ctrl, shift, alt, cmd
    // Logical pixels from the target's top left: a point of a 3D canvas or of a custom-drawn widget.
    bool        at_point = false;
    int         x = 0, y = 0;
};

// Lists and drives the GUI for widget_list and the input tools: wx widgets of every shown top-level window, the
// menus, the 3D canvases' toolbar items, gizmos and ImGui items. Input is synthesized as wx
// events delivered to the widgets' own handlers (no OS input, focus or pointer needed), with
// semantic activation for controls whose handlers listen to command events. UI thread only.
class UiInspector
{
public:
    UiInspector(ModalTracker& modals, std::function<uint64_t()> ui_generation)
        : m_modals(modals), m_ui_generation(std::move(ui_generation))
    {}
    ~UiInspector()
    {
        release_click_pointer();
        capture_menus(false);
    }
    UiInspector(const UiInspector&)            = delete;
    UiInspector& operator=(const UiInspector&) = delete;

    // {tree, nodes, omitted}
    nlohmann::json snapshot(const SnapshotOptions& options);
    // The open windows as window_list lists them, in widget_list's order: the main window, the windows
    // that don't block, then the modal dialogs in the order they opened, so the topmost is last. Each
    // has the ref widget_list gives it. A native dialog has no ref, and a window hidden from automation
    // is listed by its title and kind alone, so an agent knows it is there and out of reach.
    nlohmann::json windows();
    // One window of windows(), `modal` saying whether it blocks the app: its title, kind and modal, then
    // hidden or native for a window no tool reaches, else a new ref, web, x and y where the platform
    // knows them, width, height, state and resizable. window_set replies with the same fields.
    nlohmann::json window_entry(wxTopLevelWindow& window, bool modal);
    // The web views a snapshot with `options` walks whose pages it lists: shown ones under its
    // roots, and while a modal dialog is open only those in the topmost one. `behind` gets the
    // others under the roots, which are listed without their pages.
    std::vector<wxWebView*> snapshot_pages(const SnapshotOptions& options, std::vector<wxWebView*>* behind = nullptr);
    // The shown web views in snapshot order, in the top-level window titled `within` when it is not
    // empty: where a web locator looks.
    std::vector<wxWebView*> web_views(const std::string& within);
    // A ref ("w12") or a locator object. Throws ToolFailure.
    UiTarget resolve(const nlohmann::json& target);
    // The locator that finds `target` again in another session, with "index" when it alone would
    // match several elements. What the journal records.
    nlohmann::json locator_for(const UiTarget& target);

    nlohmann::json click(const UiTarget& target, const ClickOptions& options);
    // Scrolls a data view row to view and says whether it has its place there yet: GTK lays a list's
    // rows out a frame after they change. Any other target has its place.
    bool place_row(const UiTarget& target);
    // A checkable ImGui item whose click takes effect at the app's next idle moment (the Preview menu's dragging
    // items) replies {checked, awaiting: the state asked for}; the caller polls imgui_checked() for it.
    nlohmann::json input(const UiTarget& target, const nlohmann::json& value, bool submit);
    // Whether a checkable ImGui item is checked, read from a frame drawn now.
    bool imgui_checked(const UiTarget& target);
    nlohmann::json key(const UiTarget* target, const std::string& chord, const std::string& text);
    // Where keys without a target go: the focused window inside the topmost modal dialog or that
    // dialog itself while one is open, else the focused window, else the 3D view shown.
    wxWindow* key_target(const UiTarget* target) const;
    // Mouse gestures on a 3D canvas: move, down, up, click, drag, wheel, at canvas pixels or at
    // points of the model (not on the Design view, whose model is not Prepare's). `owner` started the call: "" for a client, else the job of the run
    // running it, which a held press belongs to (see release_held()). It throws before the first
    // event when a point does not resolve; the caller ends a press held from before then.
    nlohmann::json mouse(GLCanvas3D& canvas, const nlohmann::json& gesture, const std::string& owner);
    struct GestureStep
    {
        std::function<void()> run;
        // Whether the step lets go of a button or key or clears the input, which a gesture that stops part way still runs.
        bool release = false;
        // 1 for a button press, -1 for a button-up, so that a gesture that stops sends no up for a press it never sent.
        int button = 0;
    };
    using GestureSteps = std::vector<GestureStep>;
    // A gesture whose events are delivered one UI call at a time and draw no frame of their own.
    struct NaturalGesture
    {
        uint64_t     id = 0;
        GLCanvas3D*  canvas = nullptr;
        GestureSteps steps;
        std::size_t  next    = 0; // the first step not delivered
        int          pressed = 0; // how many buttons it has pressed and not let go
    };
    // Queues the events mouse() would deliver as the natural gesture under way. Until it ends, the canvas ignores the
    // real mouse, touchpad and keyboard and a loss of the focus or the mouse capture. A wheel where the pointer already
    // is, for the canvas and for ImGui, gets no move first. A point of the model is judged covered or not by the last
    // frame drawn, so the canvas should owe none. Throws while a person holds a button in the canvas.
    nlohmann::json start_natural(GLCanvas3D& canvas, const nlohmann::json& gesture, const std::string& owner);
    // The natural gesture under way, else null. Other input to the main window is refused meanwhile, since it would
    // clear what the gesture holds.
    const NaturalGesture* natural() const { return m_natural ? &*m_natural : nullptr; }
    void                  deliver_next();
    // Ends the natural gesture `id`, if it is still under way. One that did not complete lets go of what it holds. The
    // canvas hears now of a focus it lost meanwhile and has not got back, and of keys pressed before and let go since.
    void end_natural(uint64_t id, bool completed);
    // Ends a press a `down` left held, with its button-up and the key-ups of its modifiers: the one
    // `owner` started, or any when `owner` is null. A menu this opens is closed unseen.
    void release_held(const std::string* owner);
    // Scrolls a widget into view, as clicks and typing do before they act. An ImGui item outside
    // the visible part of its panel is scrolled into it, and the target's rectangle updated.
    void reveal(UiTarget& target);
    // The 3D canvas a target is in (or the one shown when `target` is null).
    GLCanvas3D* canvas_of(const UiTarget* target) const;

    // Popup and context menus while MCP acts on the UI. A menu that opens through popup_menu() is
    // taken instead of shown, since a native menu loop would hold the UI thread until a person
    // closed it. A call's window for this runs from the start of each of its UI closures until the
    // first idle event with nothing queued after the closure ends, so menus that its queued events
    // open are taken too; it ends sooner when a menu shown at the closure's end closes, or when
    // kMenuWindowGrace runs out. Between calls a person's menu shows. Only menus of the event loop a
    // closure ran in are taken: a person's right click in a dialog that a call opened shows its menu.
    // An input call arms a capture (arm_menu()), which the first menu it opens goes to: listed, or
    // the item it names run. Any other menu is closed unseen and kept for closed_menus().

    // Installs the capture in SyntheticInput, or removes it.
    void capture_menus(bool on);
    // UiInvoker's activity hook: a closure of `tool` starts or ends.
    void ui_activity(const std::string& tool, bool running);
    // Called in a closure that only reads, so that it opens no window. It also ends the earlier windows of its loop when
    // nothing is queued, since what their calls queued has then run. A menu that opens after it is a person's, unless a
    // capture waits for it.
    void leave_menus();
    // Arms a capture in the active event loop, for the item `path` names ("Add Modifier>Cylinder"),
    // or for a listing when it is empty. Returns the token for disarm_menu().
    int arm_menu(const std::string& path);
    // Ends a capture: {popup_menu: listing} for a menu it listed, {ran: path} for the item it ran,
    // either with menus_closed when more menus opened after it; {} when no menu opened. Throws
    // ToolFailure when no menu opened for a `path`, or the menu had no item it could run.
    nlohmann::json disarm_menu(int token);
    // Ends a capture without reading it, when the input failed.
    void drop_menu(int token);
    // The last menus closed unseen, oldest first: {tool, ago_s, items, disabled?, checked?}.
    nlohmann::json closed_menus() const;
    // SyntheticInput's capture: true when it took `menu`, which `owner` was about to show.
    bool on_menu(wxMenu& menu, wxWindow& owner);

private:
    void walk(wxWindow* window, int depth, std::vector<UiNode>& nodes, std::size_t& omitted, const SnapshotOptions& options);
    void add_page(wxWebView& web, int depth, std::vector<UiNode>& nodes, std::size_t& omitted, const SnapshotOptions& options);
    // The roots a snapshot walks, each window followed by its popups.
    std::vector<wxWindow*> snapshot_roots(const SnapshotOptions& options);
    // Page nodes in the snapshot being taken, which count against max_web_nodes, not max_nodes.
    std::size_t m_web_nodes = 0;
    void add_menus(wxMenu* menu, const std::string& path, wxWindow* frame, int depth, std::vector<UiNode>& nodes, std::size_t& omitted,
                   const SnapshotOptions& options);
    void add_canvas_items(GLCanvas3D& canvas, int depth, std::vector<UiNode>& nodes, std::size_t& omitted, const SnapshotOptions& options);
    bool push(UiNode node, UiTarget target, std::vector<UiNode>& nodes, std::size_t& omitted, const SnapshotOptions& options);
    // A new ref to `target`, live while what it names is.
    std::string add_ref(UiTarget target);
    // What a locator finds, in snapshot order; resolve() and locator_for() share them.
    std::vector<wxWindow*>                                          match_windows(const nlohmann::json& locator);
    std::vector<std::pair<GLCanvas3D*, ImGuiWrapper::RecordedItem>> match_imgui(const nlohmann::json& locator);
    std::vector<std::pair<wxWindow*, ListRow>>                      match_rows(const nlohmann::json& locator);
    // The shown controls that draw a part by the name the locator gives (CustomHitTargets).
    std::vector<wxWindow*> match_parts(const nlohmann::json& locator);
    void add_imgui_items(GLCanvas3D& canvas, int depth, std::vector<UiNode>& nodes, std::size_t& omitted, const SnapshotOptions& options);
    // The item's record in the canvas's last frame; throws when it is gone.
    ImGuiWrapper::RecordedItem imgui_record(const UiTarget& target) const;
    nlohmann::json             imgui_input(UiTarget target, const nlohmann::json& value, bool submit);
    std::vector<std::pair<wxBookCtrlBase*, int>>                    match_tabs(const nlohmann::json& locator);

    // A press a `down` left held, with the modifiers it holds.
    struct HeldGesture
    {
        GLCanvas3D* canvas = nullptr;
        wxPoint     pos;
        int         mods = 0;
        bool        left = false, right = false, middle = false;
        std::string owner;
        // False while a natural gesture has yet to deliver the press.
        bool        pressed = true;
    };

    // The pointer a click on a widget holds on Windows on the point clicked, for code that reads where the mouse is,
    // such as the search popups' Dismiss(). It lasts until the first idle with nothing queued, or kMenuWindowGrace,
    // since wx there dismisses a popup that loses activation from an event it queues after the click; `before` is held
    // again then.
    struct ClickPointer
    {
        wxPoint                               pos;
        std::optional<wxMouseState>           before;
        std::chrono::steady_clock::time_point at;
    };
    void hold_click_pointer(const wxPoint& screen_pos);
    // Holds the click's pointer again after a gesture inside the click let go of it (HeldKeys).
    void keep_click_pointer() const;
    // Whether SyntheticInput holds the last click's pointer still, with no gesture's in its place.
    bool click_pointer_held() const;
    void release_click_pointer();

    ModalTracker&              m_modals;
    // The UI generation refs carry, so that a ref into a rebuilt main window reads stale.
    std::function<uint64_t()>  m_ui_generation;
    RefTable<UiTarget>         m_refs;
    std::optional<HeldGesture> m_held;
    std::optional<ClickPointer> m_click_pointer;
    std::optional<NaturalGesture> m_natural;
    uint64_t                   m_natural_ids = 0;

    // A call's window for taking menus: a closure running, or one that ended before the next idle and
    // at most kMenuWindowGrace ago, while the menus shown when it ended stay open. A capture an input
    // armed keeps taking its menu past that, until the call reads it.
    static constexpr std::chrono::seconds kMenuWindowGrace{1};
    struct MenuWindow
    {
        wxEventLoopBase*                      loop = nullptr;
        std::string                           tool;
        bool                                  running = true;
        bool                                  acts    = true; // false once the closure called leave_menus()
        std::chrono::steady_clock::time_point ended;
        // Menus shown when it ended; a right click elsewhere closes one and opens another with no idle between.
        std::size_t menus_open = 0;
    };
    struct MenuCapture
    {
        int              token = 0;
        std::string      path;
        std::string      tool; // the call that armed it
        wxEventLoopBase* loop  = nullptr;
        bool             fired = false;
        int              closed = 0;
        nlohmann::json   result;
        std::string      error;
        nlohmann::json   details;
    };
    struct ClosedMenu
    {
        std::string                           tool;
        std::chrono::steady_clock::time_point at;
        nlohmann::json                        listing;
    };
    void         on_idle(wxIdleEvent& event);
    MenuCapture* menu_capture(int token);

    bool                     m_capturing_menus = false;
    std::vector<MenuWindow>  m_menu_windows;
    std::vector<MenuCapture> m_menu_captures;
    std::deque<ClosedMenu>   m_closed_menus;
    int                      m_menu_tokens = 0;
};

// The top-level window `w` belongs to: its own, or for a widget in a popup (a drop-down list, the print
// button's menu), the one the popup opened from, which on every port is the popup's parent. Guards and
// `within` judge popup widgets by it.
wxWindow* owning_window(wxWindow* w);
// `w`, one of its parents up to its top-level window, or that window (through a popup, the window the popup belongs
// to) is named kHiddenFromAutomation: a dialog of the person's own, or a pane inside the main window such as the Run
// Script panel.
bool hidden_from_automation(const wxWindow* w);
// A child walk leaves out a window named kHiddenFromAutomation and everything inside it.
bool skipped_by_walks(const wxWindow* w);
// "No modal dialog is open", naming the shown windows that don't block (the Plugins dialog) and how
// to reach them, since an agent sees them as dialogs too. UI thread only.
std::string no_modal_dialog(ModalTracker& modals);
// What a locator's `within` names `w`'s window by: its top-level window's title, empty for the main
// window, whose title follows the project name.
std::string within_of(wxWindow* w);
// The shown popups that opened from `top` or from its widgets, which widget_list lists after it.
std::vector<wxWindow*> popups_of(wxWindow* top);

// How an agent reads a widget. widget_list and a modal dialog's description (describe_dialog()) both
// read controls through these, so they say the same about each one. UI thread only.

// The role a window plays for an agent: button, checkbox, toggle, radio, combo, choice, spin, text,
// slider, list, tabs, label, control (a custom-drawn widget that shows a label), canvas, webview,
// dialog, window or popup. Empty for plain containers.
std::string kind_of(wxWindow* w);
// What a control shows: a field's text, a choice's selection, a spin's or slider's number, the end a
// labelled SwitchButton is on, a web view's URL (redacted). Empty for other windows.
std::string value_of(wxWindow* w);
// 1 checked, 0 not, 2 neither (a three-state wxCheckBox undetermined, Orca's CheckBox half-checked for
// an unset setting), -1 for a window with no check state. A selector's option button is checked
// while it is the selected one (selector_option()).
int checked_of(wxWindow* w);
// The part of `w` that holds its check state, takes its click and is disabled: a LabeledCheckBox's own
// CheckBox, since the panel around it stays enabled when it is disabled; `w` itself for any other window.
wxWindow* check_part(wxWindow* w);
// The name an agent knows a window by: a top-level window's title; for an input field, the setting it
// edits or the label left of it on its row; else its own label, or an icon button's tooltip.
std::string label_of(wxWindow* w);
// The option key a setting field edits, from the "parameter name" line of its tooltip, or empty.
std::string option_key_of(wxWindow* w);
// The label of the setting `key` from its definition, in the UI language; empty for an unknown key or one
// without a label.
std::string option_label(const std::string& key);
// A window's name when it says more than the name wx gives every window of its class, else empty.
std::string meaningful_name(wxWindow* w);

// An option of a selector Orca builds of ::Button options: RadioGroup, TabCtrl and MultiSwitchButton.
// Pressing the option only selects it.
struct SelectorOption
{
    wxWindow* selector = nullptr; // null when the window is no selector's option
    int       index    = -1;
    bool      selected = false;
};
SelectorOption selector_option(wxWindow* w);
// The text a selector shows for its option `button`: its label, or for an icon option its tooltip.
// Both the message and label lookup (dialog_button_by_label()) name the option by it.
std::string selector_option_label(wxWindow* button);
// The options a selector window offers and the selected one (-1 for none): RadioGroup, TabCtrl,
// MultiSwitchButton, a SwitchButton with a label at each end, and a notebook whose pages have titles.
// nullopt for any other window.
struct SelectorChoices
{
    std::vector<std::string> options;
    int                      selected = -1;
};
std::optional<SelectorChoices> selector_choices(wxWindow* w);

// Rows of the lists widget_list reads: wxDataViewCtrl (every row, collapsed branches too), wxListBox and
// wxCheckListBox, wxListCtrl, Orca's DropDown, wxGrid (read-only), the Design tab's DesignRowList, the
// Storage tab's cards (ImageGrid) and the steps of a step indicator (read-only, the current one noted).
// Empty for other windows. With a `limit`, only shown rows are read (a tree's collapsed branches are
// skipped), and at most `limit` of them: what a summary of the list costs, whatever its size.
std::vector<ListRow> list_rows(wxWindow* list, std::size_t limit = std::numeric_limits<std::size_t>::max());
bool                 is_row_list(wxWindow* w);
// The names a row's cell is picked by (`column`): header text, "#n" for a column without one, and for
// the object list, which shows no header, fixed English names. Empty for lists without columns.
std::vector<std::string> list_columns(wxWindow* list);
// The rows under `roots` (in snapshot order, popups after the window they belong to) that the labels
// `wanted` name, by row_matches().
std::vector<std::pair<wxWindow*, ListRow>> find_rows(const std::vector<wxWindow*>& roots, const std::vector<std::string>& wanted);
// Acts on a row as a person's click on its cell under `column` does: a data view row is selected as
// the click would select it, with one wxEVT_DATAVIEW_SELECTION_CHANGED for it, while the pointer is
// held over the cell for code that reads where it is; a double click activates it and a right click
// sends its context menu event. A list box row is selected, a drop-down row picked, a table row's cell
// made current, a Design list row clicked at its cell, a Storage card or its button `column` pressed.
// Throws ToolFailure.
nlohmann::json click_row(wxWindow& list, const ListRow& row, const std::string& column, const ClickOptions& options);
// Ticks or clears a row's checkbox cell as a person's click on it does. Throws ToolFailure.
nlohmann::json input_row(wxWindow& list, const ListRow& row, const std::string& column, const nlohmann::json& value);

// The canvases of the plater that are alive now: the 3D view, the preview and the assembly view.
std::vector<GLCanvas3D*> live_canvases();
// The Design tab's view once the tab is built, else null.
GLCanvas3D* design_canvas();
// live_canvases() and the Design view: the canvases widget_list lists and the input tools find items in and send
// input to. The gizmo state and the idle checks read live_canvases(), since the Design view has no
// gizmos.
std::vector<GLCanvas3D*> ui_canvases();
// The 3D view on screen: the Design view while its tab is shown, else the plater's current canvas.
GLCanvas3D* shown_canvas();
// "3d", "preview", "assemble" or "design".
const char* canvas_name(GLCanvas3D* canvas);
// Whether `canvas` is closed, or owes no frame while the app has no event queued that could ask for one. UI thread.
bool canvas_idle(GLCanvas3D* canvas);
// The canvas of a name canvas_name() gives; "" is the Prepare view. Null for an unknown name, and for
// "design" while the Design tab is not built.
GLCanvas3D* canvas_by_name(const std::string& name);
// The stable English name automation uses for a gizmo (GLGizmosManager::EType).
std::string gizmo_name(int type);

// What each recorded ImGui item is listed and found by: its shown label, or for a field with none
// (a slider, drag, input or combo) the text left of it on its row, which only the first field
// after that text takes. Empty when neither exists. Parallel to `items`.
std::vector<std::string> imgui_display_labels(const std::vector<ImGuiWrapper::RecordedItem>& items,
                                              const std::vector<ImGuiWrapper::RecordedText>& texts);
// The name of a recorded item: the one record_named_item() gave it, else its label's id part.
std::string imgui_item_name(const ImGuiWrapper::RecordedItem& item);
// The label of an item's window, which locators' `window` matches; the name ImGuiWrapper::name_window()
// gave the window (a popup's), else the label of its ImGui name.
std::string imgui_item_window(const ImGuiWrapper::RecordedItem& item);
// How many of `items` in `window` have `name`; 0 for no name.
int imgui_twins(const std::vector<ImGuiWrapper::RecordedItem>& items, const std::string& name, const std::string& window);
// Where an item drawn earlier is among `items`: by its id, or, when its label shows its value and so
// changes its id ("1 selected##select_tool_volume", the Text gizmo's font button), by its name if
// one item in `window` has it. `twins` is imgui_twins() when it was found, 0 if unknown: controls
// drawn without an ImGui item take their ids by order among the same-named ones in their ID scope
// (ImGuiWrapper::record_named_item()), so once that number changes an id may be another's, and no
// item is found.
std::optional<std::size_t> imgui_find_item(const std::vector<ImGuiWrapper::RecordedItem>& items,
                                           unsigned                                        id,
                                           const std::string&                              name,
                                           const std::string&                              window,
                                           int                                             twins = 0);
// Whether a field showing `shown` holds `wanted`: numbers equal at the precision the field prints
// (units after the number ignored), anything else exactly.
bool imgui_value_matches(const std::string& shown, const nlohmann::json& wanted);

// The ImGui window a click at `pos` (ImGui coordinates) goes to instead of the scene, found as ImGui
// finds the hovered window: the frontmost one the last frame drew that is shown, takes mouse input
// and holds the point, with ImGui's hover padding and hit-test hole. Null when the click reaches the
// scene.
ImGuiWindow* imgui_window_at(const ImVec2& pos);
// What a reason calls an ImGui window: `the notification "<its first text>"` for a notification,
// `the "<title>" window` for another, its name_window() name when its texts or items carry one,
// "an ImGui window" for one without a title. `texts` and `items` are its canvas's records.
std::string imgui_window_description(const std::string&                             window,
                                     const std::vector<ImGuiWrapper::RecordedText>& texts,
                                     const std::vector<ImGuiWrapper::RecordedItem>& items = {});

// The meshes a click on the model meets, as a person sees them (see check_surface()): shown parts
// that are active or of the instance the open gizmo works on (`own`). Modifiers and negative parts
// are see-through, except `target`, the part the click is for.
std::vector<SurfaceMesh> surface_meshes(const std::vector<GLVolume*>&             volumes,
                                        const GLVolume*                           target,
                                        const std::function<bool(const GLVolume*)>& own);

// A GL toolbar's items, with the visibility and enabled state the canvas's idle handler gives them
// (GLToolbar::update_items_state()) brought up to date first: until that handler runs they keep the
// state of the last idle event, so an item an `object_select` just enabled would still read disabled.
// `changed` tells whether a state changed, which the canvas has yet to draw.
const std::vector<GLToolbarItem*>& toolbar_items(GLToolbar& toolbar, bool* changed = nullptr);

// Gives every item of the menu tree `menu` belongs to the state a person opening it from `frame` sees: its
// wxEVT_UPDATE_UI handlers run with the frame as their source, as the frame does when a menu of its menu bar
// opens and wxWindow::PopupMenu() does for a menu shown from it (Windows' top bar). Until then an item keeps
// the state of the last time a person opened its menu.
void update_menu_ui(wxMenu& menu, wxWindow& frame);
// Whether a person can pick `item`: it, each submenu entry leading to it and, in a menu bar, its menu's title
// are enabled.
bool menu_item_reachable(const wxMenuItem& item);
// Picks a main-window menu item as a person opening its menu from `frame` does: refused with ToolFailure when
// it would show disabled; a check item toggles, then the command goes through the menu to the frame. `path`
// names the item in the reply and errors.
nlohmann::json run_menu_item(wxMenuItem& item, wxWindow& frame, const std::string& path);

}}} // namespace Slic3r::GUI::Mcp
