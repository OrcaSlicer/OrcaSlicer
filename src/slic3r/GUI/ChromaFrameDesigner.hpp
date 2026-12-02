#pragma once

#include <optional>

#include <wx/window.h>

#include "ChromaLibraries.hpp"

namespace Slic3r::GUI {

// Opens the frame designer: a frame of the user's own put together from a plate shape, a moulding and
// a few things a moulding varies by, drawn on a plate at an angle and in cross-section as it changes.
//
// `start` is the frame it opens on, or nullptr for a new one; `replace` says the frame is being edited
// rather than copied, which keeps its name. Returns the frame as designed and named, or nullopt if the
// user cancelled. Saving it is the caller's, with ChromaFrameLibrary::save(): the save rescans the
// library, and the caller is the one holding a gallery to reload in the same breath.
//
// Puts a modal dialog up, so it is called from a window's event handler, never from a render pass.
std::optional<ChromaFrameDef> design_chroma_frame(wxWindow *parent, const ChromaFrameDef *start, bool replace);

} // namespace Slic3r::GUI
