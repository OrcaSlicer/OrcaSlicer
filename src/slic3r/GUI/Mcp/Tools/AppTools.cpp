// The place The app: app_state, app_wait and app_log, what an agent reads before and after acting; undo and redo;
// job_cancel; the app's commands made from the Help menu's items; and preferences_get and preferences_set, the
// app's preferences as the Preferences dialog shows them, read from and written through the table of
// GUI/Operations/PreferenceOps.hpp, which the dialog builds its rows from too.

#include "slic3r/GUI/Mcp/AutomationRuntime.hpp"
#include "slic3r/GUI/Mcp/JobRegistry.hpp"
#include "slic3r/GUI/Mcp/McpCore.hpp"
#include "slic3r/GUI/Mcp/McpEndpoint.hpp"
#include "slic3r/GUI/Mcp/McpPaths.hpp"
#include "slic3r/GUI/Mcp/McpRecorder.hpp"
#include "slic3r/GUI/Mcp/McpTargets.hpp"
#include "slic3r/GUI/Mcp/McpTools.hpp"
#include "slic3r/GUI/Mcp/ModalTracker.hpp"
#include "slic3r/GUI/Mcp/PythonScriptsDialog.hpp"
#include "slic3r/GUI/Mcp/ScreenCapture.hpp"
#include "slic3r/GUI/Mcp/UiInspector.hpp"
#include "slic3r/GUI/Mcp/WindowControl.hpp"
#include "slic3r/GUI/3DScene.hpp"
#include "slic3r/GUI/ActionRegistry.hpp"
#include "slic3r/GUI/CommandCatalog.hpp"
#include "slic3r/GUI/CommandTypes.hpp"
#include "slic3r/GUI/GCodeViewer.hpp"
#include "slic3r/GUI/Gizmos/GLGizmosManager.hpp"
#include "slic3r/GUI/GLCanvas3D.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GUI_ObjectList.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/Jobs/Worker.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/NativeCommandMenuItems.hpp"
#include "slic3r/GUI/NativeCommands.hpp"
#include "slic3r/GUI/Notebook.hpp"
#include "slic3r/GUI/NotificationManager.hpp"
#include "slic3r/GUI/ObjectDataViewModel.hpp"
#include "slic3r/GUI/Operations/Outcome.hpp"
#include "slic3r/GUI/Operations/PreferenceOps.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/PrintHostDialogs.hpp"
#include "slic3r/GUI/Selection.hpp"
#include "slic3r/plugin/PythonInterpreter.hpp"
#include "slic3r/Utils/bambu_networking.hpp"
#include "slic3r/Utils/CloudProvider.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "slic3r/Utils/UndoRedo.hpp"

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r_version.h"

#include <wx/defs.h>
#include <wx/display.h>
#include <wx/gdicmn.h>
#include <wx/glcanvas.h>
#include <wx/string.h>

#include <boost/filesystem/path.hpp>
#include <boost/nowide/convert.hpp>
#include <boost/nowide/fstream.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <deque>
#include <functional>
#include <initializer_list>
#include <istream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef SLIC3R_CAD
#include "slic3r/GUI/Mcp/McpToolsDesign.hpp"
#endif

#if defined(__WXGTK__)
#include "slic3r/GUI/LinuxDisplayBackend.hpp"
#endif

