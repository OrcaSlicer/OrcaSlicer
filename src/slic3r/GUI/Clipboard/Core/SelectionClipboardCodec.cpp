#include "SelectionClipboardCodec.hpp"

#include "libslic3r/Config.hpp"
#include "libslic3r/EmbossShape.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/TextConfiguration.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/ObjectID.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/TextureDisplacement.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "SelectionClipboard.hpp"
#include "libslic3r/Slicing.hpp"
#include "libslic3r/SLA/SupportPoint.hpp"
#include "libslic3r/SLA/Hollowing.hpp"
#include "libslic3r/BrimEarsPoint.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>
#include <Eigen/Core>

namespace Slic3r {
namespace {

constexpr std::string_view signature = "ORCASLC\x01";
constexpr uint32_t max_string = 16U * 1024U * 1024U;
constexpr uint32_t max_keys = 4096;
constexpr uint32_t max_ranges = 65536;
constexpr size_t max_bytes = 256U * 1024U * 1024U;

enum class Kind : uint8_t { Settings = 1, HeightRanges = 2, Geometry = 3 };

class InvalidClipboard : public std::runtime_error {
public:
    InvalidClipboard() : std::runtime_error("Invalid selection clipboard data") {}
};

class Writer
{
public:
    void byte(uint8_t value)
    {
        if (bytes.size() == max_bytes)
            throw InvalidClipboard();
        bytes.push_back(static_cast<char>(value));
    }

    template<class UInt> void integer(UInt value)
    {
        for (size_t i = 0; i < sizeof(UInt); ++i)
            byte(static_cast<uint8_t>(value >> (8 * i)));
    }

    void number(double value)
    {
        static_assert(sizeof(double) == sizeof(uint64_t) && std::numeric_limits<double>::is_iec559);
        uint64_t bits;
        if (!std::isfinite(value))
            throw InvalidClipboard();
        std::memcpy(&bits, &value, sizeof(bits));
        integer(bits);
    }

    void string(std::string_view value)
    {
        if (value.size() > max_string || value.size() + sizeof(uint32_t) > max_bytes - bytes.size())
            throw InvalidClipboard();
        integer(static_cast<uint32_t>(value.size()));
        bytes.append(value);
    }

    void count(size_t size, uint32_t max)
    {
        if (size > max)
            throw InvalidClipboard();
        integer(static_cast<uint32_t>(size));
    }

    std::string bytes{signature};
};

class Reader
{
public:
    explicit Reader(std::string_view data) : m_data(data) {}

    uint8_t byte()
    {
        if (m_data.empty())
            throw InvalidClipboard();
        const auto value = static_cast<uint8_t>(m_data.front());
        m_data.remove_prefix(1);
        return value;
    }

    template<class UInt> UInt integer()
    {
        UInt value = 0;
        for (size_t i = 0; i < sizeof(UInt); ++i)
            value |= static_cast<UInt>(byte()) << (8 * i);
        return value;
    }

    double number()
    {
        const auto bits = integer<uint64_t>();
        double value;
        std::memcpy(&value, &bits, sizeof(value));
        if (!std::isfinite(value))
            throw InvalidClipboard();
        return value;
    }

    uint32_t count(uint32_t max, size_t item_minimum)
    {
        const auto n = integer<uint32_t>();
        if (n > max || n > m_data.size() / item_minimum)
            throw InvalidClipboard();
        return n;
    }

    std::string string()
    {
        const auto size = count(max_string, 1);
        std::string value(m_data.substr(0, size));
        m_data.remove_prefix(size);
        return value;
    }

