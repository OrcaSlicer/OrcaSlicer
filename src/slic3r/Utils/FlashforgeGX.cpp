#include "FlashforgeGX.hpp"

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/classification.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/split.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/beast/core/detail/base64.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/format.hpp>
#include <boost/log/trivial.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <regex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/PNGReadWrite.hpp"

namespace Slic3r {
namespace {

constexpr std::size_t kHeaderSize  = 58;
constexpr std::size_t kBmpSize     = 14454; // 14 + 40 + 80*60*3
constexpr std::size_t kGcodeOffset = 14512; // header + bmp
constexpr int         kThumbW      = 80;
constexpr int         kThumbH      = 60;

std::string line_value_after_eq(const std::string &line)
{
    const auto pos = line.find('=');
    if (pos == std::string::npos)
        return {};
    std::string value = line.substr(pos + 1);
    boost::algorithm::trim(value);
    return value;
}

std::uint32_t parse_time_to_seconds(const std::string &value)
{
    // Orca: "1h 23m 45s" / "23m 45s" / "45s"
    std::uint32_t total = 0;
    const std::regex re(R"((\d+)\s*([hms]))", std::regex::icase);
    for (std::sregex_iterator it(value.begin(), value.end(), re), end; it != end; ++it) {
        const int  amount = std::stoi((*it)[1]);
        const char unit   = static_cast<char>(std::tolower((*it)[2].str()[0]));
        if (unit == 'h')
            total += static_cast<std::uint32_t>(amount) * 3600u;
        else if (unit == 'm')
            total += static_cast<std::uint32_t>(amount) * 60u;
        else
            total += static_cast<std::uint32_t>(amount);
    }
    return total;
}

std::vector<std::uint8_t> blank_bmp_80x60()
{
    std::vector<std::uint8_t> bmp(kBmpSize, 0);
    bmp[0] = 'B';
    bmp[1] = 'M';
    const std::uint32_t file_size = static_cast<std::uint32_t>(kBmpSize);
    std::memcpy(bmp.data() + 2, &file_size, 4);
    const std::uint32_t pixel_offset = 54;
    std::memcpy(bmp.data() + 10, &pixel_offset, 4);
    const std::uint32_t dib_size = 40;
    std::memcpy(bmp.data() + 14, &dib_size, 4);
    const std::int32_t width  = kThumbW;
    const std::int32_t height = kThumbH;
    std::memcpy(bmp.data() + 18, &width, 4);
    std::memcpy(bmp.data() + 22, &height, 4);
    const std::uint16_t planes = 1;
    const std::uint16_t bpp    = 24;
    std::memcpy(bmp.data() + 26, &planes, 2);
    std::memcpy(bmp.data() + 28, &bpp, 2);
    const std::uint32_t image_size = static_cast<std::uint32_t>(kThumbW * kThumbH * 3);
    std::memcpy(bmp.data() + 34, &image_size, 4);
    const std::uint32_t ppm = 4724; // ~120 dpi
    std::memcpy(bmp.data() + 38, &ppm, 4);
    std::memcpy(bmp.data() + 42, &ppm, 4);
    // White background keeps filament colour readable in the Device UI.
    std::fill(bmp.begin() + 54, bmp.end(), static_cast<std::uint8_t>(255));
    return bmp;
}

std::vector<std::uint8_t> rgb_to_bmp_80x60(const std::vector<std::uint8_t> &rgb, int src_w, int src_h, bool src_bottom_up)
{
    auto bmp = blank_bmp_80x60();
    if (src_w <= 0 || src_h <= 0 || rgb.size() < static_cast<std::size_t>(src_w) * static_cast<std::size_t>(src_h) * 3)
        return bmp;

    auto sample = [&](int dx, int dy, std::uint8_t &r, std::uint8_t &g, std::uint8_t &b) {
        const int sx  = std::min(src_w - 1, dx * src_w / kThumbW);
        const int sy  = std::min(src_h - 1, dy * src_h / kThumbH);
        const int row = src_bottom_up ? sy : (src_h - 1 - sy);
        const std::size_t idx = (static_cast<std::size_t>(row) * static_cast<std::size_t>(src_w) + static_cast<std::size_t>(sx)) * 3;
        r = rgb[idx];
        g = rgb[idx + 1];
        b = rgb[idx + 2];
    };

    for (int y = 0; y < kThumbH; ++y) {
        for (int x = 0; x < kThumbW; ++x) {
            std::uint8_t r = 0, g = 0, b = 0;
            sample(x, y, r, g, b);
            const std::size_t out = 54 + (static_cast<std::size_t>(y) * kThumbW + static_cast<std::size_t>(x)) * 3;
            bmp[out]     = b;
            bmp[out + 1] = g;
            bmp[out + 2] = r;
        }
    }
    return bmp;
}

std::vector<std::uint8_t> extract_thumbnail_bmp(const std::string &gcode)
{
    std::string best_b64;
    int         best_score = -1;

    std::istringstream in(gcode);
    std::string        line;
    bool               in_thumb = false;
    std::string        current;
    int                tw = 0;
    int                th = 0;

    auto flush = [&]() {
        if (current.empty())
            return;
        const int score = (tw > 0 && th > 0) ? -(std::abs(tw - kThumbW) + std::abs(th - kThumbH)) : 0;
        if (score > best_score) {
            best_score = score;
            best_b64   = current;
        }
        current.clear();
        tw = th = 0;
        in_thumb = false;
    };

    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.find("thumbnail begin") != std::string::npos) {
            flush();
            in_thumb = true;
            current.clear();
            std::smatch m;
            if (std::regex_search(line, m, std::regex(R"((\d+)\s*x\s*(\d+))", std::regex::icase))) {
                tw = std::stoi(m[1]);
                th = std::stoi(m[2]);
            }
            continue;
        }
        if (line.find("thumbnail end") != std::string::npos) {
            flush();
            continue;
        }
        if (!in_thumb)
            continue;
        std::string payload = line;
        if (!payload.empty() && payload[0] == ';')
            payload.erase(0, 1);
        boost::algorithm::trim(payload);
        current += payload;
    }
    flush();