namespace Slic3r { namespace GUI { namespace Mcp {

using nlohmann::json;

namespace {

const char* platform_name()
{
#if defined(_WIN32)
    return "windows";
#elif defined(__APPLE__)
    return "macos";
#else
    return "linux";
#endif
}

const char* display_backend()
{
#if defined(_WIN32)
    return "win32";
#elif defined(__APPLE__)
    return "cocoa";
#elif defined(__WXGTK__)
    switch (get_linux_display_backend()) {
    case LinuxDisplayBackend::X11: return "x11";
    case LinuxDisplayBackend::Wayland: return "wayland";
    default: return "unknown";
    }
#else
    return "unknown";
#endif
}

const char* mode_name(ConfigOptionMode mode)
{
    switch (mode) {
    case comSimple: return "simple";
    case comAdvanced: return "advanced";
    case comExpert: return "expert";
    case comDevelop: return "develop";
    default: return "simple";
    }
}

// The app as an agent sees it. UI thread.
json app_state(AutomationRuntime& runtime)
{
    // A session that never opened the MCP endpoint has none.
    const McpEndpoint* endpoint = wxGetApp().mcp_endpoint();
    json state{{"version", SLIC3R_VERSION},
               {"platform", platform_name()},
               {"display_backend", display_backend()},
               {"ready", runtime.ready()},
               {"dialogs", runtime.modals().snapshot()},
               {"closed_menus", runtime.inspector().closed_menus()},
               {"auto_answer_rules", runtime.modals().rules_json()},
               {"mcp", endpoint != nullptr ? endpoint->describe() : json{{"serving", false}}},
               {"python",
                {{"available", PythonInterpreter::instance().is_initialized()},
                 {"scripts_unrestricted", python_scripts_unrestricted(*wxGetApp().app_config)}}},
               {"jobs", runtime.jobs().list()}};
    if (json recording = runtime.recorder().state(); !recording.is_null())
        state["recording"] = std::move(recording);
    // Each display's work area, where window_set can place a window.
    json displays = json::array();
    for (unsigned i = 0; i < wxDisplay::GetCount(); ++i) {
        const wxDisplay display(i);
        json            area = display_area(i);
        area["scale"]        = display.GetScaleFactor();
        area["primary"]      = display.IsPrimary();
        displays.push_back(std::move(area));
    }
    state["displays"] = std::move(displays);
    // Whether a person is signed in to the Orca cloud and to Bambu Lab's, and the Bambu network plug-in as the app found
    // it: installed (the setting that has the app load it), loaded, its version and why it did not load.
    GUI_App& app = wxGetApp();
    state["account"] = {{"signed_in", app.is_user_login(ORCA_CLOUD_PROVIDER)}, {"bambu_signed_in", app.is_user_login(BBL_CLOUD_PROVIDER)}};
    const bool                    loaded     = NetworkAgent::is_network_module_loaded();
    const NetworkLibraryLoadError load_error = NetworkAgent::get_load_error();
    state["network_plugin"] = {{"installed", app.app_config->get_bool("installed_networking")},
                               {"loaded", loaded},
                               {"version", loaded ? NetworkAgent::get_version() : std::string()},
                               {"error", load_error.has_error ? load_error.message : std::string()}};
    // The folder Help > Show Configuration Folder opens: the presets, the app configuration and the logs.
    state["config_folder"] = data_dir();
    MainFrame* frame  = wxGetApp().mainframe;
    Plater*    plater = wxGetApp().plater();
    if (frame == nullptr || plater == nullptr)
        return state;

    // The size and state window_list reports, and the place where the platform knows it.
    const wxSize      size        = window_size(*frame);
    const std::string frame_state = window_state(*frame);
    state["window"]               = {{"title", into_u8(frame->GetTitle())},
                                     {"size", {size.x, size.y}},
                                     {"maximized", frame_state == "maximized"},
                                     {"minimized", frame_state == "minimized"},
                                     {"shown", frame->IsShown()}};
    if (window_positions_known()) {
        const wxPoint pos            = frame->GetScreenPosition();
        state["window"]["position"] = {pos.x, pos.y};
    }
    if (Notebook* tabs = frame->m_tabpanel; tabs != nullptr && tabs->GetSelection() != wxNOT_FOUND)
        state["tab"] = into_u8(tabs->GetPageName(size_t(tabs->GetSelection())));
    // The page exists only when the CAD preference was on at startup.
#ifdef SLIC3R_CAD
    state["design_tab"] = frame->m_design_page != nullptr;
    if (json note = cad_note(NativeCommands::instance()); !note.is_null())
        state["cad_note"] = std::move(note);
#else
    state["design_tab"] = false;
#endif
    state["mode"]               = mode_name(wxGetApp().get_mode());
    state["printer_technology"] = plater->printer_technology() == ptFFF ? "FFF" : "SLA";
    state["project"]            = {{"name", into_u8(plater->get_project_name())},
                                   {"path", into_u8(plater->get_project_filename(".3mf"))},
                                   {"dirty", plater->is_project_dirty()}};

    PresetBundle& bundle = *wxGetApp().preset_bundle;
    json          filaments = json::array();
    for (const std::string& name : bundle.filament_presets)
        filaments.push_back(name);
    state["presets"] = {{"printer", bundle.printers.get_selected_preset_name()},
                        {"process", bundle.prints.get_selected_preset_name()},
                        {"filaments", std::move(filaments)}};

    PartPlateList& plates = plater->get_partplate_list();
    state["plates"]       = {{"count", plates.get_plate_count()}, {"current", plates.get_curr_plate_index()}};
    // The current plate's toolpaths, as the Preview shows them; null without any, or while the Preview
    // still holds another plate's.
    GLCanvas3D* preview = plater->get_preview_canvas3D();
    state["preview"]    = preview != nullptr && viewer_holds(preview->get_gcode_viewer(), plates.get_curr_plate()->get_slice_result()) ?
                              preview_state(preview->get_gcode_viewer()) :
                              json();
    if (!state["preview"].is_null())
        state["preview"]["plate"] = plates.get_curr_plate_index();
    // The camera of the 3D view shown, the Design view's on the Design tab, which swaps its camera into the
    // plater's while it is shown.
    if (GLCanvas3D* canvas = shown_canvas(); canvas != nullptr && canvas->get_wxglcanvas()->IsShownOnScreen())
        state["camera"] = camera_state(plater->get_camera(), canvas->get_scale());
    state["view"] = view_state(*plater);
    json frames = json::object();
    for (GLCanvas3D* c : ui_canvases()) {
        const GLCanvas3D::FrameCounts& n = c->frame_counts();
        frames[canvas_name(c)] = {{"presented", n.presented}, {"scene", n.scene},       {"reused", n.reused},
                                  {"unchanged", n.unchanged}, {"pending", c->has_frame_pending()}};
    }
    state["frames"] = std::move(frames);
    // The open gizmo, on the canvas shown first.
    state["gizmo"] = nullptr;
    std::vector<GLCanvas3D*> canvases = live_canvases();
    std::stable_partition(canvases.begin(), canvases.end(), [&](GLCanvas3D* c) { return c == plater->get_current_canvas3D(); });
    for (GLCanvas3D* c : canvases)
        if (const auto type = c->get_gizmos_manager().get_current_type(); type != GLGizmosManager::Undefined) {
            state["gizmo"] = {{"name", gizmo_name(type)}, {"canvas", canvas_name(c)}};
            break;
        }
    state["objects"]      = plater->model().objects.size();
    state["slicing"]      = plater->is_slicing_any();
    // The selection object_select acts on: the assemble view's while it is shown, else Prepare's.
    GLCanvas3D* assemble = plater->get_assmeble_canvas3D();
    GLCanvas3D* scene    = assemble != nullptr && plater->get_current_canvas3D() == assemble ? assemble : plater->get_view3D_canvas3D();
    state["selection"]   = scene != nullptr ? selection_state(*scene) : json();
    // The session's print host uploads, as the upload queue lists them; `id` is its ID column.
    json uploads = json::array();
    if (const PrintHostQueueDialog* queue = frame->printhost_queue_dlg())
        for (size_t row = 0; row < queue->job_count(); ++row) {
            const PrintHostQueueDialog::JobInfo job = queue->job_info(row);
            json upload{{"id", row + 1}, {"state", job.state}, {"progress", job.progress}, {"host", job.host}, {"filename", job.filename}};
            if (!job.error.empty())
                upload["error"] = job.error;
            uploads.push_back(std::move(upload));
        }
    state["uploads"] = std::move(uploads);

    json notes = json::array();
    for (const NotificationSummary& n : plater->get_notification_manager()->summaries())
        notes.push_back({{"type", n.type}, {"level", n.level}, {"text", n.text}});
    state["notifications"] = std::move(notes);
    return state;
}

// Whether `condition` holds now. UI thread.
bool condition_holds(AutomationRuntime& runtime, const std::string& condition, const std::set<std::string>& own_jobs)
{
    if (condition == "ready")
        return runtime.ready();
    if (condition == "dialog")
        return runtime.modals().any_open();
    if (condition == "no_dialog")
        return !runtime.modals().any_open();
    if (condition == "idle") {
        if (runtime.modals().any_open() || runtime.jobs().any_running_except(own_jobs))
            return false;
        Plater* plater = wxGetApp().plater();
        if (plater == nullptr)
            return true;
        if (plater->is_slicing_any() || !plater->get_ui_job_worker().is_idle())
            return false;
        // Gizmos working in the background (Simplify's calculation, a texture preview).
        const auto canvases = live_canvases();
        return std::none_of(canvases.begin(), canvases.end(), [](GLCanvas3D* c) { return c->get_gizmos_manager().is_busy(); });
    }
    throw ToolFailure("Unknown condition " + condition);
}

} // namespace

std::vector<std::string> log_tail(std::istream& in, const std::string& min_level, std::size_t lines)
{
    // The log file sink starts an entry with its level, "[error]\t" (set_log_path_and_level(), utils.cpp); a line
    // without one continues the message of the entry above it.
    static const std::vector<std::string> levels{"trace", "debug", "info", "warning", "error", "fatal"};
    const auto level_of = [](const std::string& line) {
        for (std::size_t i = 0; i < levels.size(); ++i)
            if (const std::string field = "[" + levels[i] + "]\t"; line.compare(0, field.size(), field) == 0)
                return int(i);
        return -1;
    };
    const int min = int(std::find(levels.begin(), levels.end(), min_level) - levels.begin());
    // The newest entries kept, each its first line and those that continue it, as many as fit in `lines`.
    std::deque<std::vector<std::string>> entries;
    std::size_t                          held = 0;
    // Lines before the file's first entry, which continue an entry of an earlier file, have no level to filter by.
    bool        keeping = min == 0;
    std::string line;
    while (std::getline(in, line)) {
        if (const int level = level_of(line); level >= 0) {
            keeping = level >= min;
            if (keeping)
                entries.emplace_back();
        } else if (keeping && entries.empty()) {
            entries.emplace_back();
        }
        if (!keeping)
            continue;
        entries.back().push_back(std::move(line));
        ++held;
        while (held > lines && entries.size() > 1) {
            held -= entries.front().size();
            entries.pop_front();
        }
    }
    // An entry longer than `lines` gives its first lines.
    std::vector<std::string> out;
    for (std::vector<std::string>& entry : entries)
        for (std::string& kept : entry)
            if (out.size() < lines)
                out.push_back(std::move(kept));
    return out;
}

namespace {

const char* kind_name(Ops::PreferenceKind kind)
{
    switch (kind) {
    case Ops::PreferenceKind::Checkbox: return "checkbox";
    case Ops::PreferenceKind::Choice: return "choice";
    case Ops::PreferenceKind::Number: return "number";
    case Ops::PreferenceKind::Text: return "text";
    }
    return "text";
}

// A bound of a number's range, whole where the row takes whole numbers.
json bound(const Ops::Preference& p, double value)
{
    if (p.decimals == 0)
        return std::int64_t(value);
    return value;
}

// What a call learns of `p`'s refusal to be written: its reason, in English.
std::string refused_reason(const Ops::Preference& p)
{
    return Ops::Refusal{Ops::RefusalKind::Precondition, "preference_refused", p.refused, {p.key}}.english();
}

// preferences_get's item for `p`: its row, and the value the dialog shows: `shown` where the dialog shows a value of its
// own (Ops::shown_texts()), else the stored one, else the fallback.
json preference_item(const AppConfig& config, const Ops::Preference& p, const std::map<std::string, std::string>& shown)
{
    std::string       stored;
    const bool        is_stored = config.get("app", p.key, stored);
    const auto        own       = shown.find(p.key);
    const std::string text      = own != shown.end() ? own->second : is_stored ? stored : p.fallback;
    json item{{"key", p.key},     {"tab", p.tab},  {"section", p.section},
              {"label", p.label}, {"kind", kind_name(p.kind)},
              {"value", Ops::preference_value(p, text)}};
    if (!p.choices.empty()) {
        json choices = json::array();
        for (const auto& [value, label] : p.choices)
            choices.push_back({{"value", value}, {"label", label}});
        item["choices"] = std::move(choices);
    }
    if (p.min)
        item["min"] = bound(p, *p.min);
    if (p.max)
        item["max"] = bound(p, *p.max);
    if (!is_stored)
        item["stored"] = false;
    if (p.restart_needed)
        item["restart_needed"] = true;
    if (p.refused != nullptr)
        item["refused"] = refused_reason(p);
    return item;
}

// What preferences_set replies when the operation refuses: the names the refusal carries under the key that says what
// they are, and where a refused preference changes instead.
ToolFailure preferences_refused(const Ops::Refusal& refusal, const std::vector<Ops::Preference>& table)
{
    const std::string code = refusal.code;
    if (code == "not_a_preference")
        return refused(refusal, "preferences_get lists the Preferences dialog's preferences.", "similar");
    if (code == "no_such_choice")
        return refused(refusal, "", "choices");
    if (code == "out_of_range")
        return refused(refusal, "", "range");
    if (code == "preference_refused" && !refusal.args.empty())
        if (const Ops::Preference* p = Ops::find_preference(table, refusal.args.front()))
            return refused(refusal, "It changes in the Preferences dialog: window_open {\"window\": \"preferences\", \"tab\": \"" + p->tab +
                                        "\", \"key\": \"" + p->key + "\"}, then widget_set_value on the control named " + p->key +
                                        " within Preferences.",
                           "keys");
    return refused(refusal);
}

// preferences_set's reply: each preference changed, with its value before and after, typed as preferences_get gives it,
// stored_before: false where `before` is the fallback, restart_needed where the value is read at the next start; and
// those already so.
json changes_json(const Ops::PreferenceChanges& changes, const std::vector<Ops::Preference>& table)
{
    json changed = json::array();
    for (const Ops::PreferenceChange& c : changes.changed) {
        const Ops::Preference& p = *Ops::find_preference(table, c.key);
        json item{{"key", c.key}, {"before", Ops::preference_value(p, c.before)}, {"after", Ops::preference_value(p, c.after)}};
        if (!c.stored_before)
            item["stored_before"] = false;
        if (p.restart_needed)
            item["restart_needed"] = true;
        changed.push_back(std::move(item));
    }
    return {{"changed", std::move(changed)}, {"unchanged", changes.unchanged}};
}

} // namespace

json preferences_settings(const AppConfig& config, const std::vector<Ops::Preference>& shown, const json& args,
                          const std::map<std::string, std::string>& shown_texts)
{
    const std::string        tab = arg_string(args, "tab");
    std::vector<std::string> asked;
    if (args.contains("keys"))
        for (const json& key : args["keys"])
            asked.push_back(key.get<std::string>());
    const auto named = [&asked](const std::string& key) { return std::find(asked.begin(), asked.end(), key) != asked.end(); };
    const auto matches = [&](const Ops::Preference& p) {
        return (tab.empty() || p.tab == tab) && (!args.contains("keys") || named(p.key));
    };

    json items = json::array(), unknown = json::array();
    for (const Ops::Preference& p : shown)
        if (matches(p))
            items.push_back(preference_item(config, p, shown_texts));
    // A named key the dialog does not show is read as the app configuration stores it.
    for (const std::string& key : asked) {
        if (Ops::find_preference(shown, key) != nullptr)
            continue;
        std::string value;
        if (config.get("app", key, value))
            items.push_back({{"key", key}, {"value", value}});
        else
            unknown.push_back(key);
    }
    json out{{"total", items.size()}, {"items", std::move(items)}};
    if (!unknown.empty()) {
        out["unknown_keys"] = std::move(unknown);
        // Some preferences are stored only once they are changed.
        out["note"] = "unknown_keys are not stored and are no preference the Preferences dialog shows now.";
    }
    return out;
}

void register_app_tools(CommandCatalog& catalog, [[maybe_unused]] bool cad)
{
    catalog.add(inspect_tool(
        "app_state", L("Get app state"),
        "Snapshot of OrcaSlicer. Call it first and whenever you are unsure what the app is doing. The app: version, platform "
        "and display backend, whether it is ready, the main window, the displays (each one's work area x, y, width and "
        "height, as `window_set` takes positions, its scale and whether it is primary), the MCP endpoint (mcp), python "
        "(available: Python runs "
        "in this build; `scripts_unrestricted`: a script's own file, network, process and thread access is not held to "
        "OrcaSlicer's folders, which only a person turns on, in Preferences > AI features > Python scripts or for one run "
        "with --unrestricted-scripts), `design_tab` "
        "(the Design tab is on, and `tool_call` runs its commands, `tool_list`'s group Design) and, when they do not run, "
        "`cad_note`, how a person turns the CAD feature on; account (`signed_in` to the Orca cloud, `bambu_signed_in` to Bambu "
        "Lab's), `network_plugin` (installed, loaded, version, error: the Bambu network plug-in as the app found it) and "
        "`config_folder` (presets, app configuration and logs). The view outside the Design tab (view: `sidebar_collapsed`, "
        "`sidebar_width`, `legend_collapsed`, `gcode_window`, projection, section, the Preview's `one_layer` mode and, for a "
        "belt printer's G-code, `belt_raw_gcode`, and the display switches labels, overhangs, outline, wireframe, gridlines, "
        "axes, navigator and `idex_toolhead`, under the names `view_set` takes them). "
        "The project: current tab and mode, printer technology, name, path and unsaved changes, "
        "selected printer/process/filament presets, plates (count, current), object count, the selection (objects, the "
        "instances `[[object, instance]]` they are selected in and, when parts rather than whole instances are selected, "
        "parts `[[object, part]]`, in the indices `object_select` takes; `wipe_tower` when a prime tower is selected; canvas is the 3D "
        "view it belongs to), slicing state, "
        "the Preview's view type, time mode, layer range (1-based, with their Z) and moves slider (moves: the top layer's last "
        "move drawn, as the slider's label shows it, and the layer's count), and the camera of the 3D view shown "
        "(camera: type, `look_at`, position, zoom, `click_px_per_mm`, elevation and azimuth, as `view_set` replies with it). "
        "The frames each 3D view has drawn since it was made (frames, by view: `presented` to the screen; `scene`, which "
        "drew the 3D scene; `reused`, which took the scene drawn last instead; `unchanged`, reused frames identical to the "
        "one on screen, so not presented; `pending`: the view is shown and has a frame asked for that it has yet to "
        "draw); reading them asks for none. What "
        "is going on: open modal "
        "dialogs, each with its title, buttons (`enabled: false` when disabled) and a message that reads it as shown: its "
        "text and its controls row by row, fields `[value]`, choices [value ▾], checkboxes `[x]` / [ ] / [-], radio and "
        "selector options (*) / ( ), list rows \"- row | cells\", secrets [******], \" (disabled)\" after a disabled "
        "control; menus closed unseen (a menu a call opened that no reply listed), `dialog_auto_answer` rules in force, "
        "notifications, print host uploads (state, progress, error), the open gizmo, running jobs and a running "
        "recording.",
        object_schema({}), [](const json&, ToolContext& ctx) {
            AutomationRuntime& runtime = ctx.runtime();
            return ToolResult::ok(ctx.run_ui([&runtime] { return app_state(runtime); }));
        }));

    NativeCommand wait = inspect_tool(
        "app_wait", L("Wait for a condition"),
        "Block until a condition holds or `timeout_s` passes (max 50). `for: \"ready\"` (startup finished), \"idle\" (no dialog, "
        "no running job, nothing slicing or arranging, no gizmo working in the background; a `script_run` run counts only "
        "through the calls it makes), \"dialog\" / \"no_dialog\", or \"job\" with a job id an earlier call returned, whose "
        "result is then the reply. On timeout the reply is `{satisfied: false}`, or for a job `{status: \"running\", job, "
        "note}`: call it again.",
        object_schema({{"for", enum_prop({"ready", "idle", "dialog", "no_dialog", "job"}, "What to wait for; default job when job "
                                                                                          "is given, else idle.")},
                       {"job", prop("string", "Job id, for \"job\".")},
                       {"timeout_s", {{"type", "number"}, {"minimum", 0}, {"maximum", 50}, {"description", "Default 30."}}}}),
        [](const json& args, ToolContext& ctx) {
            AutomationRuntime& runtime = ctx.runtime();
            const std::string what    = arg_string(args, "for", args.contains("job") ? "job" : "idle");
            const auto        timeout = std::chrono::milliseconds(int(arg_double(args, "timeout_s", 30) * 1000));
            const auto        start   = std::chrono::steady_clock::now();
            if (what == "job") {
                const std::string job = arg_string(args, "job");
                if (job.empty())
                    throw ToolFailure("job is required for \"job\"");
                require_own_job(ctx, runtime.jobs(), job, "waits for");
                if (auto r = runtime.jobs().wait(job, timeout, [&ctx] { return ctx.cancelled(); }))
                    return *r;
                return ToolResult::ok({{"status", "running"}, {"job", job}, {"note", "Still running; wait again."}});
            }
            const std::set<std::string> own = ctx.lineage();
            for (;;) {
                const bool holds = ctx.run_ui([&] { return json(condition_holds(runtime, what, own)); }).get<bool>();
                const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
                if (holds)
                    return ToolResult::ok({{"satisfied", true}, {"waited_ms", waited.count()}});
                if (waited >= timeout || ctx.cancelled())
                    return ToolResult::ok({{"satisfied", false}, {"waited_ms", waited.count()}});
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
            }
        });
    wait.journal = true; // a replay needs the same waits
    catalog.add(wait);

    catalog.add(inspect_tool(
        "app_log", L("Read the log"),
        "The last lines of OrcaSlicer's current log file, optionally only those at or above a level. An entry's level is "
        "the one its first line starts with (`[error]`); the lines of its message after the first come with it, and the "
        "reply holds whole entries.",
        object_schema({{"lines", {{"type", "integer"}, {"minimum", 1}, {"maximum", 2000},
                                  {"description", "The most lines, of the newest whole entries; an entry longer than that gives its "
                                                  "first lines. Default 50."}}},
                       {"level", enum_prop({"trace", "debug", "info", "warning", "error", "fatal"}, "Minimum level.")}}),
        [](const json& args, ToolContext&) {
            const boost::filesystem::path file = get_log_file_name();
            if (file.empty())
                throw ToolFailure("No log file is open");
            flush_logs();
            boost::nowide::ifstream in(path_to_utf8(file).c_str());
            const std::vector<std::string> tail = log_tail(in, arg_string(args, "level", "trace"),
                                                           std::size_t(arg_int(args, "lines", 50)));
            return ToolResult::ok({{"file", path_to_utf8(file)}, {"lines", json(tail)}});
        }));

    // Undo and Redo act on the shown tab's history, as the Edit menu's do; history names one for automation, which acts
    // whatever tab is shown. Each has an action of its own, in the Speed Dial's section Commands.
    const json history = object_schema(
        {{"history", enum_prop({"design", "project"}, "The history: design, the Design tab's (with the CAD feature on), or project. "
                                                      "Default: the Design tab's while it is shown, else the project's.")}});
    // A person's pick does what the Edit menu's item does, and shows nothing where it would be greyed. An automated
    // call, action_run of its action included, acts on the history MenuItems::undo_redo() picks: the Design tab's through its
    // gate, whose refusals say why, and the project's as the Edit menu's item does.
    const auto history_command = [&history](std::string key, std::string title, std::string icon, std::string description, bool redo) {
        NativeCommand command = menu_command(std::move(key), std::move(title), std::move(description), history, json(),
                                            [redo](const json& args) { return MenuItems::undo_redo(args, redo); });
        const CommandFn picked = NativeCommands::ui_command(command.key, command.title, command.group, history,
                                                            [redo](const json& args) { return MenuItems::picked_undo_redo(args, redo); })
                                     .run;
        command.run = [picked, automated = std::move(command.run)](const json& args, ToolContext& ctx) {
            return ctx.person() ? picked(args, ctx) : automated(args, ctx);
        };
        return own_action(std::move(command), L("Commands"), std::move(icon));
    };
    NativeCommand undo = history_command(
        "undo", L("Undo"), "menu_undo",
        "Take back the last change of a history, as Edit > Undo does. history design is the Design tab's: the last feature "
        "added, edited, deleted, moved, shown or hidden, or renamed, or variable changed, or in a sketch session the last "
        "drawn shape; project is the project's. Without history, the Design tab's while it is shown, else the project's. "
        "Reply: history and, for the Design tab's, result: scope (design or sketch), `undo_depth`, `redo_depth`, features, "
        "bodies and generation; entities in a sketch.",
        false);
    NativeCommand redo = history_command("redo", L("Redo"), "menu_redo",
                                         "Put back what undo took back, until the next change, as Edit > Redo does, in the history "
                                         "undo takes. Reply as undo's.",
                                         true);
#ifdef SLIC3R_CAD
    // An example calls Design commands, so only a catalog that holds them documents the Design history.
    if (cad) {
        undo.description += " In the Design history, a third undo in a row is answered with a warning (code undo_row): to change "
                            "something, use feature_edit, do not undo and build again.";
        undo.examples = json::parse(R"json([
            {"title": "Take back an extrude, its sketch with it", "calls": [
                {"tool": "solid_extrude", "args": {"width": 20, "height": 20, "distance": 5}},
                {"tool": "undo", "args": {"history": "design"}}]},
            {"title": "Take back the last shape drawn in a sketch", "calls": [
                {"tool": "sketch_create", "args": {"plane": "XY"}},
                {"tool": "sketch_draw", "args": {"type": "rectangle_2_point", "p0": [-15, -10], "p1": [15, 10]}},
                {"tool": "sketch_draw", "args": {"entities": [{"type": "circle_center", "center": [0, 0], "radius": 4}]}},
                {"tool": "undo", "args": {"history": "design"}}]}])json");
        redo.examples = json::parse(R"json([
            {"title": "Put back an extrude undo took back", "calls": [
                {"tool": "solid_extrude", "args": {"width": 20, "height": 20, "distance": 5}},
                {"tool": "undo", "args": {"history": "design"}},
                {"tool": "redo", "args": {"history": "design"}}]},
            {"title": "Put back the shape undo took off a sketch", "calls": [
                {"tool": "sketch_create", "args": {"plane": "XY"}},
                {"tool": "sketch_draw", "args": {"type": "rectangle_2_point", "p0": [-15, -10], "p1": [15, 10]}},
                {"tool": "sketch_draw", "args": {"entities": [{"type": "circle_center", "center": [0, 0], "radius": 4}]}},
                {"tool": "undo", "args": {"history": "design"}},
                {"tool": "redo", "args": {"history": "design"}}]}])json");
    }
#endif
    catalog.add(std::move(undo));
    catalog.add(std::move(redo));

