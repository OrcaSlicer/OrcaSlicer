#include "slic3r/GUI/CAD/DesignPrintCheck.hpp"

#include "libslic3r/AABBMesh.hpp"
#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/PrintCheck.hpp"
#include "libslic3r/Point.hpp"
#include "slic3r/GUI/CAD/DesignOverlayDraw.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/ImGuiWrapper.hpp"

#include <imgui/imgui.h>

#include <Standard_Failure.hxx>

#include <algorithm>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r { namespace GUI {

using namespace OverlayDraw;

DesignPrintNotesOverlay::DesignPrintNotesOverlay()  = default;
DesignPrintNotesOverlay::~DesignPrintNotesOverlay() = default;

void DesignPrintNotesOverlay::show(const std::vector<PrintCheck::Note>& notes, const TriangleMesh& mesh, const Transform3d& placement)
{
    m_placement = placement;
    m_entries.clear();
    for (const PrintCheck::Note& n : notes) {
        Entry e{n, int(m_entries.size()) + 1};
        e.open = m_muted.count(n.kind) == 0;
        if (const Mark* mark = find_mark(n)) {
            e.open     = e.open && mark->open;
            e.resolved = mark->resolved;
        }
        m_entries.push_back(std::move(e));
    }
    m_mesh  = mesh;
    m_aabb  = m_mesh.empty() ? nullptr : std::make_unique<AABBMesh>(m_mesh);
    m_focus = -1;
    m_shown = true;
}

void DesignPrintNotesOverlay::hide()
{
    m_entries.clear();
    m_marks.clear();
    m_muted.clear();
    m_aabb.reset();
    m_mesh    = TriangleMesh();
    m_shown   = false;
    m_hovered = false;
}

// A note is the same one after a rerun if it is of the same kind and pinned at the same point of the body, wherever
// the body is now; one without a place, if it says the same.
const DesignPrintNotesOverlay::Mark* DesignPrintNotesOverlay::find_mark(const PrintCheck::Note& n) const
{
    const Transform3d back = m_placement.inverse();
    for (const Mark& mark : m_marks)
        if (mark.kind == n.kind && mark.at.has_value() == n.at.has_value() &&
            (n.at ? (back * *n.at - *mark.at).norm() < 0.05 : mark.text == n.text))
            return &mark;
    return nullptr;
}

void DesignPrintNotesOverlay::remember(const Entry& e)
{
    if (const Mark* found = find_mark(e.note)) {
        Mark& mark    = m_marks[size_t(found - m_marks.data())];
        mark.open     = e.open;
        mark.resolved = e.resolved;
        return;
    }
    std::optional<Vec3d> at;
    if (e.note.at) at = m_placement.inverse() * *e.note.at;
    m_marks.push_back({e.note.kind, e.note.text, at, e.open, e.resolved});
}

void DesignPrintNotesOverlay::dismiss(int i)
{
    m_entries[size_t(i)].open = false;
    remember(m_entries[size_t(i)]);
}

void DesignPrintNotesOverlay::dismiss_kind(int i)
{
    const std::string kind = m_entries[size_t(i)].note.kind;
    m_muted.insert(kind);
    for (Entry& e : m_entries)
        if (e.note.kind == kind) e.open = false;
}

void DesignPrintNotesOverlay::set_resolved(int i, bool resolved)
{
    m_entries[size_t(i)].resolved = resolved;
    remember(m_entries[size_t(i)]);
}