    if (best_b64.empty())
        return blank_bmp_80x60();

    std::vector<std::uint8_t> png;
    png.resize(boost::beast::detail::base64::decoded_size(best_b64.size()));
    const auto decoded = boost::beast::detail::base64::decode(png.data(), best_b64.data(), best_b64.size());
    png.resize(decoded.first);
    if (png.empty())
        return blank_bmp_80x60();

    png::ImageColorscale img;
    const png::ReadBuf   rbuf{png.data(), png.size()};
    if (!png::decode_colored_png(rbuf, img) || img.cols == 0 || img.rows == 0) {
        BOOST_LOG_TRIVIAL(warning) << "FlashforgeGX: failed to decode gcode thumbnail PNG, using blank preview";
        return blank_bmp_80x60();
    }

    const std::size_t pixels = static_cast<std::size_t>(img.cols) * img.rows;
    std::vector<std::uint8_t> rgb(pixels * 3, 255);
    for (std::size_t i = 0; i < pixels; ++i) {
        if (img.bytes_per_pixel < 3)
            continue;
        const std::size_t in = i * static_cast<std::size_t>(img.bytes_per_pixel);
        std::uint8_t      r  = img.buf[in];
        std::uint8_t      g  = img.buf[in + 1];
        std::uint8_t      b  = img.buf[in + 2];
        if (img.bytes_per_pixel >= 4) {
            // Composite onto white so transparent letterbox bars stay bright.
            const unsigned a = img.buf[in + 3];
            r = static_cast<std::uint8_t>((unsigned(r) * a + 255u * (255u - a) + 127u) / 255u);
            g = static_cast<std::uint8_t>((unsigned(g) * a + 255u * (255u - a) + 127u) / 255u);
            b = static_cast<std::uint8_t>((unsigned(b) * a + 255u * (255u - a) + 127u) / 255u);
        }
        rgb[i * 3]     = r;
        rgb[i * 3 + 1] = g;
        rgb[i * 3 + 2] = b;
    }

