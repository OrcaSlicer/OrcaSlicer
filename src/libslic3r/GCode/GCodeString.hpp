#ifndef slic3r_GCode_GCodeString_hpp_
#define slic3r_GCode_GCodeString_hpp_

#include "GCodeArena.hpp"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Slic3r {

// An ordered builder/view over immutable arena ranges. Each builder has its
// own append cursor; borrowing a range never makes the source bytes writable.
// Every non-tail span ends with '\n', so LineCursor still returns contiguous
// views, including embedded NUL bytes and arbitrarily long custom lines.
//
// Distinct builders may use one arena on different pipeline threads. The same
// builder must not be mutated concurrently. Raw string_views are borrowed
// until the next mutation; copying a GCodeString or appending its range pins
// the underlying pages independently of the source's subsequent lifetime.
class GCodeString
{
public:
    using Arena       = GCodeArena;
    using ArenaHandle = std::shared_ptr<Arena>;

    static constexpr size_t BLOCK_SIZE = Arena::ARENA_PAGE_SIZE;

    static ArenaHandle make_arena() { return std::make_shared<Arena>(); }

    GCodeString() noexcept = default;
    explicit GCodeString(ArenaHandle arena) noexcept : m_arena(std::move(arena)), m_explicit_arena(bool(m_arena)) {}
    explicit GCodeString(const char* s) { append(s); }
    explicit GCodeString(std::string_view s) { append(s); }

    // An empty/default builder has no arena until its first append. Export
    // builders receive an explicit handle instead of an ambient current arena.
    const ArenaHandle& arena() const noexcept { return m_arena; }

    GCodeString(GCodeString&& o) noexcept
        : m_arena(o.m_arena)
        , m_blocks(std::move(o.m_blocks))
        , m_size(o.m_size)
        , m_write_page(o.m_write_page)
        , m_write_used(o.m_write_used)
        , m_explicit_arena(o.m_explicit_arena)
    {
        o.m_blocks.clear();
        o.m_size = o.m_write_used = 0;
        o.m_write_page            = nullptr;
    }

    GCodeString& operator=(GCodeString&& o) noexcept
    {
        if (this != &o) {
            clear();
            m_arena          = o.m_arena;
            m_blocks         = std::move(o.m_blocks);
            m_size           = o.m_size;
            m_write_page     = o.m_write_page;
            m_write_used     = o.m_write_used;
            m_explicit_arena = o.m_explicit_arena;
            o.m_blocks.clear();
            o.m_size = o.m_write_used = 0;
            o.m_write_page            = nullptr;
        }
        return *this;
    }

    // Copying only duplicates the small ordered span table. Subsequent writes
    // cannot overwrite the copied ranges; no owning text is copied here.
    GCodeString(const GCodeString& o) : m_arena(o.m_arena), m_blocks(o.m_blocks), m_size(o.m_size), m_explicit_arena(o.m_explicit_arena)
    {
        for (const Block& b : m_blocks)
            Arena::retain(b.page);
    }

    GCodeString& operator=(const GCodeString& o)
    {
        if (this != &o) {
            GCodeString copy(o);
            swap(copy);
        }
        return *this;
    }

    ~GCodeString() { clear(); }

