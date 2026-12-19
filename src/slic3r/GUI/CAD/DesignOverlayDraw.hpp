#ifndef slic3r_GUI_DesignOverlayDraw_hpp_
#define slic3r_GUI_DesignOverlayDraw_hpp_

// What the Design tab's ImGui overlays (dimensions, print check) draw with.

#include "libslic3r/Point.hpp"
#include "slic3r/GUI/Camera.hpp"

#include <Eigen/Core>
#include <imgui/imgui.h>

#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace Slic3r { namespace GUI { namespace OverlayDraw {

// World to canvas pixels, refusing a point behind the eye (it would come back mirrored).
struct Projector {
    Eigen::Matrix4d     to_clip;
    std::array<int, 4>  vp;
    Vec3d               eye;

    explicit Projector(const Camera& cam)
        : to_clip(cam.get_projection_matrix().matrix() * cam.get_view_matrix().matrix()), vp(cam.get_viewport()), eye(cam.get_position()) {}

    bool operator()(const Vec3d& w, ImVec2& out) const
    {
        const Eigen::Vector4d clip = to_clip * w.homogeneous();
        if (clip.w() <= 1e-9) return false;
        const Vec3d ndc = clip.head<3>() / clip.w();
        out = ImVec2(float(vp[0] + (ndc.x() * 0.5 + 0.5) * vp[2]), float(vp[1] + (1.0 - (ndc.y() * 0.5 + 0.5)) * vp[3]));
        return true;
    }
};

inline ImVec2 operator+(ImVec2 a, ImVec2 b) { return ImVec2(a.x + b.x, a.y + b.y); }
inline ImVec2 operator-(ImVec2 a, ImVec2 b) { return ImVec2(a.x - b.x, a.y - b.y); }
inline ImVec2 operator*(ImVec2 a, float k) { return ImVec2(a.x * k, a.y * k); }
inline float  len(ImVec2 a) { return std::sqrt(a.x * a.x + a.y * a.y); }
inline ImVec2 unit(ImVec2 a) { const float l = len(a); return l > 1e-6f ? a * (1.f / l) : ImVec2(1.f, 0.f); }
inline ImVec2 perp(ImVec2 a) { return ImVec2(-a.y, a.x); }

struct Style {
    ImU32 line, text, chip, chip_hot, edge;
    float em, thin;
};

struct Rect { ImVec2 lo, hi; };
inline bool overlaps(const Rect& a, const Rect& b) { return a.lo.x < b.hi.x && b.lo.x < a.hi.x && a.lo.y < b.hi.y && b.lo.y < a.hi.y; }

// The number, set in a break of the line, nudged down until it clears the numbers already placed. Returns the box it took.
inline Rect place_text(ImDrawList* dl, const std::string& text, ImVec2 at, std::vector<Rect>& taken, const Style& s, bool hot, bool dim_chip = true)
{
    const ImVec2 ts  = ImGui::CalcTextSize(text.c_str());
    const ImVec2 pad(5.f * s.em, 2.f * s.em);
    Rect r{at - ts * 0.5f - pad, at + ts * 0.5f + pad};
    for (int tries = 0; tries < 8; ++tries) {
        bool clash = false;
        for (const Rect& o : taken) if (overlaps(r, o)) { clash = true; break; }
        if (!clash) break;
        const float dy = (r.hi.y - r.lo.y) + 2.f * s.em;
        r.lo.y += dy;
        r.hi.y += dy;
    }
    taken.push_back(r);
    dl->AddRectFilled(r.lo, r.hi, hot ? s.chip_hot : s.chip, 3.f * s.em);
    if (dim_chip) dl->AddRect(r.lo, r.hi, s.edge, 3.f * s.em, ImDrawCornerFlags_All, s.thin);
    dl->AddText(r.lo + pad, s.text, text.c_str());
    return r;
}

}}} // namespace Slic3r::GUI::OverlayDraw

#endif
