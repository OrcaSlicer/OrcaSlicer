#include "SelectionClipboard.hpp"
#include "ClipboardTransfer.hpp"

#include "libslic3r/Config.hpp"
#include "libslic3r/EmbossShape.hpp"
#include "libslic3r/ExPolygonSerialize.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/ObjectID.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLA/SupportPoint.hpp"
#include "libslic3r/Slicing.hpp"
#include "libslic3r/TextConfiguration.hpp"
#include "libslic3r/TextureDisplacement.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleSelector.hpp"

#include <cereal/cereal.hpp>
#include <cereal/details/helpers.hpp>
#include <cereal/details/traits.hpp>
#include <cereal/types/array.hpp>
#include <cereal/types/optional.hpp>
#include <cereal/types/utility.hpp>
#include <cereal/types/variant.hpp>
#include <cereal/types/vector.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace Slic3r {
namespace {

constexpr std::string_view signature = "ORCASLC\x01";
constexpr size_t max_records = 65536;
constexpr size_t max_items = 16 * 1024 * 1024;

void require(bool valid)
{
    if (!valid)
        throw cereal::Exception("Invalid clipboard record");
}

// Use local archives so that cereal checks sizes before resizing even nested
// containers, without changing the serializers used by projects or Undo/Redo.
struct Writer : cereal::OutputArchive<Writer>
{
    Writer() : OutputArchive(this) {}
    std::string bytes{signature};

    void saveBinary(const void* data, size_t size)
    {
        require(size <= clipboard_payload_limit - bytes.size());
        bytes.append(static_cast<const char*>(data), size);
    }
};

struct Reader : cereal::InputArchive<Reader>
{
    explicit Reader(std::string_view data) : InputArchive(this), bytes(data) {}
    std::string_view bytes;
    // Charge container storage and model records across the whole selection.
    size_t budget = 2 * clipboard_payload_limit;
    bool nullable = false;

    void loadBinary(void* data, size_t size)
    {
        require(size <= bytes.size());
        std::memcpy(data, bytes.data(), size);
        bytes.remove_prefix(size);
    }

    void account(size_t count, size_t item_size)
    {
        require(count <= budget / item_size);
        budget -= count * item_size;
    }

    size_t count(size_t limit, size_t item_size, size_t min_bytes = 1)
    {
        cereal::size_type n;
        loadBinary(&n, sizeof(n));
        require(n <= limit && n <= bytes.size() / min_bytes);
        account(n, item_size);
        return n;
    }
};

} // namespace
} // namespace Slic3r

CEREAL_SETUP_ARCHIVE_TRAITS(Slic3r::Reader, Slic3r::Writer)