    GCodeString& append(const char* ptr, size_t len)
    {
        if (len > std::numeric_limits<size_t>::max() - m_size)
            throw std::length_error("GCodeString size overflow");
        while (len != 0) {
            if (tail_midline() && !tail_at_write_cursor()) {
                const size_t partial = partial_tail_size();
                const char*  nl      = static_cast<const char*>(std::memchr(ptr, '\n', len));
                const size_t take    = nl == nullptr ? len : size_t(nl - ptr) + 1;
                if (take > std::numeric_limits<size_t>::max() - partial)
                    throw std::length_error("GCodeString line overflow");
                relocate_partial_tail(partial + take);
            }
            if (m_write_page == nullptr)
                replace_write_page(BLOCK_SIZE);

            const size_t free = m_write_page->capacity - m_write_used;
            if (len <= free) {
                write_bytes(ptr, len);
                return *this;
            }
            const size_t newline = find_last_newline(ptr, free);
            if (newline != npos) {
                const size_t take = newline + 1;
                write_bytes(ptr, take);
                ptr += take;
                len -= take;
                replace_write_page(BLOCK_SIZE);
                continue;
            }

            // The first pending line does not fit. A line is never divided
            // between spans, including when a partial line is continued.
            const char*  nl   = static_cast<const char*>(std::memchr(ptr, '\n', len));
            const size_t take = nl == nullptr ? len : size_t(nl - ptr) + 1;
            if (tail_midline()) {
                const size_t partial = partial_tail_size();
                if (take > std::numeric_limits<size_t>::max() - partial)
                    throw std::length_error("GCodeString line overflow");
                relocate_partial_tail(partial + take);
            } else {
                replace_write_page(std::max(BLOCK_SIZE, take));
            }
            write_bytes(ptr, take);
            ptr += take;
            len -= take;
        }
        return *this;
    }

    GCodeString& append(std::string_view sv) { return append(sv.data(), sv.size()); }
    GCodeString& append(const std::string& s) { return append(s.data(), s.size()); }
    GCodeString& append(const char* s) { return s ? append(s, std::strlen(s)) : *this; }
    GCodeString& append(char c) { return append(&c, 1); }
    GCodeString& append(const GCodeString& o) { return append(o, 0, o.size()); }

    GCodeString& append(GCodeString&& o)
    {
        if (this == &o || o.empty())
            return *this;
        if (empty()) {
            auto       destination_arena = m_arena;
            const bool explicit_arena    = m_explicit_arena;
            *this                        = std::move(o);
            if (destination_arena) {
                m_arena          = std::move(destination_arena);
                m_explicit_arena = explicit_arena;
                if (m_write_page != nullptr && m_write_page->owner != m_arena) {
                    Arena::release(m_write_page);
                    m_write_page = nullptr;
                    m_write_used = 0;
                }
            }
            return *this;
        }
        // Preserve the compact standalone-snippet behavior. Explicit export
        // builders use range leases instead, even for short moved fragments.
        if (!m_explicit_arena && !o.m_explicit_arena && o.m_size <= SMALL_APPEND_LIMIT && m_write_page != nullptr &&
            o.m_size <= m_write_page->capacity - m_write_used) {
            for (const Block& b : o.m_blocks)
                append(b.data(), b.size);
        } else {
            append(static_cast<const GCodeString&>(o));
            // A moved owner may hand over its private cursor as well. Keep an
            // existing export cursor with useful free space across borrowed
            // spans, but reuse a moved standalone snippet's tail for packing.
            if (o.m_write_page != nullptr && o.m_write_page->owner == m_arena && m_blocks.back().page == o.m_write_page &&
                m_blocks.back().offset + m_blocks.back().size == o.m_write_used &&
                ((!m_explicit_arena && !o.m_explicit_arena) || m_write_page == nullptr || m_write_used == m_write_page->capacity)) {
                Arena::release(m_write_page);
                m_write_page   = o.m_write_page;
                m_write_used   = o.m_write_used;
                o.m_write_page = nullptr;
                o.m_write_used = 0;
            }
        }
        o.clear();
        return *this;
    }

    // Borrow the selected immutable ranges. Only a boundary join to an
    // existing incomplete destination line copies bytes; the remaining full
    // lines retain source page leases, coalescing adjacent ranges on one page.
    GCodeString& append(const GCodeString& src, size_t begin, size_t end)
    {
        assert(begin <= end && end <= src.m_size);
        if (begin == end)
            return *this;
        if (this == &src) {
            GCodeString snapshot(src);
            return append(snapshot, begin, end);
        }
        if (end - begin > std::numeric_limits<size_t>::max() - m_size)
            throw std::length_error("GCodeString size overflow");
        if (!m_arena) {
            m_arena          = src.m_arena;
            m_explicit_arena = src.m_explicit_arena;
        }
        size_t index = src.block_of(begin);
        while (begin < end) {
            const Block& b         = src.m_blocks[index];
            const size_t start     = b.end - b.size;
            const size_t take      = std::min(end, b.end) - begin;
            size_t       offset    = b.offset + begin - start;
            size_t       remaining = take;
            if (tail_midline()) {
                const char*  data = b.page->data.get() + offset;
                const char*  nl   = static_cast<const char*>(std::memchr(data, '\n', remaining));
                const size_t join = nl == nullptr ? remaining : size_t(nl - data) + 1;
                append(data, join);
                offset += join;
                remaining -= join;
            }
            if (remaining != 0)
                push_span(b.page, offset, remaining);
            begin += take;
            ++index;
        }
        return *this;
    }

