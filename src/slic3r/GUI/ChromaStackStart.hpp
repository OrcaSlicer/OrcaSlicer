#ifndef slic3r_ChromaStackStart_hpp_
#define slic3r_ChromaStackStart_hpp_

// How a ChromaStack picture is started: the toolbar's ChromaStack button and the 3D view's "Add
// ChromaStack picture". Both open the Texture tool in its ChromaStack mode, the way the Texture tool's
// own button opens it for relief: on the selected object, where the picture is painted onto a face, or,
// with nothing selected, on a plate made for a picture chosen from a file.

#include <string>

#include "libslic3r/ChromaStack.hpp"

namespace Slic3r { namespace GUI {

// What a new plate is made with. Everything here can be changed on the card afterwards.
struct ChromaStartChoices
{
    std::string picture_path; // empty for a blank plate, the picture chosen on the card
    // The plate's longer side.
    int size_mm = int(CHROMA_PLATE_DEFAULT_MM);
    enum class Frame
    {
        None,
        Automatic, // the built-in Bevel, CHROMA_START_FRAME_MM wide
        Choose,    // the frame gallery, once the plate exists
    };
    Frame          frame = Frame::Automatic;
    ChromaLighting light = ChromaLighting::FrontLit;
};

// The width of the frame Automatic puts on a new plate.
static constexpr float CHROMA_START_FRAME_MM = 5.f;

// The ChromaStack button. From the GUI thread, outside any ImGui pass.
void start_chroma_stack();

}} // namespace Slic3r::GUI

#endif // slic3r_ChromaStackStart_hpp_
