// Hackish wrapper around the Clipper2 library to compile it with the Z support, in a namespace of its own.
// Enable the Z coordinate support.
#define USINGZ
#define Clipper2Lib Clipper2Lib_Z

// and let it compile
#include "clipper.engine.cpp"
#include "clipper.offset.cpp"
#include "clipper.rectclip.cpp"