    // Opaque black letterbox rows/cols → white. Keeps dark filament in the model area.
    auto row_is_bar = [&](int y) {
        for (int x = 0; x < static_cast<int>(img.cols); ++x) {
            const std::size_t i = (static_cast<std::size_t>(y) * img.cols + static_cast<std::size_t>(x)) * 3;
            if (rgb[i] > 8 || rgb[i + 1] > 8 || rgb[i + 2] > 8)
                return false;
        }
        return true;
    };
    auto col_is_bar = [&](int x) {
        for (int y = 0; y < static_cast<int>(img.rows); ++y) {
            const std::size_t i = (static_cast<std::size_t>(y) * img.cols + static_cast<std::size_t>(x)) * 3;
            if (rgb[i] > 8 || rgb[i + 1] > 8 || rgb[i + 2] > 8)
                return false;
        }
        return true;
    };
    for (int y = 0; y < static_cast<int>(img.rows); ++y) {
        if (!row_is_bar(y))
            continue;
        for (int x = 0; x < static_cast<int>(img.cols); ++x) {
            const std::size_t i = (static_cast<std::size_t>(y) * img.cols + static_cast<std::size_t>(x)) * 3;
            rgb[i] = rgb[i + 1] = rgb[i + 2] = 255;
        }
    }
    for (int x = 0; x < static_cast<int>(img.cols); ++x) {
        if (!col_is_bar(x))
            continue;
        for (int y = 0; y < static_cast<int>(img.rows); ++y) {
            const std::size_t i = (static_cast<std::size_t>(y) * img.cols + static_cast<std::size_t>(x)) * 3;
            rgb[i] = rgb[i + 1] = rgb[i + 2] = 255;
        }
    }

    // decode_colored_png stores bottom-up rows.
    return rgb_to_bmp_80x60(rgb, static_cast<int>(img.cols), static_cast<int>(img.rows), true);
}

void append_le32(std::vector<std::uint8_t> &out, std::uint32_t v)
{
    out.push_back(static_cast<std::uint8_t>(v & 0xff));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xff));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xff));
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xff));
}

void append_le16(std::vector<std::uint8_t> &out, std::uint16_t v)
{
    out.push_back(static_cast<std::uint8_t>(v & 0xff));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xff));
}

// Adventurer firmware scans the first ~250 lines of the G-code body for real
// commands. Orca embeds large PNG thumbnails as comments there; leaving them in
// the .gx body triggers "file format error" even when the transfer succeeded.
std::string strip_embedded_thumbnails(const std::string &gcode)
{
    std::string out;
    out.reserve(gcode.size());
    std::istringstream in(gcode);
    std::string        line;
    bool               in_thumb = false;
    while (std::getline(in, line)) {
        std::string trimmed = line;
        if (!trimmed.empty() && trimmed.back() == '\r')
            trimmed.pop_back();
        if (trimmed.find("thumbnail begin") != std::string::npos) {
            in_thumb = true;
            continue;
        }
        if (trimmed.find("thumbnail end") != std::string::npos) {
            in_thumb = false;
            continue;
        }
        if (in_thumb)
            continue;
        out.append(line);
        out.push_back('\n');
    }
    return out;
}

} // namespace

FlashforgeGXMetadata parse_flashforge_gx_metadata(const std::string &gcode)
{
    FlashforgeGXMetadata meta;
    std::istringstream   in(gcode);
    std::string          line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        boost::algorithm::trim(line);
        if (line.empty() || line[0] != ';')
            continue;

        if (boost::algorithm::istarts_with(line, "; estimated printing time (normal mode) =") ||
            boost::algorithm::istarts_with(line, "; estimated printing time =") ||
            boost::algorithm::istarts_with(line, "; total estimated time:")) {
            const std::string raw  = line_value_after_eq(line);
            const auto        secs = parse_time_to_seconds(raw.empty() ? line : raw);
            if (secs > 0)
                meta.print_time_s = secs;
        } else if (boost::algorithm::istarts_with(line, "; filament used [mm] =")) {
            const auto               value = line_value_after_eq(line);
            std::vector<std::string> parts;
            boost::split(parts, value, boost::is_any_of(","));
            if (!parts.empty()) {
                try {
                    meta.filament_mm = static_cast<std::uint32_t>(std::max(0.0, std::stod(parts[0])));
                } catch (...) {}
            }
            if (parts.size() > 1) {
                try {
                    meta.filament_left_mm    = static_cast<std::uint32_t>(std::max(0.0, std::stod(parts[1])));
                    meta.multi_extruder_type = 0x0B;
                } catch (...) {}
            }
        } else if (boost::algorithm::istarts_with(line, "; layer_height =")) {
            try {
                meta.layer_height_um = static_cast<std::uint16_t>(std::lround(std::stod(line_value_after_eq(line)) * 1000.0));
            } catch (...) {}
        } else if (boost::algorithm::istarts_with(line, "; wall_loops =") || boost::algorithm::istarts_with(line, "; wall_line_count =")) {
            try {
                meta.perimeter_shells = static_cast<std::uint16_t>(std::stoi(line_value_after_eq(line)));
            } catch (...) {}
        } else if (boost::algorithm::istarts_with(line, "; outer_wall_speed =") || boost::algorithm::istarts_with(line, "; perimeter_speed =")) {
            try {
                meta.print_speed_mms = static_cast<std::uint16_t>(std::lround(std::stod(line_value_after_eq(line))));
            } catch (...) {}
        } else if (boost::algorithm::istarts_with(line, "; first_layer_bed_temperature =") ||
                   boost::algorithm::istarts_with(line, "; bed_temperature =")) {
            try {
                meta.bed_temp_c = static_cast<std::uint16_t>(std::stoi(line_value_after_eq(line)));
            } catch (...) {}
        } else if (boost::algorithm::istarts_with(line, "; nozzle_temperature =") ||
                   boost::algorithm::istarts_with(line, "; first_layer_temperature =")) {
            try {
                meta.nozzle_temp_c = static_cast<std::uint16_t>(std::stoi(line_value_after_eq(line)));
            } catch (...) {}
        }
    }
    if (meta.print_time_s == 0)
        meta.print_time_s = 1;
    return meta;
}

