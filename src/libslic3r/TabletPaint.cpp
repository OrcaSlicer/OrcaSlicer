#include "TabletPaint.hpp"
#include "TriangleSelector.hpp"
#include <cstddef>
#include <stdexcept>
#include <functional>
#include <string>
#include <vector>

namespace Slic3r::TabletPaint {
std::vector<std::string> encode(const TriangleSelector::TriangleSplittingData& paint, size_t faces)
{
    if (faces > max_faces) throw std::invalid_argument("This model has too many triangles for tablet painting.");
    std::vector<std::string> trees(faces, "0");
    for (size_t i = 0; i < paint.triangles_to_split.size(); ++i) {
        const auto& entry = paint.triangles_to_split[i];
        if (entry.triangle_idx < 0 || size_t(entry.triangle_idx) >= faces)
            throw std::invalid_argument("Invalid painted triangle.");
        size_t end = i + 1 == paint.triangles_to_split.size() ? paint.bitstream.size() :
                     size_t(paint.triangles_to_split[i + 1].bitstream_start_idx);
        if (entry.bitstream_start_idx < 0 || end > paint.bitstream.size() ||
            end < size_t(entry.bitstream_start_idx) || (end - entry.bitstream_start_idx) % 4)
            throw std::invalid_argument("Invalid painting data.");
        auto& tree = trees[entry.triangle_idx];
        tree.clear();
        for (size_t bit = entry.bitstream_start_idx; bit < end; bit += 4) {
            unsigned n = 0;
            for (unsigned k = 0; k < 4; ++k) n |= unsigned(paint.bitstream[bit + k]) << k;
            tree += "0123456789abcdef"[n];
        }
    }
    return trees;
}

TriangleSelector::TriangleSplittingData decode(const std::vector<std::string>& trees, size_t faces,
                                               size_t colors, size_t& remaining_nodes)
{
    if (faces > max_faces || trees.size() != faces || colors == 0 || colors > 32)
        throw std::invalid_argument("The model or filament colors no longer match.");
    TriangleSelector::TriangleSplittingData result;
    for (size_t face = 0; face < faces; ++face) {
        const auto& tree = trees[face];
        size_t pos = 0;
        auto nibble = [&]() {
            if (pos >= tree.size()) throw std::invalid_argument("Incomplete painting data.");
            const char c = tree[pos++];
            if (c >= '0' && c <= '9') return int(c - '0');
            if (c >= 'a' && c <= 'f') return int(c - 'a' + 10);
            throw std::invalid_argument("Invalid painting data.");
        };
        std::function<void(size_t)> validate = [&](size_t depth) {
            if (depth > max_depth || remaining_nodes == 0)
                throw std::invalid_argument("The painting is too detailed for this session.");
            --remaining_nodes;
            int code = nibble(), split = code & 3;
            if (split) {
                if ((split == 3 && code != 3) || (code >> 2) > 2)
                    throw std::invalid_argument("Invalid triangle split.");
                for (int child = 0; child <= split; ++child) validate(depth + 1);
            } else {
                int state = code >> 2;
                if (state == 3) { int extra = nibble(); state = extra == 15 ? 18 + nibble() : 3 + extra; }
                if (size_t(state) > colors) throw std::invalid_argument("The painting uses an unavailable filament.");
                if (tree != "0") result.used_states[state] = true;
            }
        };
        validate(0);
        if (pos != tree.size()) throw std::invalid_argument("Unexpected painting data.");
        if (tree == "0") continue;
        result.triangles_to_split.emplace_back(int(face), int(result.bitstream.size()));
        for (char c : tree) {
            int code = c <= '9' ? c - '0' : c - 'a' + 10;
            for (unsigned k = 0; k < 4; ++k) result.bitstream.push_back((code >> k) & 1);
        }
    }
    return result;
}
} // namespace Slic3r::TabletPaint