void DesignPrintNotesOverlay::render(ImGuiWrapper& imgui, const Camera& camera)
{
    m_hovered = false;
    if (!m_shown) return;
    const Projector proj(camera);
    ImDrawList*     dl = ImGui::GetBackgroundDrawList();
    const float     em = imgui.get_style_scaling();
    Style           st{};
    st.em       = em;
    st.thin     = std::max(1.f, 1.1f * em);
    st.text     = ImGui::GetColorU32(ImGuiCol_Text);
    ImVec4 bg   = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
    bg.w        = 0.92f;
    st.chip     = ImGui::ColorConvertFloat4ToU32(bg);
    st.chip_hot = st.chip;
    st.edge     = IM_COL32(128, 128, 128, 160);
    const auto colour = [](const Entry& n, int alpha) {
        return n.resolved ? IM_COL32(150, 150, 150, alpha) : n.note.warning ? IM_COL32(245, 166, 35, alpha) : IM_COL32(74, 144, 226, alpha);
    };
    const auto badge = [em](ImDrawList* list, ImVec2 c, ImU32 col, int number) {
        const std::string text = std::to_string(number);
        list->AddCircleFilled(c, 10.f * em, col);
        list->AddText(c - ImGui::CalcTextSize(text.c_str()) * 0.5f, IM_COL32(20, 20, 20, 255), text.c_str());
    };

    // The note's menu, on its pin or its row (whichever item was drawn last).
    const auto menu = [this, &st, em](int i) {
        // Its own background and padding: a pin's window has neither.
        ImGui::PushStyleColor(ImGuiCol_PopupBg, st.chip | IM_COL32_A_MASK);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.f * em, 6.f * em));
        const bool open = ImGui::BeginPopupContextItem("##notemenu");
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        if (!open) return;
        m_hovered = true;
        const Entry& e = m_entries[size_t(i)];
        if (e.note.face >= 0 && add_wall_pattern && ImGui::MenuItem(_u8L("Add wall pattern").c_str())) add_wall_pattern(e.note.face);
        if (e.note.at && ImGui::MenuItem(_u8L("Focus pin").c_str())) m_focus = i;
        if (ImGui::MenuItem((e.resolved ? _u8L("Reopen") : _u8L("Resolve")).c_str())) set_resolved(i, !e.resolved);
        if (ImGui::MenuItem(_u8L("Dismiss").c_str())) dismiss(i);
        if (ImGui::MenuItem(_u8L("Copy text").c_str())) ImGui::SetClipboardText(e.note.text.c_str());
        ImGui::Separator();
        if (ImGui::MenuItem(_u8L("Dismiss all of this kind").c_str())) dismiss_kind(i);
        ImGui::EndPopup();
    };

    std::vector<Rect> taken;
    for (int i = 0; i < int(m_entries.size()); ++i) {
        const Entry&            e = m_entries[size_t(i)];
        const PrintCheck::Note& n = e.note;
        if (!e.open) continue;
        // The tint is drawn even where the pin is hidden: an overhang faces away from a view from above, and that is
        // exactly where the problem is. It is not depth tested; a face turned away is drawn fainter.
        if (!e.resolved)
            for (int t : n.tris) {
                if (t < 0 || t >= int(m_mesh.its.indices.size())) continue;
                const auto& f = m_mesh.its.indices[size_t(t)];
                const Vec3d a = m_mesh.its.vertices[size_t(f[0])].cast<double>();
                const Vec3d b = m_mesh.its.vertices[size_t(f[1])].cast<double>();
                const Vec3d c = m_mesh.its.vertices[size_t(f[2])].cast<double>();
                ImVec2 pa, pb, pc;
                if (!proj(a, pa) || !proj(b, pb) || !proj(c, pc)) continue;
                const bool toward = (b - a).cross(c - a).dot(proj.eye - a) > 0.0;
                dl->AddTriangleFilled(pa, pb, pc, IM_COL32(235, 60, 60, toward ? 77 : 40));
            }
        ImVec2 p;
        if (!n.at || !proj(*n.at, p)) continue;
        // Behind the body: facing away from the eye, or something of the body in between.
        bool hidden = !n.normal.isZero() && n.normal.dot(proj.eye - *n.at) <= 0.0;
        if (!hidden && m_aabb && !n.normal.isZero()) {
            const Vec3d from = *n.at + n.normal * 0.05;
            const auto  hit  = m_aabb->query_ray_hit(from, (proj.eye - from).normalized());
            hidden = hit.is_hit() && hit.distance() > 0.01 && hit.distance() < (proj.eye - from).norm() - 1e-4;
        }
        const ImU32 col = colour(e, hidden ? 100 : 255);
        ImVec2      lo, hi, at_badge;
        if (hidden) {   // the dot and its number only
            at_badge = p + ImVec2(16.f * em, -16.f * em);
            lo       = ImVec2(p.x - 6.f * em, at_badge.y - 11.f * em);
            hi       = ImVec2(at_badge.x + 11.f * em, p.y + 6.f * em);
        } else {
            const std::string label = n.text.size() > 56 ? n.text.substr(0, n.text.rfind(' ', 53)) + "..." : n.text;
            const float       w     = ImGui::CalcTextSize(label.c_str()).x;
            const Rect        r     = place_text(dl, label, p + ImVec2(40.f * em + w * 0.5f, -30.f * em), taken, st, false);
            at_badge                = ImVec2(r.lo.x - 8.f * em, (r.lo.y + r.hi.y) * 0.5f);
            lo                      = ImVec2(std::min(at_badge.x - 11.f * em, p.x - 6.f * em), std::min(r.lo.y, p.y - 6.f * em));
            hi                      = ImVec2(r.hi.x, std::max(r.hi.y, p.y + 6.f * em));
            dl->AddLine(p, at_badge, col, st.thin * 1.5f);
        }
        dl->AddCircleFilled(p, 4.f * em, IM_COL32(255, 255, 255, hidden ? 120 : 255));
        dl->AddCircle(p, 4.f * em, col, 0, 1.6f * em);
        badge(dl, at_badge, col, e.number);
        if (m_focus == i) {
            dl->AddCircle(p, 12.f * em, IM_COL32(255, 255, 255, 210), 0, 2.f * em);
            dl->AddCircle(p, 15.f * em, col, 0, 1.4f * em);
        }
        // One hit area for the dot, the number and the label.
        ImGui::SetNextWindowPos(lo, ImGuiCond_Always);
        ImGui::SetNextWindowSize(hi - lo, ImGuiCond_Always);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.f, 0.f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
        if (ImGui::Begin(("##printnote" + std::to_string(i)).c_str(), nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings |
                             ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoBringToFrontOnFocus)) {
            ImGui::InvisibleButton("##hit", hi - lo);
            if (ImGui::IsItemHovered()) {
                m_hovered = true;
                ImGui::SetTooltip("%s\n%s", n.text.c_str(), _u8L("Click to dismiss, right-click for more.").c_str());
            }
            if (!hidden && ImGui::IsItemClicked(ImGuiMouseButton_Left)) dismiss(i);
            menu(i);
        }
        ImGui::End();
        ImGui::PopStyleVar(2);
    }

    // The list, bottom-right: the top is the ribbon and the right edge the view cube.
    const auto& vp     = proj.vp;
    const float width  = std::min(460.f * em, float(vp[2]) * 0.6f);
    const float height = float(vp[3]) * 0.45f;
    bool        keep   = true;
    ImGui::SetNextWindowPos(ImVec2(float(vp[0] + vp[2]) - 12.f * em, float(vp[1] + vp[3]) - 48.f * em), ImGuiCond_Always, ImVec2(1.f, 1.f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.f), ImVec2(width, height));
    if (ImGui::Begin("##printcheck", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted(_u8L("Print check").c_str());
        ImGui::SameLine(width - 40.f * em);
        if (ImGui::SmallButton("X")) keep = false;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", _u8L("Close the print check").c_str());
        ImGui::Separator();
        if (m_entries.empty())
            ImGui::TextUnformatted(_u8L("Nothing to fix as the part lies on the bed.").c_str());
        for (int i = 0; i < int(m_entries.size()); ++i) {
            const Entry& e = m_entries[size_t(i)];
            if (!e.open) continue;
            ImGui::PushID(i);
            const ImVec2 r0 = ImGui::GetCursorScreenPos();
            badge(ImGui::GetWindowDrawList(), r0 + ImVec2(10.f * em, ImGui::GetTextLineHeight() * 0.5f), colour(e, 255), e.number);
            ImGui::Dummy(ImVec2(22.f * em, ImGui::GetTextLineHeight()));
            ImGui::SameLine();
            ImGui::BeginGroup();   // the whole text is one item: a click focuses the pin, a right-click opens the menu
            ImGui::PushTextWrapPos(width - 24.f * em);
            if (e.resolved) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextUnformatted(e.note.text.c_str());
            if (e.resolved) ImGui::PopStyleColor();
            ImGui::PopTextWrapPos();
            ImGui::EndGroup();
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) m_focus = i;
            menu(i);
            if (e.note.face >= 0 && add_wall_pattern) {
                ImGui::Dummy(ImVec2(22.f * em, 0.f));
                ImGui::SameLine();
                if (ImGui::SmallButton(_u8L("Add wall pattern").c_str())) add_wall_pattern(e.note.face);
            }
            ImGui::PopID();
        }
        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)) m_hovered = true;
    }
    ImGui::End();
    if (!keep && closed) closed();
}