    // Explicit packing path for consumers which remove many short source
    // ranges. Unlike append(src, begin, end), this copies the selected bytes
    // into the private append cursor, coalescing output without one span per
    // physical source gap. The borrowing API deliberately keeps its contract.
    GCodeString& append_copy(const GCodeString& src, size_t begin, size_t end)
    {
        assert(begin <= end && end <= src.m_size);
        if (begin == end)
            return *this;
        if (this == &src) {
            GCodeString snapshot(src);
            return append_copy(snapshot, begin, end);
        }
        if (end - begin > std::numeric_limits<size_t>::max() - m_size)
            throw std::length_error("GCodeString size overflow");
        if (!m_arena) {
            m_arena          = src.m_arena;
            m_explicit_arena = src.m_explicit_arena;
        }
        size_t index = src.block_of(begin);
        while (begin < end) {
            const Block& block  = src.m_blocks[index];
            const size_t offset = begin - (block.end - block.size);
            const size_t take   = std::min(end, block.end) - begin;
            append(block.data() + offset, take);
            begin += take;
            ++index;
        }
        return *this;
    }

    GCodeString& operator+=(const char* s) { return append(s); }
    GCodeString& operator+=(char c) { return append(c); }
    GCodeString& operator+=(std::string_view sv) { return append(sv); }
    GCodeString& operator+=(const std::string& s) { return append(s); }
    GCodeString& operator+=(const GCodeString& o) { return append(o); }
    GCodeString& operator+=(GCodeString&& o) { return append(std::move(o)); }

    size_t size() const noexcept { return m_size; }
    bool   empty() const noexcept { return m_size == 0; }

    char at(size_t idx) const
    {
        assert(idx < m_size);
        const Block& b = m_blocks[block_of(idx)];
        return b.data()[idx - (b.end - b.size)];
    }

    std::string_view view_at(size_t idx, size_t len) const
    {
        assert(idx <= m_size && len <= m_size - idx);
        if (len == 0)
            return {};
        const Block& b   = m_blocks[block_of(idx)];
        const size_t off = idx - (b.end - b.size);
        assert(len <= b.size - off && "view_at must not cross a span boundary");
        return std::string_view(b.data() + off, len);
    }

    bool equals(std::string_view sv) const
    {
        if (sv.size() != m_size)
            return false;
        size_t off = 0;
        for (const Block& b : m_blocks) {
            if (std::memcmp(b.data(), sv.data() + off, b.size) != 0)
                return false;
            off += b.size;
        }
        return true;
    }

    std::string to_string() const
    {
        std::string out;
        out.reserve(m_size);
        for (const Block& b : m_blocks)
            out.append(b.data(), b.size);
        return out;
    }

    void rewind_to(size_t new_size)
    {
        assert(new_size <= m_size);
        if (new_size == m_size)
            return;
        if (new_size == 0) {
            clear();
            return;
        }
        const size_t index = block_of(new_size - 1);
        for (size_t i = index + 1; i < m_blocks.size(); ++i)
            Arena::release(m_blocks[i].page);
        m_blocks.resize(index + 1);
        Block& tail = m_blocks.back();
        tail.size -= tail.end - new_size;
        tail.end = m_size = new_size;

        // Reclaim overwritten tail space only when this cursor and this one
        // span are the page's sole leases. Otherwise all published bytes stay
        // immutable, and the next partial-line append detaches its boundary.
        if (tail.page == m_write_page && m_write_page->references.load(std::memory_order_acquire) == 2)
            m_write_used = tail.offset + tail.size;
    }

