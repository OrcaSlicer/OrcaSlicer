#include "ChromaFrameDesign.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <math.h>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "ChromaStack.hpp"
#include "Point.hpp"

namespace Slic3r {

namespace {

constexpr float PI = float(M_PI);

// How many segments a rounded corner is drawn with, and the height of the ledge an inner step leaves
// beside the picture, as a fraction of the rise.
constexpr int   FILLET_STEPS = 8;
constexpr float INNER_LEDGE  = 0.35f;

// One point of an outline under construction. `sharp` marks a corner between two straight edges, the
// only kind the rounding touches: a corner where an arc meets something is the shape's own (an arch's
// point, a heart's notch), and its neighbours are too close together to round it by any visible amount.
struct OutlinePoint
{
    Vec2f p;
    bool  sharp = false;
};

// Samples of an elliptical arc from angle a0 to a1, the first one left out when `skip_first`, so arcs
// and edges can be chained without doubling the point where they meet.
void add_arc(std::vector<OutlinePoint> &out, const Vec2f &centre, float rx, float ry, float a0, float a1, int steps,
             bool skip_first)
{
    for (int i = skip_first ? 1 : 0; i <= steps; ++i) {
        const float a = a0 + (a1 - a0) * float(i) / float(steps);
        out.push_back({ centre + Vec2f(rx * std::cos(a), ry * std::sin(a)), false });
    }
}

// The loop with every sharp corner replaced by an arc of radius `r`, or as large an arc as the two
// edges beside it leave room for: each side gives a corner at most a little under half its length, so
// two rounded corners on one edge never meet and never cross.
std::vector<Vec2f> round_corners(const std::vector<OutlinePoint> &in, float r)
{
    std::vector<Vec2f> out;
    const size_t       n = in.size();
    out.reserve(n + 4 * FILLET_STEPS);
    for (size_t i = 0; i < n; ++i) {
        const Vec2f &p = in[i].p;
        Vec2f        u = in[(i + n - 1) % n].p - p;
        Vec2f        v = in[(i + 1) % n].p - p;
        const float  lu = u.norm(), lv = v.norm();
        if (!in[i].sharp || r <= 0.f || lu < 1e-6f || lv < 1e-6f) {
            out.push_back(p);
            continue;
        }
        u /= lu;
        v /= lv;
        const float theta = std::acos(std::clamp(u.dot(v), -1.f, 1.f)); // the angle between the two edges
        if (theta > PI - 1e-3f || theta < 1e-3f) {
            out.push_back(p); // straight through, or a cusp: nothing to round
            continue;
        }
        const float tan_half = std::tan(0.5f * theta);
        const float d        = std::min(r / tan_half, 0.45f * std::min(lu, lv)); // tangent length
        const float radius   = d * tan_half;
        const Vec2f centre   = p + (u + v).normalized() * (radius / std::sin(0.5f * theta));
        const Vec2f t1 = p + u * d, t2 = p + v * d;
        const float a1 = std::atan2(t1.y() - centre.y(), t1.x() - centre.x());
        float       da = std::atan2(t2.y() - centre.y(), t2.x() - centre.x()) - a1;
        // The short way round, which is the way the corner turns.
        if (da > PI)
            da -= 2.f * PI;
        else if (da < -PI)
            da += 2.f * PI;
        for (int k = 0; k <= FILLET_STEPS; ++k) {
            const float a = a1 + da * float(k) / float(FILLET_STEPS);
            out.emplace_back(centre + radius * Vec2f(std::cos(a), std::sin(a)));
        }
    }
    return out;
}

// The shape before rounding, `aspect` already applied, so a corner is rounded in the proportions it
// is seen in rather than stretched afterwards.
std::vector<OutlinePoint> base_outline(ChromaFrameDesign::Outline shape, float a)
{
    using Outline = ChromaFrameDesign::Outline;
    std::vector<OutlinePoint> out;
    switch (shape) {
    case Outline::Circle: add_arc(out, Vec2f::Zero(), a, 1.f, 0.f, 2.f * PI * 71.f / 72.f, 71, false); break;
    case Outline::Arch: {
        // Straight sides under a half-ellipse no taller than it is wide, so a narrow arch is a tall
        // window and a wide one a low segmental arch.
        const float rise   = std::min(a, 1.f);
        const float spring = 1.f - rise;
        out.push_back({ Vec2f(-a, -1.f), true });
        out.push_back({ Vec2f(a, -1.f), true });
        add_arc(out, Vec2f(0.f, spring), a, rise, 0.f, PI, 32, false);
        break;
    }
    case Outline::PointedArch: {
        // An equilateral (Gothic) arch: each side's arc is centred on the other side's springing
        // point, with a radius of the full span. Flattened when it would be taller than the window
        // leaves room for.
        const float height = std::min(std::sqrt(3.f) * a, 1.2f);
        const float sy     = height / (std::sqrt(3.f) * a);
        const float spring = 1.f - height;
        out.push_back({ Vec2f(-a, -1.f), true });
        out.push_back({ Vec2f(a, -1.f), true });
        add_arc(out, Vec2f(-a, spring), 2.f * a, 2.f * a * sy, 0.f, PI / 3.f, 16, false);
        add_arc(out, Vec2f(a, spring), 2.f * a, 2.f * a * sy, 2.f * PI / 3.f, PI, 16, true);
        break;
    }
    case Outline::Octagon: {
        // Regular when the aspect is 1: the cut is what leaves eight equal sides in a square.
        const float c = (2.f - std::sqrt(2.f)) * std::min(a, 1.f);
        for (const Vec2f &p : { Vec2f(-a + c, -1.f), Vec2f(a - c, -1.f), Vec2f(a, -1.f + c), Vec2f(a, 1.f - c),
                                Vec2f(a - c, 1.f), Vec2f(-a + c, 1.f), Vec2f(-a, 1.f - c), Vec2f(-a, -1.f + c) })
            out.push_back({ p, true });
        break;
    }
    case Outline::Hexagon: {
        // Pointed at the sides, flat at the top and the bottom, regular when the aspect is 1.
        const float h = 0.5f * std::sqrt(3.f);
        for (const Vec2f &p : { Vec2f(a, 0.f), Vec2f(0.5f * a, h), Vec2f(-0.5f * a, h), Vec2f(-a, 0.f),
                                Vec2f(-0.5f * a, -h), Vec2f(0.5f * a, -h) })
            out.push_back({ p, true });
        break;
    }
    case Outline::Heart: {
        // Two round lobes and the two lines tangent to them from the point at the bottom: the point
        // can be rounded like any corner between straight edges, the notch is the lobes meeting.
        const float r = 0.55f;
        const Vec2f lobe(0.45f, 0.35f), tip(0.f, -1.f);
        const Vec2f to_lobe = lobe - tip;
        const float dist    = to_lobe.norm();
        const float dir     = std::atan2(to_lobe.y(), to_lobe.x()) - std::asin(r / dist);
        const Vec2f touch   = tip + std::sqrt(dist * dist - r * r) * Vec2f(std::cos(dir), std::sin(dir));
        const float a0      = std::atan2(touch.y() - lobe.y(), touch.x() - lobe.x());
        const float notch   = std::atan2(std::sqrt(r * r - lobe.x() * lobe.x()), -lobe.x());
        std::vector<OutlinePoint> heart;
        heart.push_back({ tip, true });
        add_arc(heart, lobe, r, r, a0, notch, 28, false);
        add_arc(heart, Vec2f(-lobe.x(), lobe.y()), r, r, PI - notch, PI - a0, 28, true);
        for (OutlinePoint &p : heart)
            p.p.x() *= a;
        out = std::move(heart);
        break;
    }
    case Outline::Rectangle:
    case Outline::Oval:
    case Outline::Custom: break;
    }
    return out;
}

double twice_area(const std::vector<Vec2f> &loop)
{
    double area = 0.;
    for (size_t i = 0; i < loop.size(); ++i) {
        const Vec2f &p = loop[i], &q = loop[(i + 1) % loop.size()];
        area += double(p.x()) * double(q.y()) - double(q.x()) * double(p.y());
    }
    return area;
}

// The section's own curve, (t, height) with t running from the outer edge to the picture, before the
// flip, the lip and the inner step are applied.
std::vector<Vec2f> section_curve(const ChromaFrameDesign &design)
{
    using Section = ChromaFrameDesign::Section;
    const float        curve = std::clamp(design.curve, 0.f, 1.f);
    const int          count = std::clamp(design.count, 1, CHROMA_FRAME_COUNT_MAX);
    std::vector<Vec2f> out;
    const auto sample = [&out](int steps, auto &&height) {
        for (int i = 0; i <= steps; ++i) {
            const float t = float(i) / float(steps);
            out.emplace_back(t, height(t));
        }
    };
    switch (design.section) {
    case Section::Flat: out = { Vec2f(0.f, 1.f), Vec2f(1.f, 1.f) }; break;
    case Section::Bevel: out = { Vec2f(0.f, 0.9f * curve), Vec2f(1.f, 1.f) }; break;
    case Section::Cove: {
        // A superellipse quarter, hollow: exponent 1 is the bevel, 2 a true quarter circle, 4 deep.
        const float p = 1.f + 3.f * curve;
        sample(16, [p](float t) { return 1.f - std::pow(std::max(0.f, 1.f - std::pow(t, p)), 1.f / p); });
        break;
    }
    case Section::QuarterRound: {
        const float p = 1.f + 3.f * curve;
        sample(16, [p](float t) { return std::pow(std::max(0.f, 1.f - std::pow(1.f - t, p)), 1.f / p); });
        break;
    }
    case Section::Ogee: {
        // Cyma recta: hollow out of the outer edge, round into the picture, turning at `m`.
        const float m = 0.3f + 0.4f * curve;
        sample(24, [m](float t) {
            if (t < m) {
                const float u = t / m;
                return 0.5f * (1.f - std::sqrt(std::max(0.f, 1.f - u * u)));
            }
            const float u = 1.f - (t - m) / (1.f - m);
            return 0.5f + 0.5f * std::sqrt(std::max(0.f, 1.f - u * u));
        });
        break;
    }
    case Section::Step: {
        // `count` risers between count + 1 treads of equal width.
        const float tread = 1.f / float(count + 1);
        for (int k = 0; k <= count; ++k) {
            const float h = float(k) / float(count);
            out.emplace_back(float(k) * tread, h);
            out.emplace_back(float(k + 1) * tread, h);
        }
        break;
    }
    case Section::Bead: {
        // Half rounds side by side on a low band: a bead, or a rope when there are several.
        constexpr float band = 0.3f;
        for (int j = 0; j < count; ++j)
            for (int i = j == 0 ? 0 : 1; i <= 12; ++i) {
                const float u = float(i) / 12.f, w = 2.f * u - 1.f;
                out.emplace_back((float(j) + u) / float(count), band + (1.f - band) * std::sqrt(std::max(0.f, 1.f - w * w)));
            }
        break;
    }
    case Section::Scoop: {
        // A hollow between two high edges.
        const float depth = 0.3f + 0.7f * curve;
        sample(16, [depth](float t) {
            const float w = 2.f * t - 1.f;
            return 1.f - depth * std::sqrt(std::max(0.f, 1.f - w * w));
        });
        break;
    }
    case Section::Custom: out = design.custom_profile; break;
    }
    if (out.size() < 2)
        out = { Vec2f(0.f, 0.f), Vec2f(1.f, 1.f) };
    return out;
}

const char *outline_name(ChromaFrameDesign::Outline outline)
{
    using Outline = ChromaFrameDesign::Outline;
    switch (outline) {
    case Outline::Rectangle: return "rectangle";
    case Outline::Oval: return "oval";
    case Outline::Circle: return "circle";
    case Outline::Arch: return "arch";
    case Outline::PointedArch: return "pointed_arch";
    case Outline::Octagon: return "octagon";
    case Outline::Hexagon: return "hexagon";
    case Outline::Heart: return "heart";
    case Outline::Custom: return "custom";
    }
    return "rectangle";
}

const char *section_name(ChromaFrameDesign::Section section)
{
    using Section = ChromaFrameDesign::Section;
    switch (section) {
    case Section::Flat: return "flat";
    case Section::Bevel: return "bevel";
    case Section::Cove: return "cove";
    case Section::QuarterRound: return "quarter_round";
    case Section::Ogee: return "ogee";
    case Section::Step: return "step";
    case Section::Bead: return "bead";
    case Section::Scoop: return "scoop";
    case Section::Custom: return "custom";
    }
    return "flat";
}

float read_number(const nlohmann::json &in, const char *key, float fallback, float lo, float hi)
{
    const auto it = in.find(key);
    if (it == in.end() || !it->is_number())
        return fallback;
    const float value = it->get<float>();
    return std::isfinite(value) ? std::clamp(value, lo, hi) : fallback;
}

} // namespace

bool chroma_frame_design_has_loop(const ChromaFrameDesign &design)
{
    return design.outline != ChromaFrameDesign::Outline::Rectangle && design.outline != ChromaFrameDesign::Outline::Oval;
}

std::vector<Vec2f> chroma_frame_design_outline(const ChromaFrameDesign &design)
{
    if (!chroma_frame_design_has_loop(design))
        return {};

    std::vector<Vec2f> loop;
    if (design.outline == ChromaFrameDesign::Outline::Custom)
        loop = design.custom_outline;
    else {
        const float                     aspect = std::clamp(std::isfinite(design.aspect) ? design.aspect : 1.f,
                                                            CHROMA_FRAME_ASPECT_MIN, CHROMA_FRAME_ASPECT_MAX);
        const std::vector<OutlinePoint> shape  = base_outline(design.outline, aspect);
        Vec2f                           lo = shape.front().p, hi = shape.front().p;
        for (const OutlinePoint &p : shape) {
            lo = lo.cwiseMin(p.p);
            hi = hi.cwiseMax(p.p);
        }
        const float shorter = std::min(hi.x() - lo.x(), hi.y() - lo.y());
        const float corner  = std::clamp(std::isfinite(design.corner) ? design.corner : 0.f, 0.f, CHROMA_FRAME_CORNER_MAX);
        loop                = round_corners(shape, corner * shorter);
    }
    if (loop.size() < 3)
        return {};

    // Centred on the origin and reaching 1 in the longer direction, which is what a frame file's loop
    // is; counter-clockwise, which is what the mesh builder winds its faces from.
    Vec2f lo = loop.front(), hi = loop.front();
    for (const Vec2f &p : loop) {
        lo = lo.cwiseMin(p);
        hi = hi.cwiseMax(p);
    }
    const Vec2f centre = 0.5f * (lo + hi);
    const float half   = 0.5f * std::max(hi.x() - lo.x(), hi.y() - lo.y());
    if (!(half > 1e-6f))
        return {};
    std::vector<Vec2f> out;
    out.reserve(loop.size());
    for (const Vec2f &p : loop) {
        const Vec2f q = (p - centre) / half;
        // No point on top of the one before it: two rings sharing a vertex are a degenerate face.
        if (out.empty() || (q - out.back()).norm() > 1e-5f)
            out.push_back(q);
    }
    while (out.size() > 3 && (out.front() - out.back()).norm() <= 1e-5f)
        out.pop_back();
    if (twice_area(out) < 0.)
        std::reverse(out.begin(), out.end());
    return out;
}

std::vector<Vec2f> chroma_frame_design_profile(const ChromaFrameDesign &design)
{
    std::vector<Vec2f> curve = section_curve(design);
    if (design.flip) {
        std::reverse(curve.begin(), curve.end());
        for (Vec2f &p : curve)
            p.x() = 1.f - p.x();
    }

    float lip   = std::clamp(std::isfinite(design.lip) ? design.lip : 0.f, 0.f, CHROMA_FRAME_LIP_MAX);
    float inner = std::clamp(std::isfinite(design.inner_step) ? design.inner_step : 0.f, 0.f,
                             CHROMA_FRAME_INNER_STEP_MAX);
    // The moulding keeps at least a fifth of the width, or there is nothing left to see of it.
    if (lip + inner > 0.8f) {
        const float k = 0.8f / (lip + inner);
        lip *= k;
        inner *= k;
    }
    const float span = 1.f - lip - inner;

    std::vector<Vec2f> raw;
    raw.reserve(curve.size() + 5);
    if (lip > 0.f)
        raw.emplace_back(0.f, curve.front().y());
    for (const Vec2f &p : curve)
        raw.emplace_back(lip + p.x() * span, p.y());
    if (inner > 0.f) {
        raw.emplace_back(1.f - inner, INNER_LEDGE);
        raw.emplace_back(1.f, INNER_LEDGE);
    }
    raw.emplace_back(1.f, 0.f);

    // What a frame file has to hold: inside [0, 1], the insets never going back, starting at the edge
    // and ending on the picture's surface, and no sample on top of the one before it.
    std::vector<Vec2f> out;
    out.reserve(raw.size());
    float reached = 0.f;
    for (const Vec2f &p : raw) {
        reached = std::clamp(std::max(reached, p.x()), 0.f, 1.f);
        const Vec2f q(reached, std::clamp(p.y(), 0.f, 1.f));
        if (out.empty() || (q - out.back()).norm() > 1e-5f)
            out.push_back(q);
    }
    out.front().x() = 0.f;
    if (out.size() < 2)
        out.emplace_back(1.f, 0.f);
    out.back() = Vec2f(1.f, 0.f);
    return out;
}

float chroma_frame_section_default_curve(ChromaFrameDesign::Section section)
{
    using Section = ChromaFrameDesign::Section;
    switch (section) {
    case Section::Cove:
    case Section::QuarterRound: return 1.f / 3.f; // a true quarter circle
    case Section::Ogee: return 0.5f;
    case Section::Scoop: return 0.6f;
    default: return 0.f;
    }
}

ChromaFrame::Profile chroma_frame_design_legacy_profile(const ChromaFrameDesign &design)
{
    using Section = ChromaFrameDesign::Section;
    switch (design.section) {
    case Section::Flat: return ChromaFrame::Profile::Flat;
    case Section::Cove:
    case Section::Scoop: return ChromaFrame::Profile::Cove;
    case Section::QuarterRound:
    case Section::Bead: return ChromaFrame::Profile::Round;
    case Section::Ogee: return ChromaFrame::Profile::Ogee;
    case Section::Step: return design.count >= 2 ? ChromaFrame::Profile::Step2 : ChromaFrame::Profile::Step;
    default: return ChromaFrame::Profile::Bevel;
    }
}

void chroma_frame_design_to_json(const ChromaFrameDesign &design, nlohmann::json &out)
{
    out               = nlohmann::json::object();
    out["outline"]    = outline_name(design.outline);
    out["corner"]     = design.corner;
    out["aspect"]     = design.aspect;
    out["section"]    = section_name(design.section);
    out["curve"]      = design.curve;
    out["count"]      = design.count;
    out["flip"]       = design.flip;
    out["lip"]        = design.lip;
    out["inner_step"] = design.inner_step;
}

bool chroma_frame_design_from_json(const nlohmann::json &in, ChromaFrameDesign &design)
{
    if (!in.is_object())
        return false;
    using Outline = ChromaFrameDesign::Outline;
    using Section = ChromaFrameDesign::Section;
    ChromaFrameDesign out;

    if (const auto it = in.find("outline"); it != in.end()) {
        bool known = false;
        for (Outline o : { Outline::Rectangle, Outline::Oval, Outline::Circle, Outline::Arch, Outline::PointedArch,
                           Outline::Octagon, Outline::Hexagon, Outline::Heart, Outline::Custom })
            if (it->is_string() && it->get<std::string>() == outline_name(o)) {
                out.outline = o;
                known       = true;
            }
        if (!known)
            return false;
    }
    if (const auto it = in.find("section"); it != in.end()) {
        bool known = false;
        for (Section s : { Section::Flat, Section::Bevel, Section::Cove, Section::QuarterRound, Section::Ogee,
                           Section::Step, Section::Bead, Section::Scoop, Section::Custom })
            if (it->is_string() && it->get<std::string>() == section_name(s)) {
                out.section = s;
                known       = true;
            }
        if (!known)
            return false;
    }

    out.corner     = read_number(in, "corner", 0.f, 0.f, CHROMA_FRAME_CORNER_MAX);
    out.aspect     = read_number(in, "aspect", 1.f, CHROMA_FRAME_ASPECT_MIN, CHROMA_FRAME_ASPECT_MAX);
    out.curve      = read_number(in, "curve", chroma_frame_section_default_curve(out.section), 0.f, 1.f);
    out.count      = int(std::lround(read_number(in, "count", 1.f, 1.f, float(CHROMA_FRAME_COUNT_MAX))));
    out.lip        = read_number(in, "lip", 0.f, 0.f, CHROMA_FRAME_LIP_MAX);
    out.inner_step = read_number(in, "inner_step", 0.f, 0.f, CHROMA_FRAME_INNER_STEP_MAX);
    if (const auto it = in.find("flip"); it != in.end() && it->is_boolean())
        out.flip = it->get<bool>();

    design = std::move(out);
    return true;
}

} // namespace Slic3r