namespace {

size_t meshes_hash(const std::vector<TriangleMesh>& meshes)
{
    size_t h = meshes.size();
    for (const TriangleMesh& m : meshes)
        for (const stl_vertex& v : m.its.vertices)
            for (int i = 0; i < 3; ++i)
                h = h * 1000003u ^ std::hash<float>{}(v[i]);
    return h;
}

} // namespace

DesignPrintCheck::DesignPrintCheck(DesignPrintNotesOverlay& overlay, Owner owner) : m_overlay(overlay), m_owner(std::move(owner))
{
    m_overlay.closed = [this] { close(); };
}

DesignPrintCheck::Key DesignPrintCheck::key(const CadDocument& doc, int body)
{
    const CadFeature::BodyId id    = doc.body_id(body);
    const bool               known = id.src >= 0 && id.src < int(doc.features.size());
    return {known ? doc.features[size_t(id.src)].uid : 0, id.ord};
}

int DesignPrintCheck::find(const Bodies& bodies) const
{
    for (int b = 0; b < int(bodies.doc.bodies.size()) && b < int(bodies.meshes.size()); ++b)
        if (key(bodies.doc, b) == *m_key)
            return b < int(bodies.visible.size()) && !bodies.visible[size_t(b)] ? -1 : b;
    return -1;
}