    // ---- The app's commands made from the Help and Plugins menus' items ----
    using NativeCommands::action;
    NativeCommand web_page = menu_command(
        "app_open_web_page", L("Open a web page"),
        "Open one of OrcaSlicer's web pages in the default web browser, as its menu item does: wiki, the OrcaSlicer wiki; "
        "youtube, the OrcaSlicer YouTube channel; `plugin_hub`, the plugin hub's page, where a person picks a plugin to install. "
        "Nothing opens in OrcaSlicer.",
        object_schema({{"page", enum_prop({"wiki", "youtube", "plugin_hub"}, "The page.")}}, {"page"}),
        json::array({action("open_wiki", L("Open Wiki"), L("Help"), "link_wiki_img", {{"page", "wiki"}},
                            "Open the OrcaSlicer wiki in the browser."),
                     action("open_youtube", L("Open YouTube Channel"), L("Help"), "", {{"page", "youtube"}},
                            "Open the OrcaSlicer YouTube channel in the browser."),
                     action("install_plugin", L("Install Plugin"), L("Plugins"), "", {{"page", "plugin_hub"}},
                            "Open the plugin hub's page in the default web browser, where a person picks a plugin to install; "
                            "nothing opens in OrcaSlicer.")}),
        [](const json& args) { return MenuItems::open_web_page(arg_string(args, "page")); });
    // The browser it opens reaches the network.
    web_page.open_world = true;
    catalog.add(std::move(web_page));
    const std::string updates = "Check for a newer OrcaSlicer.";
    NativeCommand check_updates = menu_command("app_check_for_updates", L("Check for Updates"), updates, object_schema({}),
                                              json::array({action("help_check_updates", L("Check for Updates"), L("Help"), "refresh",
                                                                  json::object(), updates)}),
                                              [](const json&) { return MenuItems::check_for_updates(); });
    // It asks the update server.
    check_updates.open_world = true;
    catalog.add(std::move(check_updates));
    const std::string folder = "Open the configuration folder in the file manager.";
    catalog.add(menu_command("app_show_config_folder", L("Show Configuration Folder"), folder, object_schema({}),
                            json::array({action("help_open_config_folder", L("Show Configuration Folder"), L("Help"), "open_project",
                                                json::object(), folder)}),
                            [](const json&) { return MenuItems::show_config_folder(); }));
    const std::string benchmark = "Time the 3D views on a test model. It asks first (Start or Cancel), then replaces the project with "
                                  "the OrcaSliced Combo as New Project does, which may ask about unsaved changes, slices it and shows "
                                  "the results.";
    catalog.add(menu_command("app_benchmark_3d_scene", L("Benchmark 3D Scene"), benchmark, object_schema({}),
                            json::array({action("help_benchmark_3d_scene", L("Benchmark 3D Scene"), L("Help"), "", json::object(),
                                                benchmark)}),
                            [](const json&) { return MenuItems::benchmark_3d_scene(); }));

