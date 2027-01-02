///|/ libvgcode is released under the terms of the AGPLv3 or higher
///|/
#ifndef VGCODE_PARALLELBLOCKS_HPP
#define VGCODE_PARALLELBLOCKS_HPP

#include <tbb/parallel_for.h>

#include <algorithm>
#include <cstddef>

namespace libvgcode {

//
// ORCA: how many vertices or moves a task goes through. A multiple of 64, so that no two tasks write to the same block
// of a BitSet<>.
//
inline constexpr std::size_t PARALLEL_BLOCK_SIZE = 64 * 1024;

inline std::size_t parallel_blocks_count(std::size_t count) { return (count + PARALLEL_BLOCK_SIZE - 1) / PARALLEL_BLOCK_SIZE; }

//
// ORCA: calls fn(block, first, last) for each block of the indices below count, several blocks at a time. The blocks do
// not depend on the number of threads, so results kept by block and joined in block order are always the same.
//
template<class Fn> void for_each_block(std::size_t count, const Fn& fn)
{
    tbb::parallel_for(std::size_t(0), parallel_blocks_count(count), [&fn, count](std::size_t block) {
        fn(block, block * PARALLEL_BLOCK_SIZE, std::min(count, (block + 1) * PARALLEL_BLOCK_SIZE));
    });
}

} // namespace libvgcode

#endif // VGCODE_PARALLELBLOCKS_HPP
