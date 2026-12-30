#if defined(USE_CATCH_AMALGAMATED) || !__has_include(<catch2/catch_all.hpp>)
#include "catch_amalgamated.hpp"
#else
#include <catch2/catch_all.hpp>
#include <catch2/catch_test_macros.hpp>
#endif

#include "libslic3r/Memory.hpp"

#include <tbb/scalable_allocator.h>

#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <vector>

#ifdef WIN32
    #include <windows.h>
    #include <psapi.h>
#else
    #include <unistd.h>
    #ifdef __APPLE__
        #include <mach/mach.h>
    #endif
#endif

using namespace Slic3r;

namespace {

size_t current_process_rss_bytes()
{
#ifdef WIN32
    PROCESS_MEMORY_COUNTERS_EX pmc;
    if (GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof(pmc)))
        return (size_t)pmc.WorkingSetSize;
    return 0;
#elif defined(__APPLE__)
    struct mach_task_basic_info info;
    mach_msg_type_number_t infoCount = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&info, &infoCount) == KERN_SUCCESS)
        return (size_t)info.resident_size;
    return 0;
#elif defined(__linux__)
    size_t tSize = 0, resident = 0, share = 0;
    std::ifstream buffer("/proc/self/statm");
    if (buffer && (buffer >> tSize >> resident >> share)) {
        size_t page_size = (size_t)sysconf(_SC_PAGE_SIZE);
        return resident * page_size;
    }
    return 0;
#else
    return 0;
#endif
}

// Fragments the heap behind allocate/release, frees most of it and checks that a trim gives the memory back.
void check_trim_reclaims_memory(void* (*allocate)(size_t), void (*release)(void*))
{
    const size_t initial_rss = current_process_rss_bytes();

    std::vector<void*> temp_ptrs;
    std::vector<void*> pinned_ptrs;

    constexpr size_t num_allocs = 50000;
    constexpr size_t chunk_size = 1024; // 1 KB chunks

    temp_ptrs.reserve(num_allocs);
    for (size_t i = 0; i < num_allocs; ++i) {
        void* p = allocate(chunk_size);
        if (p) {
            std::memset(p, 0xAA, chunk_size);
            temp_ptrs.push_back(p);
        }
        if (i % 200 == 0) {
            void* pinned = allocate(32);
            if (pinned) {
                std::memset(pinned, 0x55, 32);
                pinned_ptrs.push_back(pinned);
            }
        }
    }

    const size_t peak_rss = current_process_rss_bytes();

    // Free the temporary buffers, keeping the small pinned objects to cause heap fragmentation
    for (void* p : temp_ptrs) {
        release(p);
    }
    temp_ptrs.clear();

    const size_t pre_trim_rss = current_process_rss_bytes();

    // Perform memory trim
    CHECK(trim_process_memory());

    const size_t post_trim_rss = current_process_rss_bytes();

    // Clean up pinned objects
    for (void* p : pinned_ptrs) {
        release(p);
    }
    pinned_ptrs.clear();

    // Final trim
    trim_process_memory();

#if defined(__linux__) && defined(__GLIBC__)
    // Strict regression checks:
    // 1. Post-trim RSS must not exceed pre-trim RSS.
    CHECK(post_trim_rss <= pre_trim_rss);
#else
    // Allow up to 1MB tolerance for OS/allocator metadata overhead (e.g. Darwin zone traversal)
    CHECK(post_trim_rss <= pre_trim_rss + (1024 * 1024));
#endif
    // 2. Post-trim RSS must be significantly less than peak RSS.
    if (peak_rss > initial_rss + (10 * 1024 * 1024)) {
        CHECK(post_trim_rss < peak_rss);
    }
}

} // namespace

TEST_CASE("Memory trimming reclaims fragmented tbbmalloc memory", "[Memory]")
{
    check_trim_reclaims_memory(scalable_malloc, scalable_free);
}

// Elsewhere, as on Windows, the trim does not reach the malloc heap.
#if (defined(__linux__) && defined(__GLIBC__)) || defined(__APPLE__)
TEST_CASE("Memory trimming reclaims fragmented malloc memory", "[Memory]")
{
    check_trim_reclaims_memory(std::malloc, std::free);
}
#endif