    void clear() noexcept
    {
        for (const Block& b : m_blocks)
            Arena::release(b.page);
        m_blocks.clear();
        Arena::release(m_write_page);
        m_write_page = nullptr;
        m_size = m_write_used = 0;
    }

    template<class Fn> Fn for_each_block(Fn f) const
    {
        for (const Block& b : m_blocks)
            f(b.data(), b.size);
        return f;
    }

    class LineCursor;

private:
    using Page = Arena::Page;

    struct Block
    {
        Page*  page;
        size_t offset;
        size_t size;
        size_t end; // cumulative logical end; no second allocation/table

        const char* data() const noexcept { return page->data.get() + offset; }
    };

    static constexpr size_t BLOCK_SHIFT        = 19;
    static constexpr size_t SMALL_APPEND_LIMIT = BLOCK_SIZE / 8;
    static constexpr size_t npos               = std::numeric_limits<size_t>::max();
    static_assert(BLOCK_SIZE == (size_t(1) << BLOCK_SHIFT), "block lookup estimate relies on page size");

    ArenaHandle        m_arena;
    std::vector<Block> m_blocks;
    size_t             m_size           = 0;
    Page*              m_write_page     = nullptr;
    size_t             m_write_used     = 0;
    bool               m_explicit_arena = false;

    static ArenaHandle default_arena()
    {
        // Standalone compatibility pool, never the arena of a current export.
        // Laziness keeps empty/default GCodeStrings allocation-free.
        static thread_local ArenaHandle arena = make_arena();
        return arena;
    }

    void swap(GCodeString& o) noexcept
    {
        using std::swap;
        swap(m_arena, o.m_arena);
        swap(m_blocks, o.m_blocks);
        swap(m_size, o.m_size);
        swap(m_write_page, o.m_write_page);
        swap(m_write_used, o.m_write_used);
        swap(m_explicit_arena, o.m_explicit_arena);
    }

    size_t block_of(size_t idx) const
    {
        assert(idx < m_size);
        const size_t h = std::min(idx >> BLOCK_SHIFT, m_blocks.size() - 1);
        if (m_blocks[h].end > idx && (h == 0 || m_blocks[h - 1].end <= idx))
            return h;
        auto before = [](const Block& b, size_t value) { return b.end <= value; };
        if (h > 0 && m_blocks[h - 1].end > idx)
            return size_t(std::lower_bound(m_blocks.begin(), m_blocks.begin() + h, idx, before) - m_blocks.begin());
        return size_t(std::lower_bound(m_blocks.begin() + h, m_blocks.end(), idx, before) - m_blocks.begin());
    }

    bool tail_midline() const noexcept { return !empty() && m_blocks.back().data()[m_blocks.back().size - 1] != '\n'; }

    bool tail_at_write_cursor() const noexcept
    {
        const Block& tail = m_blocks.back();
        return tail.page == m_write_page && tail.offset + tail.size == m_write_used;
    }

    size_t partial_tail_size() const noexcept
    {
        const Block& tail    = m_blocks.back();
        const size_t newline = find_last_newline(tail.data(), tail.size);
        return newline == npos ? tail.size : tail.size - newline - 1;
    }

    void replace_write_page(size_t capacity)
    {
        if (!m_arena)
            m_arena = default_arena();
        Page* next = m_arena->acquire(capacity);
        Arena::release(m_write_page);
        m_write_page = next;
        m_write_used = 0;
    }

    void push_span(Page* page, size_t offset, size_t len)
    {
        assert(len != 0);
        if (!m_blocks.empty()) {
            Block& tail = m_blocks.back();
            if (tail.page == page && tail.offset + tail.size == offset) {
                tail.size += len;
                tail.end = m_size += len;
                return;
            }
            assert(tail.data()[tail.size - 1] == '\n');
        }
        m_blocks.push_back({page, offset, len, m_size + len});
        Arena::retain(page);
        m_size += len;
    }