    catalog.add(inspect_tool(
        "preferences_get", L("Read preferences"),
        "Read the app's preferences as the Preferences dialog shows them. With no argument, every preference it shows, "
        "tab by tab in its order, each with key (its control is named after it), tab, section and label (the row's title, "
        "in English), kind (checkbox, choice, number or text), value (what the dialog shows: `true` or `false` for a checkbox, "
        "a number for a number field), a choice's choices (`{value, label}`; `preferences_set` takes the value), a number's "
        "min and max, `stored: false` where nothing is stored and the value is the one the dialog shows then, "
        "`restart_needed: true` for a preference read at the next start, which a write changes nothing before, and "
        "refused, the reason, for a preference `preferences_set` does not write. The MCP server's switch and port read as "
        "the dialog shows them: on while the server runs, and the port it is on, also where this session's launch "
        "arguments set them without storing them; their stored says whether a value is stored. keys and tab narrow "
        "the list together; a "
        "named key the dialog does not show is read as the app configuration stores it (`{key, value}`), and one that is "
        "neither is listed under `unknown_keys`. The app configuration also holds account and device state, which is read "
        "only by name.",
        object_schema({{"keys", array_prop({{"type", "string"}}, "Preference keys, e.g. [\"project_load_behaviour\"].")},
                       {"tab", enum_prop({"general", "files", "behaviour", "control", "graphics", "online", "developer"},
                                         "The dialog's tab, as `window_open` names it.")}}),
        [](const json& args, ToolContext& ctx) {
            return ToolResult::ok(ctx.run_ui([&] {
                ui_plater();
                return preferences_settings(*wxGetApp().app_config, Ops::shown_preferences(), args, Ops::shown_texts());
            }));
        }));

