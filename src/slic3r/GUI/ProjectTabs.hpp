#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>
#include "libslic3r/ProjectSliceQueue.hpp"
#include <wx/string.h>

class wxWindow;

namespace Slic3r::GUI {
class MainFrame;
class Plater;

// Owns document lifetimes. Shared mode pages stay on MainFrame; each document
// retains its workspace and settings controls so switching never reloads a file.
// It presents the open projects to the cross-project slice queue.
class ProjectTabs : private Slic3r::ProjectSliceQueue::Port
{
public:
    explicit ProjectTabs(MainFrame& frame);
    ~ProjectTabs() override;
    wxWindow* window() const;
    bool creating() const { return m_creating; }
    bool changing() const { return m_creating || m_switching; }
    bool new_project();
    bool open_project(const wxString& filename, const wxString& origin = "-");
    bool open_gcode(const wxString& filename);
    bool activate(std::size_t index);
    bool activate(Plater* owner);
    bool close(std::size_t index);
    bool close_active() { return close(m_active); }
    bool confirm_quit();
    bool save_all();
    void next(int direction);
    void refresh();
    void shutdown();
    bool path_available(const wxString& path, const Plater* owner) const;
    bool confirm_save(const wxString& path, const Plater* owner) const;
    void saved(Plater* owner);
    std::vector<Plater*> workspaces() const;
    // Runs now for the active project. A hidden project runs it after it is next
    // activated, so its preset bundle and settings controls are not driven while hidden.
    void run_when_active(Plater* owner, std::function<void()> task);
    void queue_slice(Plater* owner);
    void cancel_slice(Plater* owner);
    bool can_start_slice(const Plater* owner) const;
    bool restore_session();
    bool checkpoint(Plater* owner, bool force = false);
    bool checkpoint_async(Plater* owner);
    bool prepare_recreation();

private:
    struct Workspace;
    struct UI;
    MainFrame& m_frame;
    std::unique_ptr<UI> m_ui;
    std::vector<std::unique_ptr<Workspace>> m_workspaces;
    std::size_t m_active {0};
    unsigned int m_untitled {1};
    bool m_creating {false};
    bool m_switching {false};
    bool m_shutdown {false};
    bool m_recreating {false};
    Slic3r::ProjectSliceQueue m_slice_queue;
    std::uint64_t project_id(const Plater* owner) const;
    bool batch_running(std::uint64_t project) const override;
    bool worker_running(std::uint64_t except) const override;
    void continue_batch(std::uint64_t project) override;
    void write_session(bool clean = false);
    void project_menu(Plater* owner);
    void project_list();
    void layout_tabs();
    void move(Plater* owner, int direction);
    void dispose(Workspace& workspace);
    void discard_failed_open(std::size_t previous);
    void capture(Workspace& workspace);
    void bind(Workspace& workspace);
    void attach_pages();
    bool confirm_close(Workspace& workspace);
    Workspace* create();
};
}