    void write_bytes(const char* ptr, size_t len)
    {
        assert(len != 0 && len <= m_write_page->capacity - m_write_used);
        const size_t offset = m_write_used;
        push_span(m_write_page, offset, len);
        std::memcpy(m_write_page->data.get() + offset, ptr, len);
        m_write_used += len;
    }

    void relocate_partial_tail(size_t needed)
    {
        assert(tail_midline());
        const Block  old     = m_blocks.back();
        const size_t partial = partial_tail_size();
        assert(partial != 0 && needed >= partial);
        if (!m_arena)
            m_arena = default_arena();
        // Reserve metadata before changing logical ownership, so allocation
        // failures preserve the existing builder and all borrowed ranges.
        if (partial != old.size && m_blocks.size() == m_blocks.capacity()) {
            const size_t maximum = m_blocks.max_size();
            if (m_blocks.size() == maximum)
                throw std::length_error("GCodeString span count overflow");
            const size_t grown = m_blocks.capacity() <= maximum / 2 ? m_blocks.capacity() * 2 : maximum;
            m_blocks.reserve(std::max(m_blocks.size() + 1, grown));
        }
        const bool   reuse  = m_write_page != nullptr && needed <= m_write_page->capacity - m_write_used;
        Page*        next   = m_write_page;
        const size_t offset = reuse ? m_write_used : 0;
        if (!reuse) {
            // Only the unfinished line moves. Ordinary line joins use a
            // standard page; geometric growth is needed only for jumbo lines.
            const size_t doubled  = partial <= std::numeric_limits<size_t>::max() / 2 ? partial * 2 : needed;
            const size_t capacity = needed <= BLOCK_SIZE ? BLOCK_SIZE : std::max(needed, doubled);
            next                  = m_arena->acquire(capacity);
        }
        // A reused cursor writes beyond every published byte. Keep the old
        // span and cursor leases until this copy has finished, even when both
        // ranges are backed by the same page after a rewind.
        std::memmove(next->data.get() + offset, old.data() + old.size - partial, partial);
        if (partial == old.size) {
            m_blocks.pop_back();
            Arena::release(old.page);
        } else {
            m_blocks.back().size -= partial;
            m_blocks.back().end -= partial;
        }
        m_size -= partial;
        if (!reuse) {
            Arena::release(m_write_page);
            m_write_page = next;
        }
        push_span(next, offset, partial);
        m_write_used = offset + partial;
    }

    static size_t find_last_newline(const char* ptr, size_t len) noexcept
    {
        while (len != 0) {
            if (ptr[--len] == '\n')
                return len;
        }
        return npos;
    }
};

class GCodeString::LineCursor
{
public:
    explicit LineCursor(const GCodeString& gs) noexcept : m_gs(&gs) {}

    bool next(std::string_view& line, size_t& gstart, size_t& glen)
    {
        const auto& blocks = m_gs->m_blocks;
        while (m_blk < blocks.size()) {
            const Block& b = blocks[m_blk];
            if (m_off >= b.size) {
                ++m_blk;
                m_off = 0;
                continue;
            }
            const char*  base  = b.data() + m_off;
            const size_t avail = b.size - m_off;
            const char*  nl    = static_cast<const char*>(std::memchr(base, '\n', avail));
            gstart             = b.end - b.size + m_off;
            if (nl != nullptr) {
                const size_t pos = size_t(nl - base);
                line             = std::string_view(base, pos);
                glen             = pos + 1;
                m_off += glen;
            } else {
                line  = std::string_view(base, avail);
                glen  = avail;
                m_off = b.size;
            }
            return true;
        }
        return false;
    }

    size_t offset() const noexcept
    {
        if (m_blk >= m_gs->m_blocks.size())
            return m_gs->m_size;
        const Block& b = m_gs->m_blocks[m_blk];
        return b.end - b.size + m_off;
    }

private:
    const GCodeString* m_gs;
    size_t             m_blk = 0;
    size_t             m_off = 0;
};

} // namespace Slic3r

#endif