namespace Slic3r {
namespace {

template<class T> std::enable_if_t<std::is_arithmetic_v<T>> save(Writer& ar, const T& value)
{
    ar.saveBinary(&value, sizeof(value));
}

template<class T> std::enable_if_t<std::is_arithmetic_v<T>> load(Reader& ar, T& value)
{
    if constexpr (std::is_same_v<T, bool>)
        require(!ar.bytes.empty() && static_cast<unsigned char>(ar.bytes.front()) <= 1);
    ar.loadBinary(&value, sizeof(value));
    if constexpr (std::is_floating_point_v<T>)
        require(std::isfinite(value) || (ar.nullable && std::isnan(value)));
}

template<class Archive, class T> void serialize(Archive& ar, cereal::NameValuePair<T>& pair) { ar(pair.value); }
template<class T> void save(Writer& ar, const cereal::SizeTag<T>& tag) { ar(tag.size); }

template<class T> std::enable_if_t<std::is_same_v<T, std::string>> save(Writer& ar, const T& value)
{
    require(value.size() <= max_items);
    ar(cereal::size_type(value.size()));
    ar.saveBinary(value.data(), value.size());
}

void load(Reader& ar, std::string& value)
{
    const size_t n = ar.count(max_items, 1);
    value.assign(ar.bytes.data(), n);
    ar.bytes.remove_prefix(n);
}

template<class T, class A>
void load_vector(Reader& ar, std::vector<T, A>& values, size_t limit, size_t min_element_bytes = 1)
{
    values.resize(ar.count(limit, sizeof(T), min_element_bytes));
    for (auto& value : values)
        ar(value);
}

template<class T, class A> void load(Reader& ar, std::vector<T, A>& values)
{
    load_vector(ar, values, max_items);
}

void load(Reader& ar, std::vector<bool>& bits)
{
    const size_t n = ar.count(max_items, 1);
    bits.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        bool bit;
        ar(bit);
        bits.push_back(bit);
    }
}

// Match DynamicPrintConfig's cereal output, but validate the count and each
// ordinal before asking the definition to construct the typed option.
void load(Reader& ar, DynamicPrintConfig& config)
{
    size_t count;
    ar(count);
    const auto& definitions = print_config_def.by_serialization_key_ordinal;
    require(count <= definitions.size() && count <= ar.bytes.size() / sizeof(size_t));
    ar.account(count, sizeof(ConfigOptionString) + sizeof(std::string));
    for (size_t i = 0; i < count; ++i) {
        size_t ordinal;
        ar(ordinal);
        const auto& def = *definitions.at(ordinal);
        require(!config.has(def.opt_key));
        // load_option_from_archive passes a newly allocated option to the
        // archive. Take ownership before reading so truncated input cannot leak it.
        auto read = [&](auto& option) {
            config.set_key_value(def.opt_key, &option);
            ar.nullable = def.nullable;
            ar(option);
            ar.nullable = false;
        };
        def.load_option_from_archive(read);
    }
}

// Only the config value travels. Keep local model IDs and timestamps.
void config(Writer& ar, const ModelConfig& value)
{
    ar(value.get());
}

void config(Reader& ar, ModelConfig& value)
{
    DynamicPrintConfig data;
    ar(data);
    value.assign_config(std::move(data));
}

void ranges(Writer& ar, const t_layer_config_ranges& entries)
{
    ar(cereal::size_type(entries.size()));
    for (const auto& [range, value] : entries) {
        ar(range);
        config(ar, value);
    }
}

void ranges(Reader& ar, t_layer_config_ranges& entries)
{
    size_t count = ar.count(max_records, sizeof(t_layer_config_ranges::value_type), 2 * sizeof(double) + sizeof(cereal::size_type));
    while (count--) {
        t_layer_height_range range;
        ar(range);
        require(range.first >= 0 && range.second > range.first);
        auto [it, inserted] = entries.try_emplace(range);
        require(inserted);
        config(ar, it->second);
    }
}

void facets(Writer& ar, const FacetsAnnotation& value, size_t)
{
    ar(value.get_data().triangles_to_split, value.get_data().bitstream);
}

void facets(Reader& ar, FacetsAnnotation& value, size_t faces)
{
    TriangleSelector::TriangleSplittingData data;
    ar(data.triangles_to_split, data.bitstream);
    // Each mapping must start at a complete tree, in strictly increasing face order.
    int previous = -1, bit = 0;
    for (const auto& mapping : data.triangles_to_split) {
        require(mapping.triangle_idx > previous && size_t(mapping.triangle_idx) < faces && mapping.bitstream_start_idx == bit);
        previous = mapping.triangle_idx;
        for (int pending = 1; pending > 0; --pending) {
            int code;
            require(data.read_nibble(bit, code));
            if (int splits = code & 3)
                pending += splits + 1;
            else if (code == 12) {
                int state;
                require(data.read_nibble(bit, state) && (state != 15 || data.read_nibble(bit, state)));
            }
        }
    }
    require(size_t(bit) == data.bitstream.size() && (!bit || data.update_used_states(0)));
    value.set_data(std::move(data));
}

// An index first encountered in traversal order is followed by its mesh.
// Later uses, including painted modifiers, refer to the same allocation.
struct Meshes
{
    std::map<const TriangleMesh*, uint32_t> indices;
    std::vector<std::shared_ptr<const TriangleMesh>> loaded;

    void transfer(Writer& ar, const ModelVolume& volume)
    {
        const auto& mesh = volume.mesh();
        const auto [it, first] = indices.emplace(&mesh, indices.size());
        ar(it->second);
        if (first)
            ar(mesh.its.vertices, mesh.its.indices);
    }

