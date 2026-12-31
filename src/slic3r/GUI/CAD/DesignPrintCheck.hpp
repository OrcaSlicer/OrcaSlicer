#ifndef slic3r_GUI_DesignPrintCheck_hpp_
#define slic3r_GUI_DesignPrintCheck_hpp_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <wx/string.h>

#include "libslic3r/CAD/PrintCheck.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/TriangleMesh.hpp"

namespace Slic3r {

class AABBMesh;
class CadDocument;

namespace GUI {

struct Camera;
class ImGuiWrapper;

// What the print check says about one body, drawn on it: a numbered pin where a note applies, the faces concerned
// tinted, and the list of notes in the bottom-right corner. A click on a pin dismisses its note; a right-click on a pin
// or a row opens the note's menu. View state only: nothing here changes the design. What the user dismissed or resolved
// stays so through the reruns, until hide().
class DesignPrintNotesOverlay
{
public:
    struct Entry
    {
        PrintCheck::Note note;
        int              number{0};
        bool             open{true};       // false once dismissed
        bool             resolved{false};  // listed, grey, no tint
    };

    DesignPrintNotesOverlay();
    ~DesignPrintNotesOverlay();

    // `mesh` is the checked body as shown, the frame the notes are in; `placement` is what put it there.
    void show(const std::vector<PrintCheck::Note>& notes, const TriangleMesh& mesh, const Transform3d& placement = Transform3d::Identity());
    void hide();
    bool hovered() const { return m_hovered; }
    std::function<void()> closed;   // the list's close button
    std::function<void(int)> add_wall_pattern;   // a note's face takes a wall pattern

    const std::vector<Entry>& entries() const { return m_entries; }
    void dismiss(int i);
    void dismiss_kind(int i);   // every note of entry i's kind, those of later reruns too
    void set_resolved(int i, bool resolved);

    void render(ImGuiWrapper& imgui, const Camera& camera);

private:
    struct Mark   // the user's word on one note
    {
        std::string          kind, text;
        std::optional<Vec3d> at;   // in the body's frame, before its placement
        bool                 open, resolved;
    };
    const Mark* find_mark(const PrintCheck::Note& n) const;
    void        remember(const Entry& e);

    std::vector<Entry>        m_entries;
    std::vector<Mark>         m_marks;
    std::set<std::string>     m_muted;   // kinds dismissed as a whole
    Transform3d               m_placement{Transform3d::Identity()};
    TriangleMesh              m_mesh;
    std::unique_ptr<AABBMesh> m_aabb;    // hides the pins behind the body
    int                       m_focus{-1};
    bool                      m_shown{false};
    bool                      m_hovered{false};
};

// The print check held open on one body: it runs it, shows it on the overlay, runs it again when the bodies change and
// closes when that body is deleted or hidden. The body is held by identity, so a delete or an undo that renumbers the
// bodies leaves the check on the same one.
class DesignPrintCheck
{
public:
    enum class Report { Ok, Info, Warning, Error };
    // The bodies as the panel shows them.
    struct Bodies
    {
        const CadDocument&               doc;
        const std::vector<TriangleMesh>& meshes;       // one per body, placed
        const std::vector<Transform3d>&  placements;
        const std::vector<bool>&         visible;
    };
    struct Owner
    {
        std::function<Bodies()>                             bodies;
        std::function<PrintCheck::Options()>                options;   // from the presets in force
        std::function<void(Report, const wxString&)>        report;    // the status line
        std::function<void()>                               repaint;
        std::function<void(std::function<void()>)>          later;     // on the next turn of the event loop
    };

    DesignPrintCheck(DesignPrintNotesOverlay& overlay, Owner owner);

    // Open the check on body `body`; false where there is no such body on show.
    bool show(int body);
    void close();
    // The bodies were fed to the view again: rerun if they changed. Deferred, so that a burst of refreshes (a drag)
    // checks once, after the edit has written its own status line.
    void follow();
    // The index the checked body has now; -1: the check is closed.
    int  body() const;

private:
    using Key = std::pair<uint64_t, int>;   // the uid of the feature that made the body, and which of its bodies
    static Key key(const CadDocument& doc, int body);
    int        find(const Bodies& bodies) const;   // the checked body, if it is there and on show, else -1
    void       run();

    DesignPrintNotesOverlay& m_overlay;
    Owner                    m_owner;
    std::optional<Key>       m_key;          // none: closed
    int                      m_index{-1};    // where it was at the last run
    size_t                   m_hash{0};      // of the meshes the last run read
    bool                     m_pending{false};
};

} // namespace GUI
} // namespace Slic3r

#endif