    bool empty() const { return m_data.empty(); }

private:
    std::string_view m_data;
};

void write_config(Writer& out, const DynamicPrintConfig& config)
{
    const auto keys = config.keys();
    out.count(keys.size(), max_keys);
    for (const auto& key : keys) {
        out.string(key);
        out.string(config.option(key)->serialize());
    }
}

DynamicPrintConfig read_config(Reader& in)
{
    DynamicPrintConfig config;
    const uint32_t count = in.count(max_keys, 2 * sizeof(uint32_t));
    for (uint32_t i = 0; i < count; ++i) {
        const std::string key = in.string();
        const std::string value = in.string();
        if (config.has(key))
            throw InvalidClipboard();
        ConfigOption* option = config.option(key, true);
        if (option == nullptr || !option->deserialize(value))
            throw InvalidClipboard();
    }
    return config;
}

void write_ranges(Writer& out, const t_layer_config_ranges& ranges)
{
    out.count(ranges.size(), max_ranges);
    for (const auto& [range, config] : ranges) {
        if (range.first < 0 || range.second <= range.first)
            throw InvalidClipboard();
        out.number(range.first);
        out.number(range.second);
        write_config(out, config.get());
    }
}

ClipboardHeightRanges read_ranges(Reader& in)
{
    ClipboardHeightRanges ranges;
    const uint32_t count = in.count(max_ranges, 2 * sizeof(uint64_t) + sizeof(uint32_t));
    for (uint32_t i = 0; i < count; ++i) {
        const auto first = in.number();
        const auto last = in.number();
        if (first < 0 || last <= first)
            throw InvalidClipboard();
        auto config = read_config(in);
        auto [it, inserted] = ranges.ranges.try_emplace({first, last});
        if (!inserted)
            throw InvalidClipboard();
        it->second.assign_config(std::move(config));
    }
    return ranges;
}


// Meshes are shared by parts and their painted modifiers. Use packet indices
// for those references and for painted hosts, then let Model create fresh IDs.
constexpr uint32_t max_mesh_items = 16U * 1024U * 1024U;
constexpr uint32_t max_objects = 65536;
constexpr uint32_t no_host = std::numeric_limits<uint32_t>::max();

template<class Derived> void write_point(Writer& out, const Eigen::MatrixBase<Derived>& point)
{
    for (Eigen::Index i = 0; i < point.size(); ++i)
        out.number(point(i));
}

template<class V> V read_point(Reader& in)
{
    V result;
    for (Eigen::Index i = 0; i < result.size(); ++i) {
        const double value = in.number();
        if (std::abs(value) > std::numeric_limits<typename V::Scalar>::max())
            throw InvalidClipboard();
        result(i) = static_cast<typename V::Scalar>(value);
    }
    return result;
}

void write_transform(Writer& out, const Geometry::Transformation& transform)
{
    const auto& matrix = transform.get_matrix().matrix();
    for (int col = 0; col < 4; ++col)
        for (int row = 0; row < 3; ++row)
            out.number(matrix(row, col));
}

Geometry::Transformation read_transform(Reader& in)
{
    Transform3d transform = Transform3d::Identity();
    for (int col = 0; col < 4; ++col)
        for (int row = 0; row < 3; ++row)
            transform.matrix()(row, col) = in.number();
    const double determinant = transform.linear().determinant();
    if (!std::isfinite(determinant) || determinant == 0)
        throw InvalidClipboard();
    return Geometry::Transformation(transform);
}

bool read_flag(Reader& in)
{
    const auto value = in.byte();
    if (value > 1)
        throw InvalidClipboard();
    return value == 1;
}

void write_mesh(Writer& out, const TriangleMesh& mesh)
{
    out.count(mesh.its.vertices.size(), max_mesh_items);
    for (const Vec3f& vertex : mesh.its.vertices)
        write_point(out, vertex);
    out.count(mesh.its.indices.size(), max_mesh_items);
    for (const auto& triangle : mesh.its.indices)
        for (int i = 0; i < 3; ++i)
            out.integer(static_cast<uint32_t>(triangle(i)));
}

std::shared_ptr<const TriangleMesh> read_mesh(Reader& in)
{
    indexed_triangle_set mesh;
    const auto vertices = in.count(max_mesh_items, 3 * sizeof(uint64_t));
    mesh.vertices.reserve(vertices);
    for (uint32_t i = 0; i < vertices; ++i)
        mesh.vertices.push_back(read_point<Vec3f>(in));
    const auto faces = in.count(max_mesh_items, 3 * sizeof(uint32_t));
    mesh.indices.resize(faces);
    for (auto& triangle : mesh.indices)
        for (int i = 0; i < 3; ++i) {
            const auto n = in.integer<uint32_t>();
            if (n >= vertices)
                throw InvalidClipboard();
            triangle(i) = static_cast<int>(n);
        }
    return std::make_shared<const TriangleMesh>(std::move(mesh));
}

void write_facets(Writer& out, const FacetsAnnotation& facets)
{
    const auto& data = facets.get_data();
    out.count(data.triangles_to_split.size(), max_mesh_items);
    for (const auto& mapping : data.triangles_to_split) {
        out.integer(static_cast<uint32_t>(mapping.triangle_idx));
        out.integer(static_cast<uint32_t>(mapping.bitstream_start_idx));
    }
    out.count(data.bitstream.size(), max_mesh_items);
    for (size_t i = 0; i < data.bitstream.size(); i += 8) {
        uint8_t value = 0;
        for (size_t j = 0; j < 8 && i + j < data.bitstream.size(); ++j)
            value |= static_cast<uint8_t>(data.bitstream[i + j] << j);
        out.byte(value);
    }
}

void read_facets(Reader& in, FacetsAnnotation& facets, size_t faces)
{
    TriangleSelector::TriangleSplittingData data;
    const uint32_t count = in.count(max_mesh_items, 2 * sizeof(uint32_t));
    if (count > faces)
        throw InvalidClipboard();
    for (uint32_t i = 0; i < count; ++i) {
        const auto face = in.integer<uint32_t>();
        const auto bit = in.integer<uint32_t>();
        if (face >= faces || bit >= max_mesh_items || bit % 4 != 0 ||
            (i == 0 ? bit != 0 : (face <= uint32_t(data.triangles_to_split.back().triangle_idx) ||
                               bit <= uint32_t(data.triangles_to_split.back().bitstream_start_idx))))
            throw InvalidClipboard();
        data.triangles_to_split.emplace_back(static_cast<int>(face), static_cast<int>(bit));
    }
    const auto bits = in.integer<uint32_t>();
    if (bits > max_mesh_items || (bits % 4 != 0) || ((bits == 0) != (count == 0)) ||
        (count != 0 && uint32_t(data.triangles_to_split.back().bitstream_start_idx) >= bits))
        throw InvalidClipboard();
    for (uint32_t i = 0; i < bits; i += 8) {
        const uint8_t value = in.byte();
        for (uint32_t j = 0; j < 8 && i + j < bits; ++j)
            data.bitstream.push_back((value & (1U << j)) != 0);
    }
    // Validate that each mapping begins and ends on a complete tree.
    // update_used_states also validates the split code and state encoding.
    uint32_t tree = 0;
    int bit = 0;
    for (; tree < count; ++tree) {
        if (bit != data.triangles_to_split[tree].bitstream_start_idx)
            throw InvalidClipboard();
        for (int pending = 1; pending > 0; --pending) {
            int code;
            if (!data.read_nibble(bit, code))
                throw InvalidClipboard();
            if (const int splits = code & 3; splits != 0)
                pending += splits + 1;
            else if (code == 12) {
                int state;
                if (!data.read_nibble(bit, state) || (state == 15 && !data.read_nibble(bit, state)))
                    throw InvalidClipboard();
            }
        }
    }
    if (uint32_t(bit) != bits || (count != 0 && !data.update_used_states(0)))
        throw InvalidClipboard();
    facets.set_data(std::move(data));
}


template<class T> void write_optional_number(Writer& out, const std::optional<T>& value)
{
    out.byte(value.has_value());
    if (value)
        out.number(*value);
}

template<class T> std::optional<T> read_optional_number(Reader& in)
{
    if (!read_flag(in))
        return {};
    const double value = in.number();
    if (value < std::numeric_limits<T>::lowest() || value > std::numeric_limits<T>::max() ||
        (std::numeric_limits<T>::is_integer && value != std::trunc(value)))
        throw InvalidClipboard();
    return static_cast<T>(value);
}

void write_text(Writer& out, const TextConfiguration& text)
{
    const auto& style = text.style;
    const auto& prop = style.prop;
    out.string(text.text);
    out.string(style.name);
    out.string(style.path);
    out.byte(static_cast<uint8_t>(style.type));
    out.number(prop.size_in_mm);
    out.byte(prop.per_glyph);
    out.byte(static_cast<uint8_t>(prop.align.first));
    out.byte(static_cast<uint8_t>(prop.align.second));
    write_optional_number(out, prop.char_gap);
    write_optional_number(out, prop.line_gap);
    write_optional_number(out, prop.boldness);
    write_optional_number(out, prop.skew);
    write_optional_number(out, prop.arc_radius);
    write_optional_number(out, prop.collection_number);
    for (const auto* value : {&prop.family, &prop.face_name, &prop.style, &prop.weight}) {
        out.byte(value->has_value());
        if (*value)
            out.string(**value);
    }
}

float read_float(Reader& in)
{
    const auto value = in.number();
    if (std::abs(value) > std::numeric_limits<float>::max())
        throw InvalidClipboard();
    return static_cast<float>(value);
}

TextConfiguration read_text(Reader& in)
{
    TextConfiguration text;
    auto& style = text.style;
    auto& prop = style.prop;
    text.text = in.string();
    style.name = in.string();
    style.path = in.string();
    const auto type = in.byte();
    if (type > static_cast<uint8_t>(EmbossStyle::Type::file_path))
        throw InvalidClipboard();
    style.type = static_cast<EmbossStyle::Type>(type);
    prop.size_in_mm = read_float(in);
    prop.per_glyph = read_flag(in);
    const auto horizontal = in.byte();
    const auto vertical = in.byte();
    if (horizontal > static_cast<uint8_t>(FontProp::HorizontalAlign::right) ||
        vertical > static_cast<uint8_t>(FontProp::VerticalAlign::bottom))
        throw InvalidClipboard();
    prop.align = {static_cast<FontProp::HorizontalAlign>(horizontal), static_cast<FontProp::VerticalAlign>(vertical)};
    prop.char_gap = read_optional_number<int>(in);
    prop.line_gap = read_optional_number<int>(in);
    prop.boldness = read_optional_number<float>(in);
    prop.skew = read_optional_number<float>(in);
    prop.arc_radius = read_optional_number<float>(in);
    prop.collection_number = read_optional_number<unsigned int>(in);
    for (auto* value : {&prop.family, &prop.face_name, &prop.style, &prop.weight})
        if (read_flag(in))
            *value = in.string();
    return text;
}

void write_polygon(Writer& out, const Polygon& polygon)
{
    out.count(polygon.points.size(), max_mesh_items);
    for (const Point& point : polygon.points) {
        out.number(static_cast<double>(point.x()));
        out.number(static_cast<double>(point.y()));
    }
}

Polygon read_polygon(Reader& in)
{
    Polygon polygon;
    const auto count = in.count(max_mesh_items, 2 * sizeof(uint64_t));
    polygon.points.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        const auto x = in.number();
        const auto y = in.number();
        constexpr double max_coordinate = 1e15;
        if (std::abs(x) > max_coordinate || std::abs(y) > max_coordinate)
            throw InvalidClipboard();
        polygon.points.emplace_back(static_cast<coord_t>(x), static_cast<coord_t>(y));
    }
    return polygon;
}

void write_expolygons(Writer& out, const ExPolygons& shapes)
{
    out.count(shapes.size(), max_mesh_items);
    for (const auto& shape : shapes) {
        write_polygon(out, shape.contour);
        out.count(shape.holes.size(), max_mesh_items);
        for (const auto& hole : shape.holes)
            write_polygon(out, hole);
    }
}

ExPolygons read_expolygons(Reader& in)
{
    ExPolygons result;
    const auto count = in.count(max_mesh_items, 2 * sizeof(uint32_t));
    for (uint32_t i = 0; i < count; ++i) {
        ExPolygon poly;
        poly.contour = read_polygon(in);
        const auto holes = in.count(max_mesh_items, sizeof(uint32_t));
        for (uint32_t j = 0; j < holes; ++j)
            poly.holes.push_back(read_polygon(in));
        result.push_back(std::move(poly));
    }
    return result;
}

void write_emboss(Writer& out, const EmbossShape& shape)
{
    out.number(shape.scale);
    out.number(shape.projection.depth);
    out.byte(shape.projection.use_surface);
    out.byte(shape.fix_3mf_tr.has_value());
    if (shape.fix_3mf_tr)
        write_transform(out, Geometry::Transformation(*shape.fix_3mf_tr));
    out.count(shape.shapes_with_ids.size(), max_mesh_items);
    for (const auto& part : shape.shapes_with_ids) {
        out.integer(static_cast<uint32_t>(part.id));
        out.byte(part.is_healed);
        write_expolygons(out, part.expoly);
    }
    out.byte(shape.final_shape.is_healed);
    write_expolygons(out, shape.final_shape.expolygons);
    out.byte(shape.svg_file.has_value());
    if (shape.svg_file) {
        const auto& file = *shape.svg_file;
        out.string(file.path);
        out.string(file.path_in_3mf);
        out.byte(bool(file.file_data));
        if (file.file_data)
            out.string(*file.file_data);
    }
}

EmbossShape read_emboss(Reader& in)
{
    EmbossShape shape{};
    shape.scale = in.number();
    if (shape.scale <= 0)
        throw InvalidClipboard();
    shape.projection.depth = in.number();
    shape.projection.use_surface = read_flag(in);
    if (read_flag(in))
        shape.fix_3mf_tr = read_transform(in).get_matrix();
    const auto count = in.count(max_mesh_items, 2 * sizeof(uint32_t) + 1);
    for (uint32_t i = 0; i < count; ++i) {
        const auto id = in.integer<uint32_t>();
        const bool healed = read_flag(in);
        shape.shapes_with_ids.push_back({id, read_expolygons(in), healed});
    }
    shape.final_shape.is_healed = read_flag(in);
    shape.final_shape.expolygons = read_expolygons(in);
    if (read_flag(in)) {
        EmbossShape::SvgFile file{};
        file.path = in.string();
        file.path_in_3mf = in.string();
        if (read_flag(in))
            file.file_data = std::make_shared<std::string>(in.string());
        shape.svg_file = std::move(file);
    }
    return shape;
}

bool shallow_json(std::string_view text)
{
    int depth = 0;
    bool quoted = false;
    bool escaped = false;
    for (const char ch : text) {
        if (quoted) {
            if (escaped)
                escaped = false;
            else if (ch == '\\')
                escaped = true;
            else if (ch == '"')
                quoted = false;
        } else if (ch == '"') {
            quoted = true;
        } else if (ch == '[' || ch == '{') {
            if (++depth > 24)
                return false;
        } else if ((ch == ']' || ch == '}') && --depth < 0) {
            return false;
        }
    }
    return !quoted && depth == 0;
}

void write_texture(Writer& out, const ModelVolume& volume)
{
    out.string(texture_displacement_layers_to_json(volume.texture_displacement_layers, volume.texture_displacement_options));
    for (const auto& layer : volume.texture_displacement_layers) {
        const auto& image = layer.image_data;
        out.byte(bool(image));
        if (image)
            out.string({reinterpret_cast<const char*>(image->data()), image->size()});
    }
    out.count(volume.texture_uv.size(), 3 * max_mesh_items);
    for (const auto& uv : volume.texture_uv)
        write_point(out, uv);
}

void read_texture(Reader& in, ModelVolume& volume)
{
    const auto json = in.string();
    if (!shallow_json(json) ||
        !texture_displacement_layers_from_json(json, volume.texture_displacement_layers, volume.texture_displacement_options) ||
        volume.texture_displacement_layers.size() > TEXTURE_DISPLACEMENT_MAX_LAYERS)
        throw InvalidClipboard();
    for (auto& layer : volume.texture_displacement_layers)
        if (read_flag(in)) {
            const auto image = in.string();
            layer.image_data = std::make_shared<std::vector<unsigned char>>(image.begin(), image.end());
        }
    const auto count = in.count(3 * max_mesh_items, 2 * sizeof(uint64_t));
    if (count != 0 && count != 3 * volume.mesh().its.indices.size())
        throw InvalidClipboard();
    volume.texture_uv.reserve(count);
    for (uint32_t i = 0; i < count; ++i)
        volume.texture_uv.push_back(read_point<Vec2f>(in));
}

using MeshIndices = std::map<const TriangleMesh*, uint32_t>;
using ClipboardMeshes = std::vector<std::shared_ptr<const TriangleMesh>>;

void write_volume(Writer& out, const ModelVolume& volume, const MeshIndices& meshes, uint32_t host)
{
    out.integer(meshes.at(volume.mesh_ptr().get()));
    out.integer(host);
    out.byte(static_cast<uint8_t>(volume.type()));
    out.string(volume.name);
    out.string(volume.material_id());
    out.string(volume.source.input_file);
    out.number(volume.source.object_idx);
    out.number(volume.source.volume_idx);
    out.number(volume.import_display_order);
    write_point(out, volume.source.mesh_offset);
    write_transform(out, volume.source.transform);
    out.byte(volume.source.is_converted_from_inches);
    out.byte(volume.source.is_converted_from_meters);
    out.byte(volume.source.is_from_builtin_objects);
    write_transform(out, volume.get_transformation());
    write_config(out, volume.config.get());
    out.number(volume.painted_modifier_depth);
    out.byte(volume.cut_info.is_from_upper);
    out.byte(volume.cut_info.is_connector);
    out.byte(volume.cut_info.is_processed);
    out.byte(static_cast<uint8_t>(volume.cut_info.connector_type));
    out.number(volume.cut_info.radius_tolerance);
    out.number(volume.cut_info.height_tolerance);
    write_facets(out, volume.supported_facets);
    write_facets(out, volume.seam_facets);
    write_facets(out, volume.mmu_segmentation_facets);
    write_facets(out, volume.fuzzy_skin_facets);
    write_facets(out, volume.painted_modifier_facets);
    for (size_t i = 0; i < TEXTURE_DISPLACEMENT_MAX_LAYERS; ++i)
        write_facets(out, volume.texture_displacement_facet(static_cast<int>(i)));
    out.byte(volume.text_configuration.has_value());
    if (volume.text_configuration)
        write_text(out, *volume.text_configuration);
    out.byte(volume.emboss_shape.has_value());
    if (volume.emboss_shape)
        write_emboss(out, *volume.emboss_shape);
    write_texture(out, volume);
}

int read_index(Reader& in)
{
    const double value = in.number();
    if (value < -1 || value > std::numeric_limits<int>::max() || std::trunc(value) != value)
        throw InvalidClipboard();
    return static_cast<int>(value);
}

uint32_t read_volume(Reader& in, ModelObject& object, ClipboardMeshes& meshes)
{
    const auto mesh = in.integer<uint32_t>();
    const auto host = in.integer<uint32_t>();
    const auto type = in.byte();
    if (mesh >= meshes.size() || type > static_cast<uint8_t>(ModelVolumeType::PAINTED_MODIFIER))
        throw InvalidClipboard();

    auto& volume = *object.add_volume(TriangleMesh{}, static_cast<ModelVolumeType>(type), false);
    volume.set_mesh(meshes[mesh]);
    volume.name = in.string();
    volume.set_material_id(in.string());
    volume.source.input_file = in.string();
    volume.source.object_idx = read_index(in);
    volume.source.volume_idx = read_index(in);
    volume.import_display_order = read_index(in);
    volume.source.mesh_offset = read_point<Vec3d>(in);
    volume.source.transform = read_transform(in);
    volume.source.is_converted_from_inches = read_flag(in);
    volume.source.is_converted_from_meters = read_flag(in);
    volume.source.is_from_builtin_objects = read_flag(in);
    volume.set_transformation(read_transform(in));
    volume.config.assign_config(read_config(in));
    const auto depth = in.number();
    if (depth < 0 || depth > std::numeric_limits<float>::max())
        throw InvalidClipboard();
    volume.painted_modifier_depth = static_cast<float>(depth);
    volume.cut_info.is_from_upper = read_flag(in);
    volume.cut_info.is_connector = read_flag(in);
    volume.cut_info.is_processed = read_flag(in);
    const auto connector = in.byte();
    if (connector > static_cast<uint8_t>(CutConnectorType::Undef))
        throw InvalidClipboard();
    volume.cut_info.connector_type = static_cast<CutConnectorType>(connector);
    volume.cut_info.radius_tolerance = read_float(in);
    volume.cut_info.height_tolerance = read_float(in);
    const auto faces = volume.mesh().its.indices.size();
    if (faces > 1)
        volume.calculate_convex_hull();
    read_facets(in, volume.supported_facets, faces);
    read_facets(in, volume.seam_facets, faces);
    read_facets(in, volume.mmu_segmentation_facets, faces);
    read_facets(in, volume.fuzzy_skin_facets, faces);
    read_facets(in, volume.painted_modifier_facets, faces);
    for (size_t i = 0; i < TEXTURE_DISPLACEMENT_MAX_LAYERS; ++i)
        read_facets(in, volume.texture_displacement_facet(static_cast<int>(i)), faces);
    if (read_flag(in))
        volume.text_configuration = read_text(in);
    if (read_flag(in))
        volume.emboss_shape = read_emboss(in);
    read_texture(in, volume);
    return host;
}


void write_sla(Writer& out, const ModelObject& object)
{
    out.byte(static_cast<uint8_t>(object.sla_points_status));
    out.count(object.sla_support_points.size(), max_mesh_items);
    for (const auto& point : object.sla_support_points) {
        write_point(out, point.pos);
        out.number(point.head_front_radius);
        out.byte(point.is_new_island);
    }
    out.count(object.sla_drain_holes.size(), max_mesh_items);
    for (const auto& hole : object.sla_drain_holes) {
        write_point(out, hole.pos);
        write_point(out, hole.normal);
        out.number(hole.radius);
        out.number(hole.height);
        out.byte(hole.failed);
    }
}

void read_sla(Reader& in, ModelObject& object)
{
    const auto status = in.byte();
    if (status > static_cast<uint8_t>(sla::PointsStatus::UserModified))
        throw InvalidClipboard();
    object.sla_points_status = static_cast<sla::PointsStatus>(status);
    const auto points = in.count(max_mesh_items, 4 * sizeof(uint64_t) + 1);
    for (uint32_t i = 0; i < points; ++i) {
        const auto pos = read_point<Vec3f>(in);
        const auto radius = read_float(in);
        const bool new_island = read_flag(in);
        object.sla_support_points.emplace_back(pos, radius, new_island);
    }
    const auto holes = in.count(max_mesh_items, 8 * sizeof(uint64_t) + 1);
    for (uint32_t i = 0; i < holes; ++i) {
        const auto pos = read_point<Vec3f>(in);
        const auto normal = read_point<Vec3f>(in);
        const auto radius = read_float(in);
        const auto height = read_float(in);
        const bool failed = read_flag(in);
        object.sla_drain_holes.emplace_back(pos, normal, radius, height, failed);
    }
}

void write_object(Writer& out, const ModelObject& object, const MeshIndices& meshes)
{
    write_sla(out, object);
    out.string(object.name);
    out.string(object.module_name);
    out.string(object.input_file);
    out.byte(object.printable);
    out.byte(object.auto_drop);
    out.byte(object.imported_parts_hidden);
    write_point(out, object.origin_translation);
    write_config(out, object.config.get());
    write_ranges(out, object.layer_config_ranges);

    const auto profile = object.layer_height_profile.get();
    out.count(profile.size(), max_mesh_items);
    for (const double value : profile)
        out.number(value);
    out.count(object.brim_points.size(), max_mesh_items);
    for (const auto& point : object.brim_points) {
        write_point(out, point.pos);
        out.number(point.head_front_radius);
    }

    out.count(object.instances.size(), max_objects);
    for (const ModelInstance* instance : object.instances) {
        write_transform(out, instance->get_transformation());
        out.byte(instance->printable);
    }

    out.count(object.volumes.size(), max_objects);
    std::map<ObjectID, uint32_t> volume_indices;
    for (uint32_t i = 0; i < object.volumes.size(); ++i)
        volume_indices.emplace(object.volumes[i]->id(), i);
    for (const ModelVolume* volume : object.volumes) {
        uint32_t host = no_host;
        if (volume->is_painted_modifier()) {
            const auto it = volume_indices.find(volume->painted_modifier_host);
            if (it == volume_indices.end())
                throw InvalidClipboard();
            host = it->second;
        }
        write_volume(out, *volume, meshes, host);
    }
}

void read_object(Reader& in, ModelObject& object, ClipboardMeshes& meshes)
{
    read_sla(in, object);
    object.name = in.string();
    object.module_name = in.string();
    object.input_file = in.string();
    object.printable = read_flag(in);
    object.auto_drop = read_flag(in);
    const bool hide_parts = read_flag(in);
    object.origin_translation = read_point<Vec3d>(in);
    object.config.assign_config(read_config(in));
    object.layer_config_ranges = read_ranges(in).ranges;

    const auto heights = in.count(max_mesh_items, sizeof(uint64_t));
    if (heights % 2 != 0)
        throw InvalidClipboard();
    std::vector<coordf_t> profile;
    profile.reserve(heights);
    for (uint32_t i = 0; i < heights; ++i)
        profile.push_back(in.number());
    object.layer_height_profile.set(std::move(profile));

    const auto brims = in.count(max_mesh_items, 4 * sizeof(uint64_t));
    object.brim_points.reserve(brims);
    for (uint32_t i = 0; i < brims; ++i) {
        const auto point = read_point<Vec3f>(in);
        const auto radius = in.number();
        if (radius < 0 || radius > std::numeric_limits<float>::max())
            throw InvalidClipboard();
        object.brim_points.emplace_back(point, static_cast<float>(radius));
    }

    const auto instances = in.count(max_objects, 12 * sizeof(uint64_t) + 1);
    const auto min_volume_size = 2 * sizeof(uint32_t) + 1;
    for (uint32_t i = 0; i < instances; ++i) {
        auto* instance = object.add_instance();
        instance->set_transformation(read_transform(in));
        instance->set_assemble_transformation(instance->get_transformation());
        instance->printable = read_flag(in);
    }
    const auto volumes = in.count(max_objects, min_volume_size);
    if (instances == 0 || volumes == 0)
        throw InvalidClipboard();
    std::vector<uint32_t> hosts;
    for (uint32_t i = 0; i < volumes; ++i)
        hosts.push_back(read_volume(in, object, meshes));

    for (uint32_t i = 0; i < volumes; ++i) {
        ModelVolume& volume = *object.volumes[i];
        const auto host = hosts[i];
        if (volume.is_painted_modifier()) {
            if (host >= volumes || !object.volumes[host]->is_model_part() ||
                object.volumes[host]->mesh_ptr() != volume.mesh_ptr())
                throw InvalidClipboard();
            volume.painted_modifier_host = object.volumes[host]->id();
        } else if (host != no_host) {
            throw InvalidClipboard();
        }
    }
    object.imported_parts_hidden = hide_parts;
}

void write_geometry(Writer& out, const ClipboardGeometry& geometry)
{
    out.byte(static_cast<uint8_t>(geometry.mode));
    MeshIndices meshes;
    std::vector<const TriangleMesh*> ordered_meshes;
    for (const ModelObject* object : geometry.model.objects)
        for (const ModelVolume* volume : object->volumes) {
            const auto* mesh = volume->mesh_ptr().get();
            const auto index = static_cast<uint32_t>(ordered_meshes.size());
            if (meshes.emplace(mesh, index).second)
                ordered_meshes.push_back(mesh);
        }
    out.count(ordered_meshes.size(), max_objects);
    for (const TriangleMesh* mesh : ordered_meshes)
        write_mesh(out, *mesh);

    out.count(geometry.model.objects.size(), max_objects);
    for (const ModelObject* object : geometry.model.objects)
        write_object(out, *object, meshes);
}

ClipboardGeometry read_geometry(Reader& in)
{
    const auto mode = in.byte();
    if (mode > static_cast<uint8_t>(ClipboardGeometry::Mode::Parts))
        throw InvalidClipboard();
    ClipboardGeometry result{static_cast<ClipboardGeometry::Mode>(mode), {}, {}};
    ClipboardMeshes meshes;
    const auto mesh_count = in.count(max_objects, 2 * sizeof(uint32_t));
    for (uint32_t i = 0; i < mesh_count; ++i)
        meshes.push_back(read_mesh(in));
    const auto object_count = in.count(max_objects, 3 * sizeof(uint32_t));
    if (object_count == 0 || (result.mode == ClipboardGeometry::Mode::Parts && object_count != 1))
        throw InvalidClipboard();
    for (uint32_t i = 0; i < object_count; ++i)
        read_object(in, *result.model.add_object(), meshes);
    if (result.mode == ClipboardGeometry::Mode::Parts && result.model.objects.front()->instances.size() != 1)
        throw InvalidClipboard();
    return result;
}

} // namespace

