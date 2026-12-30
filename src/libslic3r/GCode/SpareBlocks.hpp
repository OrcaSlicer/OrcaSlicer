#ifndef slic3r_GCode_SpareBlocks_hpp_
#define slic3r_GCode_SpareBlocks_hpp_

#include <cstddef>
#include <mutex>
#include <new>
#include <vector>

namespace Slic3r {

// Memory blocks of one size, prepared ahead by other threads. The system hands out new memory page by page at its first use,
// which takes longer than filling it.
class SpareBlocks
{
public:
    explicit SpareBlocks(size_t block_size) : m_block_size(block_size) {}
    ~SpareBlocks()
    {
        for (void *block : m_blocks)
            ::operator delete(block);
    }
    SpareBlocks(const SpareBlocks &) = delete;
    SpareBlocks& operator=(const SpareBlocks &) = delete;

    // Prepares blocks until count of them are ready.
    void prepare(size_t count)
    {
        while (this->size() < count) {
            char *block = static_cast<char *>(::operator new(m_block_size));
            // The smallest page size of the supported systems.
            for (size_t i = 0; i < m_block_size; i += 4096)
                block[i] = 0;
            std::lock_guard<std::mutex> lock(m_mutex);
            m_blocks.push_back(block);
        }
    }

    // The caller releases the block with operator delete. Returns null if no block is ready.
    void* take()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_blocks.empty())
            return nullptr;
        void *block = m_blocks.back();
        m_blocks.pop_back();
        return block;
    }

    size_t block_size() const { return m_block_size; }
    size_t size() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_blocks.size();
    }

    // SpareBlocksAllocator takes the memory of this thread from here while it is set.
    static inline thread_local SpareBlocks *current = nullptr;

private:
    const size_t        m_block_size;
    std::vector<void *> m_blocks;
    mutable std::mutex  m_mutex;
};

// Works like std::allocator, except that it uses up SpareBlocks::current first.
template<class T> struct SpareBlocksAllocator
{
    using value_type = T;

    SpareBlocksAllocator() = default;
    template<class U> SpareBlocksAllocator(const SpareBlocksAllocator<U> &) {}

    T* allocate(size_t n)
    {
        if (SpareBlocks *spare = SpareBlocks::current; spare != nullptr && spare->block_size() == n * sizeof(T))
            if (void *block = spare->take())
                return static_cast<T *>(block);
        return static_cast<T *>(::operator new(n * sizeof(T)));
    }
    void deallocate(T *block, size_t) { ::operator delete(block); }

    template<class U> bool operator==(const SpareBlocksAllocator<U> &) const { return true; }
    template<class U> bool operator!=(const SpareBlocksAllocator<U> &) const { return false; }
};

} // namespace Slic3r

#endif // slic3r_GCode_SpareBlocks_hpp_
