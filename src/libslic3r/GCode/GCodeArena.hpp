#ifndef slic3r_GCode_GCodeArena_hpp_
#define slic3r_GCode_GCodeArena_hpp_

#include <array>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <memory>
#include <mutex>
#include <utility>

namespace Slic3r {

class GCodeString;

// One owner per export. Only the free-page pool is shared mutable state;
// builders own their append cursors and publish immutable byte ranges.
class GCodeArena : public std::enable_shared_from_this<GCodeArena>
{
public:
    static constexpr size_t ARENA_PAGE_SIZE = size_t(512) * 1024;
    static constexpr size_t MAX_FREE_BYTES  = size_t(4) * 1024 * 1024;

    struct Statistics
    {
        size_t allocated_pages;
        size_t reused_pages;
        size_t live_pages;
        size_t free_pages;
        size_t free_bytes;
    };

    GCodeArena()                             = default;
    GCodeArena(const GCodeArena&)            = delete;
    GCodeArena& operator=(const GCodeArena&) = delete;

    ~GCodeArena()
    {
        // Every live page holds its own arena lease. Destruction therefore
        // cannot run until all builders and borrowed ranges have released it.
        assert(m_live_pages.load(std::memory_order_relaxed) == 0);
        for (size_t i = 0; i < m_free_count; ++i)
            delete m_free[i];
    }

    Statistics statistics() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return {m_allocated_pages.load(std::memory_order_relaxed), m_reused_pages.load(std::memory_order_relaxed),
                m_live_pages.load(std::memory_order_relaxed), m_free_count, m_free_count * ARENA_PAGE_SIZE};
    }

private:
    friend class GCodeString;

    struct Page
    {
        explicit Page(size_t capacity_) : data(new char[capacity_]), capacity(capacity_) {}

        std::unique_ptr<char[]>     data;
        const size_t                capacity;
        std::atomic<size_t>         references{1};
        std::shared_ptr<GCodeArena> owner;
    };

    static constexpr size_t           MAX_FREE_PAGES = MAX_FREE_BYTES / ARENA_PAGE_SIZE;
    mutable std::mutex                m_mutex;
    std::array<Page*, MAX_FREE_PAGES> m_free{};
    size_t                            m_free_count = 0;
    std::atomic<size_t>               m_allocated_pages{0};
    std::atomic<size_t>               m_reused_pages{0};
    std::atomic<size_t>               m_live_pages{0};

    Page* acquire(size_t capacity)
    {
        auto  owner = shared_from_this();
        Page* page  = nullptr;
        if (capacity == ARENA_PAGE_SIZE) {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_free_count != 0)
                page = m_free[--m_free_count];
        }
        if (page == nullptr) {
            page = new Page(capacity);
            m_allocated_pages.fetch_add(1, std::memory_order_relaxed);
        } else {
            page->references.store(1, std::memory_order_relaxed);
            m_reused_pages.fetch_add(1, std::memory_order_relaxed);
        }
        page->owner = std::move(owner);
        m_live_pages.fetch_add(1, std::memory_order_relaxed);
        return page;
    }

    static void retain(Page* page) noexcept { page->references.fetch_add(1, std::memory_order_relaxed); }

    static void release(Page* page) noexcept
    {
        if (page != nullptr && page->references.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            // Take the owner out before pooling: free pages must not form a
            // cycle with their arena. The local lease pins the pool throughout
            // recycle(), including destruction on a different pipeline thread.
            auto owner = std::move(page->owner);
            owner->recycle(page);
        }
    }

    void recycle(Page* page) noexcept
    {
        m_live_pages.fetch_sub(1, std::memory_order_relaxed);
        if (page->capacity == ARENA_PAGE_SIZE) {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_free_count < MAX_FREE_PAGES) {
                m_free[m_free_count++] = page;
                return;
            }
        }
        delete page;
    }
};

} // namespace Slic3r

#endif