    NativeCommand write = reaching(
        {"set_preferences"},
        mutate_tool(
            "preferences_set", L("Change preferences"),
            "Change preferences as their controls in the Preferences dialog do: values `{key: value}`, a checkbox as true or "
            "false, a choice as one of its values, a number within its range, as `preferences_get` lists them, and the "
            "downloads folder (`download_path`) as the absolute path of an existing folder. All are checked first and written "
            "together, so nothing changes if one is refused; then each does what its control does in the app, in the keys' "
            "order (the preview redrawn, the sidebar's lists, the settings' mode, the theme, preset sync started or "
            "stopped, stealth mode's sign-out of the cloud accounts), and those `preferences_get` marks `restart_needed` are "
            "stored and take effect at the next start. A key whose value is already the one given is left as it is. "
            "Refused, by name and with the reason: a key the dialog does not show, and those `preferences_get` marks "
            "refused, whose control opens a dialog, restarts OrcaSlicer, signs out, or reaches outside it (the language, "
            "the login region, the network plug-in, file associations, the mixed-temperature warning, the MCP server's "
            "switch and port); those change in the dialog: `window_open {\"window\": \"preferences\", \"tab\", "
            "\"key\"}`, then `widget_set_value`. Not in the undo history. Reply: changed, [`{key, before, after}`] typed as "
            "`preferences_get` gives them, with `stored_before: false` where nothing was stored and before is the value the "
            "dialog showed, and `restart_needed: true` where `preferences_get` gives it; and unchanged, the keys already so.",
            object_schema({{"values", {{"type", "object"},
                                       {"description", "`{key: value}`, e.g. `{\"auto_arrange\": false, \"auto_calculate_flush\": "
                                                       "\"color change\"}`."}}}},
                          {"values"}),
            [](const json& args, ToolContext& ctx) {
                const json values = args.value("values", json::object());
                if (values.empty())
                    throw ToolFailure("values names no preference: give {key: value}, e.g. {\"auto_arrange\": false}");
                std::map<std::string, json> asked;
                for (const auto& [key, value] : values.items())
                    asked[key] = value;
                json result = ctx.run_ui([&]() -> json {
                    ui_plater();
                    const std::vector<Ops::Preference>            table = Ops::shown_preferences();
                    const Ops::Outcome<Ops::PreferenceChanges> done  = Ops::set_preferences(asked);
                    if (!done)
                        throw preferences_refused(done.refusal(), table);
                    return changes_json(done.value(), table);
                });
                settle(ctx);
                return ToolResult::ok(result);
            }));
    write.examples = json::parse(R"json([
        {"title": "Read the Behaviour tab's preferences and turn one off", "calls": [
            {"tool": "preferences_get", "args": {"tab": "behaviour"}},
            {"tool": "preferences_set", "args": {"values": {"auto_arrange": false}}}]},
        {"title": "Set a choice and a number", "calls": [
            {"tool": "preferences_set", "args": {"values": {"auto_calculate_flush": "color change", "opengl_fps_cap": 60}}}]}])json");
    catalog.add(std::move(write));

