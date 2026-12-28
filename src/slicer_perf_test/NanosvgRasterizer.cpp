// The parser is supplied by libslic3r/Format/svg.cpp. Its headless consumers
// also need the rasterizer normally compiled by the GUI's BitmapCache.cpp.
#define NANOSVGRAST_IMPLEMENTATION
#include "nanosvg/nanosvgrast.h"