int DesignPrintCheck::body() const { return m_key ? find(m_owner.bodies()) : -1; }

bool DesignPrintCheck::show(int body)
{
    const Bodies bodies = m_owner.bodies();
    if (body < 0 || body >= int(bodies.doc.bodies.size()) || body >= int(bodies.meshes.size()))
        return false;
    m_overlay.hide();   // another body, or asked again: every note shows
    m_key = key(bodies.doc, body);
    run();
    return m_key.has_value();
}

void DesignPrintCheck::close()
{
    m_key.reset();
    m_index = -1;
    m_overlay.hide();
    m_owner.repaint();
}

void DesignPrintCheck::run()
{
    const Bodies bodies = m_owner.bodies();
    const int    b      = find(bodies);
    if (b < 0) {   // the body went, or was hidden
        close();
        return;
    }
    m_index = b;
    m_hash  = meshes_hash(bodies.meshes);
    const Transform3d placement = b < int(bodies.placements.size()) ? bodies.placements[size_t(b)] : Transform3d::Identity();
    std::vector<PrintCheck::Note> notes;
    try {
        notes = PrintCheck::notes(bodies.doc, b, bodies.meshes[size_t(b)], placement, m_owner.options());
    } catch (const Standard_Failure&) {
        close();
        m_owner.report(Report::Error, _L("This body could not be checked"));
        return;
    }
    m_overlay.show(notes, bodies.meshes[size_t(b)], placement);
    m_owner.repaint();
    if (notes.empty()) {
        m_owner.report(Report::Ok, _L("Print check: nothing to fix as the part lies on the bed"));
        return;
    }
    int warnings = 0, suggestions = 0;
    for (const DesignPrintNotesOverlay::Entry& e : m_overlay.entries())
        if (e.open && !e.resolved) ++(e.note.warning ? warnings : suggestions);
    m_owner.report(warnings > 0 ? Report::Warning : Report::Info,
                   wxString::Format(_L("Print check: warnings %d, suggestions %d"), warnings, suggestions));
}

void DesignPrintCheck::follow()
{
    if (!m_key || m_pending) return;
    const Bodies bodies = m_owner.bodies();
    if (find(bodies) == m_index && meshes_hash(bodies.meshes) == m_hash) return;
    m_pending = true;
    m_owner.later([this] {
        m_pending = false;
        if (m_key) run();
    });
}

} } // namespace Slic3r::GUI
