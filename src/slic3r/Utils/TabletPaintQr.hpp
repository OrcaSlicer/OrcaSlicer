#pragma once
#include <array>
#include <algorithm>
#include <cstdlib>
#include <utility>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace Slic3r {
// Fixed version 5-L, byte mode, mask 0. Session URLs fit in its 106-byte capacity.
// One Reed–Solomon block avoids a runtime/library dependency for pairing.
inline std::array<std::array<bool, 37>, 37> tablet_paint_qr(const std::string& text)
{
    if (text.size() > 106) throw std::invalid_argument("The pairing link is too long.");
    std::vector<bool> bits;
    auto append = [&bits](unsigned value, unsigned count) {
        for (unsigned i = count; i > 0; --i) bits.push_back((value >> (i - 1)) & 1);
    };
    append(4, 4); append(unsigned(text.size()), 8);
    for (unsigned char c : text) append(c, 8);
    for (int i = 0; i < 4 && bits.size() < 864; ++i) bits.push_back(false);
    while (bits.size() % 8) bits.push_back(false);
    std::vector<unsigned> data;
    for (size_t i = 0; i < bits.size(); i += 8) {
        unsigned value = 0;
        for (int j = 0; j < 8; ++j) value = (value << 1) | bits[i + j];
        data.push_back(value);
    }
    bool pad = false;
    while (data.size() < 108) { data.push_back(pad ? 0x11 : 0xec); pad = !pad; }
    auto multiply = [](unsigned a, unsigned b) {
        unsigned result = 0;
        while (b) { if (b & 1) result ^= a; b >>= 1; a <<= 1; if (a & 256) a ^= 0x11d; }
        return result;
    };
    std::vector<unsigned> generator{1};
    unsigned root = 1;
    for (int i = 0; i < 26; ++i) {
        std::vector<unsigned> next(generator.size() + 1);
        for (size_t j = 0; j < generator.size(); ++j) {
            next[j] ^= generator[j]; next[j + 1] ^= multiply(generator[j], root);
        }
        generator = std::move(next); root = multiply(root, 2);
    }
    auto remainder = data; remainder.resize(134);
    for (size_t i = 0; i < 108; ++i) {
        unsigned factor = remainder[i];
        for (size_t j = 0; j < generator.size(); ++j) remainder[i + j] ^= multiply(generator[j], factor);
    }
    data.insert(data.end(), remainder.begin() + 108, remainder.end());
    std::array<std::array<bool, 37>, 37> modules{}, reserved{};
    auto set = [&](int x, int y, bool dark) { modules[y][x] = dark; reserved[y][x] = true; };
    for (const auto& center : std::array<std::array<int, 2>, 3>{{{3,3},{33,3},{3,33}}})
        for (int dy = -4; dy <= 4; ++dy) for (int dx = -4; dx <= 4; ++dx) {
            int x = center[0] + dx, y = center[1] + dy;
            if (x < 0 || y < 0 || x >= 37 || y >= 37) continue;
            int distance = std::max(std::abs(dx), std::abs(dy));
            set(x, y, distance != 2 && distance != 4);
        }
    for (int i = 8; i < 29; ++i) { set(6, i, i % 2 == 0); set(i, 6, i % 2 == 0); }
    for (int y = -2; y <= 2; ++y) for (int x = -2; x <= 2; ++x)
        set(30 + x, 30 + y, std::max(std::abs(x), std::abs(y)) != 1);
    static constexpr unsigned format = 0x77c4; // BCH-protected L / mask 0, XOR 0x5412.
    auto bit = [](int i) { return (format >> i) & 1; };
    for (int i = 0; i <= 5; ++i) set(8, i, bit(i));
    set(8, 7, bit(6)); set(8, 8, bit(7)); set(7, 8, bit(8));
    for (int i = 9; i < 15; ++i) set(14 - i, 8, bit(i));
    for (int i = 0; i < 8; ++i) set(36 - i, 8, bit(i));
    for (int i = 8; i < 15; ++i) set(8, 22 + i, bit(i));
    set(8, 29, true);
    size_t index = 0;
    for (int right = 36; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int vertical = 0; vertical < 37; ++vertical) {
            int y = ((right + 1) & 2) == 0 ? 36 - vertical : vertical;
            for (int j = 0; j < 2; ++j) {
                int x = right - j;
                if (reserved[y][x]) continue;
                bool dark = index < data.size() * 8 && ((data[index / 8] >> (7 - index % 8)) & 1);
                ++index;
                modules[y][x] = dark ^ ((x + y) % 2 == 0);
            }
        }
    }
    return modules;
}
} // namespace Slic3r
