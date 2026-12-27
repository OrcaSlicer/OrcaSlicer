// Hackish wrapper around the Clipper2 library to compile it with the Z support, in a namespace of its own.

#ifndef clipper2_z_hpp
#ifdef CLIPPER_H
#error "You should include clipper2_z.hpp before clipper.h"
#endif

#define clipper2_z_hpp

// Enable the Z coordinate support.
#define USINGZ
#define Clipper2Lib Clipper2Lib_Z

#include "clipper.h"

#undef CLIPPER_H
#undef Clipper2Lib
#undef USINGZ
#endif // clipper2_z_hpp
