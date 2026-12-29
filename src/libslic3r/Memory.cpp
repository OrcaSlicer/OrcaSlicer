#include "Memory.hpp"

#include <oneapi/tbb/scalable_allocator.h>

#ifdef __APPLE__
    #include <malloc/malloc.h>
#endif
#if defined(__linux__) && defined(__GLIBC__)
    #include <malloc.h>
#endif

namespace Slic3r {

bool trim_process_memory()
{
    bool trimmed = false;

    if (scalable_allocation_command(TBBMALLOC_CLEAN_ALL_BUFFERS, nullptr) == TBBMALLOC_OK)
        trimmed = true;

#if defined(__linux__) && defined(__GLIBC__)
    if (malloc_trim(0) == 1)
        trimmed = true;
#endif

#ifdef __APPLE__
    malloc_zone_pressure_relief(nullptr, 0);
    trimmed = true;
#endif

    return trimmed;
}

} // namespace Slic3r