    void transfer(Reader& ar, ModelVolume& volume)
    {
        uint32_t id;
        ar(id);
        if (id == loaded.size()) {
            indexed_triangle_set mesh;
            load_vector(ar, mesh.vertices, max_items, 3 * sizeof(float));
            load_vector(ar, mesh.indices, max_items, 3 * sizeof(int));
            for (const auto& face : mesh.indices)
                require(face.minCoeff() >= 0 && size_t(face.maxCoeff()) < mesh.vertices.size());
            loaded.push_back(std::make_shared<const TriangleMesh>(std::move(mesh)));
        }
        volume.set_mesh(loaded.at(id));
        if (volume.mesh().its.indices.size() > 1) {
            // A shared mesh still creates a hull for each volume.
            ar.account(volume.mesh().its.vertices.size(), sizeof(Vec3f));
            volume.calculate_convex_hull();
        }
    }
};

// Transform3d is loaded as a raw matrix by libslic3r, bypassing scalar checks.
void epilogue(Reader&, const Transform3d& value)
{
    const double det = value.linear().determinant();
    require(value.matrix().allFinite() && std::isfinite(det) && det != 0 &&
            value.matrix().row(3) == Transform3d::Identity().matrix().row(3));
}

template<class Archive, class T> void transform(Archive& ar, T& item)
{
    if constexpr (Archive::is_saving::value)
        ar(item.get_transformation());
    else {
        Geometry::Transformation value;
        ar(value);
        item.set_transformation(value);
    }
}

// SVG and texture serializers collapse an allocated empty buffer to nullptr.
template<class Archive, class T> void preserve_presence(Archive& ar, std::shared_ptr<T>& data)
{
    bool present = bool(data);
    ar(present);
    if constexpr (Archive::is_loading::value)
        if (present && !data)
            data = std::make_shared<T>();
}

template<class Archive> void volume_fields(Archive& ar, ModelVolume& volume)
{
    ar(volume.name, volume.source, volume.import_display_order, volume.painted_modifier_depth,
       volume.cut_info, volume.cut_info.is_from_upper);
    require(volume.source.object_idx >= -1 && volume.source.volume_idx >= -1 && volume.import_display_order >= -1);
    require(volume.painted_modifier_depth >= 0 && volume.cut_info.connector_type >= CutConnectorType::Plug &&
            volume.cut_info.connector_type <= CutConnectorType::Undef);
    if constexpr (Archive::is_saving::value)
        ar(volume.material_id());
    else {
        std::string id;
        ar(id);
        volume.set_material_id(id);
    }
    transform(ar, volume);
    config(ar, volume.config);
    const auto faces = volume.mesh().its.indices.size();
    facets(ar, volume.supported_facets, faces);
    facets(ar, volume.seam_facets, faces);
    facets(ar, volume.mmu_segmentation_facets, faces);
    facets(ar, volume.fuzzy_skin_facets, faces);
    facets(ar, volume.painted_modifier_facets, faces);
    for (int i = 0; i < TEXTURE_DISPLACEMENT_MAX_LAYERS; ++i)
        facets(ar, volume.texture_displacement_facet(i), faces);

    ar(volume.text_configuration, volume.emboss_shape);
    if (volume.text_configuration) {
        auto& font = volume.text_configuration->style.prop;
        const auto type = volume.text_configuration->style.type;
        require(type >= EmbossStyle::Type::undefined && type <= EmbossStyle::Type::file_path &&
                font.align.first >= FontProp::HorizontalAlign::left && font.align.first <= FontProp::HorizontalAlign::right &&
                font.align.second >= FontProp::VerticalAlign::top && font.align.second <= FontProp::VerticalAlign::bottom);
        ar(font.family, font.face_name, font.style, font.weight);
    }
    require(!volume.emboss_shape || volume.emboss_shape->scale > 0);
    if (volume.emboss_shape && volume.emboss_shape->svg_file)
        preserve_presence(ar, volume.emboss_shape->svg_file->file_data);
    if constexpr (Archive::is_loading::value) {
        load_vector(ar, volume.texture_displacement_layers, TEXTURE_DISPLACEMENT_MAX_LAYERS);
        ar(volume.texture_displacement_options);
        load_vector(ar, volume.texture_uv, 3 * faces, 2 * sizeof(float));
    } else
        ar(volume.texture_displacement_layers, volume.texture_displacement_options, volume.texture_uv);
    require(volume.texture_uv.empty() || volume.texture_uv.size() == 3 * faces);
    for (auto& layer : volume.texture_displacement_layers) {
        require(layer.slot >= 0 && size_t(layer.slot) < TEXTURE_DISPLACEMENT_MAX_LAYERS &&
                layer.tile_method >= TextureTileMethod::Repeat && layer.tile_method <= TextureTileMethod::MirroredRepeat &&
                layer.projection_method >= TextureProjectionMethod::Triplanar && layer.projection_method <= TextureProjectionMethod::ModelUV &&
                layer.blend_mode >= TextureBlendMode::Add && layer.blend_mode <= TextureBlendMode::Override);
        preserve_presence(ar, layer.image_data);
    }
}

template<class Archive, class T> size_t record_count(Archive& ar, const std::vector<T*>& records)
{
    size_t count = records.size();
    if constexpr (Archive::is_loading::value)
        count = ar.count(max_records, sizeof(T));
    else
        ar(cereal::size_type(count));
    require(count > 0 && count <= max_records);
    return count;
}

template<class Archive> void object_fields(Archive& ar, ModelObject& object, Meshes& meshes)
{
    ar(object.name, object.module_name, object.input_file, object.printable, object.auto_drop,
       object.origin_translation, object.sla_points_status, object.sla_support_points,
       object.sla_drain_holes, object.brim_points);
    require(object.sla_points_status >= sla::PointsStatus::NoPoints && object.sla_points_status <= sla::PointsStatus::UserModified);
    config(ar, object.config);
    ranges(ar, object.layer_config_ranges);
    auto profile = object.layer_height_profile.get();
    ar(profile);
    require(profile.size() % 2 == 0);
    if constexpr (Archive::is_loading::value)
        object.layer_height_profile.set(std::move(profile));

    const size_t instances = record_count(ar, object.instances);
    for (size_t i = 0; i < instances; ++i) {
        auto* instance = Archive::is_loading::value ? object.add_instance() : object.instances[i];
        transform(ar, *instance);
        ar(instance->printable);
        if constexpr (Archive::is_loading::value)
            instance->set_assemble_transformation(instance->get_transformation());
    }

    const size_t count = record_count(ar, object.volumes);
    std::map<ObjectID, int> indices;
    std::vector<int> hosts(count, -1);
    if constexpr (Archive::is_saving::value)
        for (size_t i = 0; i < count; ++i)
            indices.emplace(object.volumes[i]->id(), i);
    for (size_t i = 0; i < count; ++i) {
        ModelVolumeType type;
        if constexpr (Archive::is_saving::value) {
            const auto& volume = *object.volumes[i];
            type = volume.type();
            if (volume.is_painted_modifier())
                hosts[i] = indices.at(volume.painted_modifier_host);
        }
        ar(type, hosts[i]);
        require(type >= ModelVolumeType::MODEL_PART && type <= ModelVolumeType::PAINTED_MODIFIER);
        if constexpr (Archive::is_loading::value)
            object.add_volume(TriangleMesh{}, type, false);
        auto& volume = *object.volumes[i];
        meshes.transfer(ar, volume);
        volume_fields(ar, volume);
    }
    // Resolve forward references only after all local IDs have been created.
    if constexpr (Archive::is_loading::value) {
        for (size_t i = 0; i < count; ++i) {
            auto& volume = *object.volumes[i];
            if (volume.is_painted_modifier()) {
                const auto& host = *object.volumes.at(hosts[i]);
                require(host.is_model_part() && host.mesh_ptr() == volume.mesh_ptr());
                volume.painted_modifier_host = host.id();
            } else
                require(hosts[i] == -1);
        }
    }
    ar(object.imported_parts_hidden);
}

} // namespace