std::optional<std::string> encode_selection_clipboard(const SelectionClipboard& selection)
{
    try {
        Writer out;
        if (const auto* settings = std::get_if<ClipboardProcessSettings>(&selection)) {
            out.byte(static_cast<uint8_t>(Kind::Settings));
            out.byte(static_cast<uint8_t>(settings->source));
            write_config(out, settings->config);
        } else if (const auto* ranges = std::get_if<ClipboardHeightRanges>(&selection)) {
            out.byte(static_cast<uint8_t>(Kind::HeightRanges));
            write_ranges(out, ranges->ranges);
        } else if (const auto* geometry = std::get_if<ClipboardGeometry>(&selection)) {
            out.byte(static_cast<uint8_t>(Kind::Geometry));
            write_geometry(out, *geometry);
        } else {
            return std::nullopt;
        }
        return std::move(out.bytes);
    } catch (const InvalidClipboard&) {
        return std::nullopt;
    }
}

std::optional<SelectionClipboard> decode_selection_clipboard(std::string_view bytes)
{
    if (bytes.size() < signature.size() || bytes.size() > max_bytes || bytes.substr(0, signature.size()) != signature)
        return std::nullopt;
    try {
        Reader in(bytes.substr(signature.size()));
        SelectionClipboard result;
        switch (static_cast<Kind>(in.byte())) {
        case Kind::Settings: {
            const auto source = in.byte();
            if (source > static_cast<uint8_t>(ClipboardProcessSettings::Level::HeightRange))
                return std::nullopt;
            result = ClipboardProcessSettings{static_cast<ClipboardProcessSettings::Level>(source), read_config(in)};
            break;
        }
        case Kind::HeightRanges:
            result = read_ranges(in);
            break;
        case Kind::Geometry:
            result = read_geometry(in);
            break;
        default:
            return std::nullopt;
        }
        return in.empty() ? std::optional<SelectionClipboard>(std::move(result)) : std::nullopt;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

} // namespace Slic3r
