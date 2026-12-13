#pragma once

#include <functional>
#include <memory>
#include <vector>

#include "libslic3r/CAD/PrintCheck.hpp"
#include "libslic3r/CAD/Quotes.hpp"
#include "libslic3r/TriangleMesh.hpp"

namespace Slic3r {

class AABBMesh;

namespace GUI {

struct Camera;
class ImGuiWrapper;

// The dimensions of the body in the viewport, drawn the way a drawing office draws them: thin extension lines, a dimension line
// with filled arrowheads and the number set in a break of it, a diameter with its leader, a radius pointing at its arc. It owns
// no document state: the owner hands it the quotes to draw, and a click on one that has a driving feature only EMITS it.
class DesignQuoteOverlay
{
public:
    std::function<const std::vector<Quotes::Quote>&()> quotes;   // what to draw this frame
    std::function<void(int feature)>                   edit;     // a quote with a driving feature was clicked

    void render(ImGuiWrapper& imgui, const Camera& camera, float scale);
    bool hovered() const { return m_hovered; }

private:
    bool m_hovered{false};
};

// What the print check says about one body, drawn on it: a numbered pin where a note applies, the faces concerned
// tinted, and the list of notes in the bottom-right corner. A click on a pin dismisses its note; a right-click on a pin
// or a row opens the note's menu. View state only: nothing here changes the design.
class DesignPrintNotesOverlay
{
public:
    DesignPrintNotesOverlay();
    ~DesignPrintNotesOverlay();

    // `mesh` is the checked body as shown: the frame the notes are in.
    void show(const std::vector<PrintCheck::Note>& notes, const TriangleMesh& mesh);
    void hide();
    bool hovered() const { return m_hovered; }
    std::function<void()> closed;   // the list's close button

    void render(ImGuiWrapper& imgui, const Camera& camera);

private:
    struct Entry
    {
        PrintCheck::Note note;
        int              number{0};
        bool             open{true};       // false once dismissed
        bool             resolved{false};  // listed, grey, no tint
    };
    std::vector<Entry>        m_notes;
    TriangleMesh              m_mesh;
    std::unique_ptr<AABBMesh> m_aabb;   // hides the pins behind the body
    int                       m_focus{-1};
    bool                      m_shown{false};
    bool                      m_hovered{false};
};

} // namespace GUI
} // namespace Slic3r