std::vector<std::uint8_t> build_flashforge_gx(const std::string &gcode)
{
    if (gcode.empty())
        return {};

    if (boost::algorithm::starts_with(gcode, "xgcode 1.0"))
        return std::vector<std::uint8_t>(gcode.begin(), gcode.end());

    const auto meta = parse_flashforge_gx_metadata(gcode);
    auto       bmp  = extract_thumbnail_bmp(gcode);
    if (bmp.size() != kBmpSize)
        bmp = blank_bmp_80x60();

    // Keep the 80x60 BMP in the header; drop base64 thumbnail comments from the body.
    const std::string body = strip_embedded_thumbnails(gcode);

    std::vector<std::uint8_t> out;
    out.reserve(kGcodeOffset + body.size());

    // "xgcode 1.0\n\0" (12 bytes) + constants + metadata = 58-byte header.
    const char magic[] = "xgcode 1.0\n";
    out.insert(out.end(), magic, magic + sizeof(magic));
    append_le32(out, 0);
    append_le32(out, static_cast<std::uint32_t>(kHeaderSize));
    append_le32(out, static_cast<std::uint32_t>(kGcodeOffset));
    append_le32(out, static_cast<std::uint32_t>(kGcodeOffset));
    append_le32(out, meta.print_time_s);
    append_le32(out, meta.filament_mm);
    append_le32(out, meta.filament_left_mm);
    append_le16(out, meta.multi_extruder_type);
    append_le16(out, meta.layer_height_um);
    append_le16(out, 0); // reserved
    append_le16(out, meta.perimeter_shells);
    append_le16(out, meta.print_speed_mms);
    append_le16(out, meta.bed_temp_c);
    append_le16(out, meta.nozzle_temp_c);
    append_le16(out, meta.nozzle_left_temp_c);
    append_le16(out, 1);
    if (out.size() != kHeaderSize) {
        BOOST_LOG_TRIVIAL(error) << "FlashforgeGX: unexpected header size " << out.size();
        return {};
    }

    out.insert(out.end(), bmp.begin(), bmp.end());
    out.insert(out.end(), body.begin(), body.end());

    BOOST_LOG_TRIVIAL(info) << boost::format(
                                   "FlashforgeGX: built %1% bytes (print_time=%2%s filament=%3%mm, stripped_thumb_comments=%4%)") %
                                   out.size() % meta.print_time_s % meta.filament_mm %
                                   (body.size() < gcode.size());
    return out;
}

std::string flashforge_gx_upload_filename(const std::string &filename)
{
    boost::filesystem::path path(filename);
    const auto              ext = boost::algorithm::to_lower_copy(path.extension().string());
    if (ext == ".gx")
        return path.filename().string();
    path.replace_extension(".gx");
    return path.filename().string();
}

bool is_flashforge_gx_payload(const std::vector<char> &data)
{
    static const char magic[] = "xgcode 1.0";
    return data.size() >= sizeof(magic) - 1 && std::equal(magic, magic + sizeof(magic) - 1, data.begin());
}

bool is_flashforge_gx_payload(const std::string &data)
{
    return boost::algorithm::starts_with(data, "xgcode 1.0");
}

} // namespace Slic3r
