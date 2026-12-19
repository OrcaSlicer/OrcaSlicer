#pragma once

#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "ChromaStack.hpp"
#include "Point.hpp"

namespace Slic3r {

// A picture frame described the way the frame designer builds one: a plate shape out of a short list,
// how far its corners are rounded, a moulding out of another short list, and the few things a real
// moulding varies by (which side is high, a flat lip at the outer edge, a small step beside the
// picture).
//
// It is a recipe, not the geometry. What the sweep consumes is the closed outline and the
// cross-section polyline that chroma_frame_design_outline() and chroma_frame_design_profile() resolve
// it into, both in the normalized units a frame definition file uses (see ChromaFrameDef in the GUI's
// ChromaLibraries.hpp). A frame file keeps the recipe beside the resolved geometry, so a frame can be
// opened in the designer again; the geometry is what the plate reads, so a frame prints the same
// whatever later becomes of the recipe.
struct ChromaFrameDesign
{
    // The plate's shape. Rectangle and Oval follow the picture's own proportions and are written to a
    // frame file as the outline keywords the mesh builder already knows; every other shape is a loop of
    // its own proportions, set by `aspect`. Custom is a loop handed in from elsewhere (a frame drawn
    // before the designer existed) and kept as it is.
    //
    // Saved by name, never by value, so the order is free to change.
    enum class Outline { Rectangle, Oval, Circle, Arch, PointedArch, Octagon, Hexagon, Heart, Custom };

    // The cross-section, drawn rising from the plate's outer edge towards the picture with the drop to
    // the picture's surface at the end; `flip` mirrors it so the high side is at the outer edge.
    // Custom is a section handed in from elsewhere, kept as it is.
    enum class Section { Flat, Bevel, Cove, QuarterRound, Ogee, Step, Bead, Scoop, Custom };

    Outline outline = Outline::Rectangle;
    // The corner radius, as a fraction of the shape's shorter side, in [0, CHROMA_FRAME_CORNER_MAX].
    // Only straight-edged corners are rounded: an arch's point and a heart's notch are the shape.
    float corner = 0.f;
    // Width over height for the shapes that keep their own proportions; ignored by Rectangle and Oval.
    float aspect = 1.f;

    Section section = Section::Bevel;
    // The section's one shape setting in [0, 1]: a bevel's height at its low end, how deep a cove or a
    // scoop is, how full a quarter round is, where an ogee turns. Ignored by Flat, Step and Bead.
    float curve = 0.f;
    // How many steps or beads, in [1, CHROMA_FRAME_COUNT_MAX]. Ignored by the other sections.
    int  count = 1;
    bool flip  = false;
    // A flat at the outer edge and a ledge beside the picture, as fractions of the frame's width.
    float lip        = 0.f;
    float inner_step = 0.f;

    // The loop and the section for Outline::Custom and Section::Custom, in normalized units.
    std::vector<Vec2f> custom_outline;
    std::vector<Vec2f> custom_profile;
};

inline constexpr float CHROMA_FRAME_CORNER_MAX     = 0.5f;
inline constexpr float CHROMA_FRAME_ASPECT_MIN     = 0.5f;
inline constexpr float CHROMA_FRAME_ASPECT_MAX     = 2.f;
inline constexpr int   CHROMA_FRAME_COUNT_MAX      = 4;
inline constexpr float CHROMA_FRAME_LIP_MAX        = 0.6f;
inline constexpr float CHROMA_FRAME_INNER_STEP_MAX = 0.4f;

// Whether the outline is a loop of its own (true) or one of the keyword shapes that follow the
// picture's proportions (Rectangle, Oval).
bool chroma_frame_design_has_loop(const ChromaFrameDesign &design);

// The plate's outline as a closed counter-clockwise loop, centred on the origin and reaching 1 in its
// longer direction. Empty for the keyword shapes.
//
// Every loop is star-shaped about the origin, because the sweep's rings are this loop scaled about its
// centre and a ring that is not star-shaped would cross the next one in.
std::vector<Vec2f> chroma_frame_design_outline(const ChromaFrameDesign &design);

// The cross-section as (inset, height) samples in [0, 1]: inset 0 at the plate's edge, the insets
// never decreasing, the last sample (1, 0) on the picture's surface. Exactly what a frame file's
// "profile" has to be.
std::vector<Vec2f> chroma_frame_design_profile(const ChromaFrameDesign &design);

// The `curve` a section starts from when it is chosen, the value it looks most like itself at.
float chroma_frame_section_default_curve(ChromaFrameDesign::Section section);

// The nearest of the parametric profiles, for a frame file's "legacy_profile".
ChromaFrame::Profile chroma_frame_design_legacy_profile(const ChromaFrameDesign &design);

// The recipe as a frame file's "design" object, and back. Reading is lenient about numbers (missing or
// out of range is defaulted or clamped) and strict about names: an outline or a section this version
// does not know returns false, so a newer file is refused rather than drawn as something else. The
// custom loop and section are not part of the object; they are the file's own outline and profile.
void chroma_frame_design_to_json(const ChromaFrameDesign &design, nlohmann::json &out);
bool chroma_frame_design_from_json(const nlohmann::json &in, ChromaFrameDesign &design);

} // namespace Slic3r