    catalog.add(mutate_tool(
        "app_notify", L("Show a notification"),
        "Show a notification on the 3D view with the text given, as the app shows its own, for checking what draws over or "
        "under one: info fades about 10 s after it shows, as a regular notification does; warning and error stay until "
        "closed, by the `Close` button `widget_list` lists in the notification's window. The same text again, spaces aside, "
        "moves the open notification to the end of the list instead of adding one; it keeps its level, and "
        "`app_state.notifications` its first text. Reply: shown and level, as `app_state.notifications` lists them.",
        object_schema({{"text", prop("string", "What the notification says.")},
                       {"level", enum_prop({"info", "warning", "error"}, "How it looks and whether it fades (default info).")}},
                      {"text"}),
        [](const json& args, ToolContext& ctx) {
            const std::string text  = arg_string(args, "text");
            const std::string level = args.value("level", "info");
            if (text.find_first_not_of(" \t\r\n") == std::string::npos)
                throw ToolFailure("text is empty: give what the notification says");
            const json shown = ctx.run_ui([&]() -> json {
                Plater& plater = ui_plater();
                using Level    = NotificationManager::NotificationLevel;
                const Level shown = level == "error" ? Level::ErrorNotificationLevel :
                                    level == "warning" ? Level::WarningNotificationLevel : Level::RegularNotificationLevel;
                NotificationManager& notifications = *plater.get_notification_manager();
                notifications.push_notification(NotificationType::CustomNotification, shown, text);
                if (GLCanvas3D* canvas = plater.get_current_canvas3D())
                    canvas->set_as_dirty();
                // Reads back the open notification compare_text() matches, which ignores spaces, since it keeps its own
                // level and listed text.
                const auto squeezed = [](const std::string& s) {
                    std::wstring w = boost::nowide::widen(s);
                    w.erase(std::remove_if(w.begin(), w.end(), ::iswspace), w.end());
                    return w;
                };
                const std::vector<NotificationSummary> open = notifications.summaries();
                const auto it = std::find_if(open.rbegin(), open.rend(), [&](const NotificationSummary& n) {
                    return n.type == int(NotificationType::CustomNotification) && squeezed(n.text) == squeezed(text);
                });
                return it != open.rend() ? json{{"shown", it->text}, {"level", it->level}} : json{{"shown", text}, {"level", level}};
            });
            return ToolResult::ok(shown);
        }));