template<class Archive> void serialize(Archive& ar, ClipboardProcessSettings& settings)
{
    ar(settings.source);
    require(settings.source >= ClipboardProcessSettings::Level::Object &&
            settings.source <= ClipboardProcessSettings::Level::HeightRange);
    ar(settings.config);
}

template<class Archive> void serialize(Archive& ar, ClipboardHeightRanges& selection)
{
    ranges(ar, selection.ranges);
}

template<class Archive> void serialize(Archive& ar, ClipboardGeometry& selection)
{
    Meshes meshes;
    ar(selection.mode);
    const size_t count = record_count(ar, selection.model.objects);
    require(selection.mode == ClipboardGeometry::Mode::Objects || (selection.mode == ClipboardGeometry::Mode::Parts && count == 1));
    for (size_t i = 0; i < count; ++i) {
        auto* object = Archive::is_loading::value ? selection.model.add_object() : selection.model.objects[i];
        object_fields(ar, *object, meshes);
        if (selection.mode == ClipboardGeometry::Mode::Parts)
            require(object->instances.size() == 1);
    }
    // local_part_source belongs to the publishing process only.
}

std::optional<std::string> encode_selection_clipboard(const SelectionClipboard& selection)
{
    if (std::holds_alternative<std::monostate>(selection))
        return {};
    try {
        Writer ar;
        ar(selection);
        return std::move(ar.bytes);
    } catch (const std::exception&) {
        return {};
    }
}

std::optional<SelectionClipboard> decode_selection_clipboard(std::string_view bytes)
{
    if (bytes.size() > clipboard_payload_limit || bytes.substr(0, signature.size()) != signature)
        return {};
    try {
        Reader ar(bytes.substr(signature.size()));
        SelectionClipboard result;
        ar(result);
        require(ar.bytes.empty() && !std::holds_alternative<std::monostate>(result));
        return result;
    } catch (const std::exception&) {
        return {};
    }
}

} // namespace Slic3r