    NativeCommand cancel = mutate_tool(
        "job_cancel", L("Cancel a job"),
        "Stop the running operation: a slice or G-code export, as the slicing progress's cancel button does, or a "
        "background job an MCP call started (an arrange, orient or fill bed). Its job then reports cancelled; a background "
        "job keeps other changes out until it has really stopped. With job, only that job is stopped: the running "
        "operation, an `object_fix`, a `script_run` run or a `recording_encode`. Allowed while an operation holds the project. Reply: "
        "`was_running`, and job when one was stopped.",
        object_schema({{"job", prop("string", "The operation's job to cancel, e.g. \"j12\".")}}),
        [](const json& args, ToolContext& ctx) {
            AutomationRuntime& runtime = ctx.runtime();
            const auto ops = runtime.jobs().running_operations();
            // A plugin stops only what its own calls started, so it names the job.
            if (!ctx.caller_plugin().empty() && !args.contains("job"))
                throw ToolFailure("A plugin cancels only the jobs of its own calls: give the job");
            if (args.contains("job"))
                require_own_job(ctx, runtime.jobs(), arg_string(args, "job"), "cancels");
            if (args.contains("job")) {
                const std::string job = arg_string(args, "job");
                if (std::find(ops.begin(), ops.end(), job) == ops.end()) {
                    // A call that is no operation but can be stopped: its handler watches for the stop.
                    const NativeCommand* def = NativeCommands::instance().find(runtime.jobs().running_tool(job));
                    if (def == nullptr || !def->cancellable)
                        throw ToolFailure("Job " + job + " is not a running operation", {{"running", ops}});
                    runtime.jobs().request_stop(job);
                    return ToolResult::ok({{"was_running", true}, {"job", job}});
                }
            }
            json out = ctx.run_ui([&]() -> json {
                // Only a job an MCP call started: a person's (Text typing) is theirs to stop.
                for (const std::string& op : ops)
                    if ((!args.contains("job") || op == arg_string(args, "job")) && runtime.core().cancel_worker(op))
                        return {{"was_running", true}, {"job", op}};
                Plater& plater = ui_plater();
                // A slice operation still waiting to request its slice counts: the cancel keeps it from starting.
                const bool running = plater.is_slicing_any() || !ops.empty();
                plater.cancel_slicing();
                return json{{"was_running", running}};
            });
            return ToolResult::ok(out);
        });
    cancel.allowed_during_operation = true;
    // Recovery: it must get through a dialog the operation opened and another call's nested loop.
    cancel.guard = GuardClass::Recover;
    catalog.add(cancel);
}

}}} // namespace Slic3r::GUI::Mcp
