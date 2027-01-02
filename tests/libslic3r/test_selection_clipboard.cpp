#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/EmbossShape.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/SLA/SupportPoint.hpp"
#include "libslic3r/TextureDisplacement.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/Clipboard/Core/SelectionClipboard.hpp"
#include "slic3r/GUI/Clipboard/Core/SelectionClipboardApply.hpp"

using namespace Slic3r;

TEST_CASE("A selection clipboard round trips typed process overrides", "[SelectionClipboard]")
{
    ClipboardProcessSettings settings{ClipboardProcessSettings::Level::Part, {}};
    settings.config.set_deserialize_strict("wall_loops", "4");
    settings.config.set_deserialize_strict("sparse_infill_density", "27%");
    settings.config.set_deserialize_strict("extruder", "0");
    settings.config.set_key_value("extruder_nozzle_diameter", new ConfigOptionFloats());
    settings.config.set_deserialize_strict("filament_retraction_length", "nil,0.5");
    const auto encoded = encode_selection_clipboard(settings);
    REQUIRE(encoded);
    const auto decoded = decode_selection_clipboard(*encoded);
    REQUIRE(decoded);
    REQUIRE(std::holds_alternative<ClipboardProcessSettings>(*decoded));
    const auto& result = std::get<ClipboardProcessSettings>(*decoded);
    CHECK(result.source == ClipboardProcessSettings::Level::Part);
    CHECK(result.config == settings.config);
    CHECK(result.config.opt_serialize("extruder_nozzle_diameter").empty());
    CHECK(result.config.opt_serialize("filament_retraction_length") == "nil,0.5");
    CHECK_FALSE(result.config.has("layer_height"));
}

TEST_CASE("A selection clipboard preserves the selected height ranges", "[SelectionClipboard]")
{
    ClipboardHeightRanges source;
    source.ranges[{1.125, 4.625}].set_key_value("layer_height", new ConfigOptionFloat(0.125));
    source.ranges[{8.0, 10.0}].set_key_value("extruder", new ConfigOptionInt(3));
    const auto encoded = encode_selection_clipboard(source);
    REQUIRE(encoded);
    const auto decoded = decode_selection_clipboard(*encoded);
    REQUIRE(decoded);
    REQUIRE(std::holds_alternative<ClipboardHeightRanges>(*decoded));
    const auto& result = std::get<ClipboardHeightRanges>(*decoded);
    REQUIRE(result.ranges.size() == 2);
    CHECK_THAT(result.ranges.at({1.125, 4.625}).get().opt_float("layer_height"), Catch::Matchers::WithinAbs(0.125, 1e-12));
    CHECK(result.ranges.at({8.0, 10.0}).get().opt_int("extruder") == 3);
}

TEST_CASE("A selection clipboard rejects incomplete or invalid data", "[SelectionClipboard]")
{
    ClipboardProcessSettings settings{ClipboardProcessSettings::Level::Object, {}};
    settings.config.set_deserialize_strict("wall_loops", "4");
    const auto encoded = encode_selection_clipboard(settings);
    REQUIRE(encoded);
    for (size_t len = 0; len < encoded->size(); ++len)
        CHECK_FALSE(decode_selection_clipboard(std::string_view(*encoded).substr(0, len)));
    CHECK_FALSE(decode_selection_clipboard(*encoded + 'x'));
    // The eight-byte signature precedes the variant index, settings level and option count.
    auto wrong_version = *encoded;
    wrong_version[7] = 2;
    CHECK_FALSE(decode_selection_clipboard(wrong_version));
    auto wrong_kind = *encoded;
    wrong_kind[8] = 100;
    CHECK_FALSE(decode_selection_clipboard(wrong_kind));
    auto wrong_level = *encoded;
    wrong_level[12] = 10;
    CHECK_FALSE(decode_selection_clipboard(wrong_level));
    auto invalid_count = *encoded;
    invalid_count.replace(16, sizeof(size_t), sizeof(size_t), static_cast<char>(0xff));
    CHECK_FALSE(decode_selection_clipboard(invalid_count));
    auto invalid_key = *encoded;
    invalid_key.replace(16 + sizeof(size_t), sizeof(size_t), sizeof(size_t), '\0');
    CHECK_FALSE(decode_selection_clipboard(invalid_key));

    auto duplicate = *encoded;
    duplicate[16] = 2;
    duplicate += encoded->substr(16 + sizeof(size_t));
    CHECK_FALSE(decode_selection_clipboard(duplicate));
}

TEST_CASE("Geometry clipboard rebuilds the selected objects and remaps painted hosts", "[SelectionClipboard]")
{
    ClipboardGeometry source{ClipboardGeometry::Mode::Objects, {}, {}};
    auto& object = *source.model.add_object();
    object.name = "Assembly";
    object.auto_drop = false;
    object.layer_height_profile.set({0., 0.1, 10., 0.2});
    object.sla_points_status = sla::PointsStatus::UserModified;
    object.sla_support_points.emplace_back(Vec3f(1.f, 2.f, 3.f), 0.5f, true);
    object.brim_points.emplace_back(Vec3f(2.f, 3.f, 0.f), 2.f);
    object.add_instance()->set_offset({15., 25., 3.});
    object.add_instance()->set_offset({45., 20., 3.});
    auto* host = object.add_volume(TriangleMesh(its_make_cube(4., 6., 10.)));
    host->name = "Host";
    host->cut_info.is_from_upper = false;
    host->seam_facets.set_triangle_from_string(0, "4");
    host->texture_uv.assign(host->mesh().its.indices.size() * 3, Vec2f(0.25f, 0.75f));
    TextureDisplacementLayer layer;
    layer.slot = 2;
    layer.name = "Embedded texture";
    layer.image_data = std::make_shared<std::vector<unsigned char>>(std::initializer_list<unsigned char>{0, 1, 255});
    host->texture_displacement_layers.push_back(layer);
    host->texture_displacement_facet(2).set_triangle_from_string(0, "4");

    auto* paint = object.add_volume_with_shared_mesh(*host, ModelVolumeType::PAINTED_MODIFIER);
    paint->painted_modifier_host = host->id();
    paint->painted_modifier_facets.set_triangle_from_string(1, "8");
    paint->config.set_key_value("wall_loops", new ConfigOptionInt(7));

    auto* text = object.add_volume(TriangleMesh(its_make_cube(1., 2., 1.)));
    text->text_configuration.emplace().text = "Editable label";
    text->text_configuration->style.prop.arc_radius = 32.f;
    text->text_configuration->style.prop.family = "Test Family";
    text->text_configuration->style.prop.weight = "Bold";
    EmbossShape shape{};
    shape.final_shape.is_healed = true;
    shape.svg_file = EmbossShape::SvgFile{"label.svg", "Metadata/label.svg", nullptr,
                                        std::make_shared<std::string>("<svg/>")};
    text->emboss_shape = std::move(shape);

    const auto encoded = encode_selection_clipboard(source);
    REQUIRE(encoded);
    const auto decoded = decode_selection_clipboard(*encoded);
    REQUIRE(decoded);
    const auto& geometry = std::get<ClipboardGeometry>(*decoded);
    REQUIRE(geometry.model.objects.size() == 1);
    const auto& paste = *geometry.model.objects.front();
    REQUIRE(paste.instances.size() == 2);
    REQUIRE(paste.volumes.size() == 3);
    CHECK(paste.id() != object.id());
    CHECK(paste.name == object.name);
    CHECK_FALSE(paste.auto_drop);
    CHECK(paste.instances[1]->get_offset().isApprox(object.instances[1]->get_offset()));
    CHECK(paste.layer_height_profile.get() == object.layer_height_profile.get());
    CHECK(paste.sla_support_points == object.sla_support_points);
    CHECK(paste.brim_points == object.brim_points);
    const auto& placed_host = *paste.volumes[0];
    const auto& placed_paint = *paste.volumes[1];
    const auto& placed_text = *paste.volumes[2];
    CHECK(placed_host.id() != host->id());
    CHECK_FALSE(placed_host.cut_info.is_from_upper);
    CHECK(placed_paint.painted_modifier_host == placed_host.id());
    CHECK(placed_paint.mesh_ptr() == placed_host.mesh_ptr());
    CHECK(placed_host.mesh().its.indices == host->mesh().its.indices);
    CHECK(placed_host.seam_facets.equals(host->seam_facets));
    CHECK(placed_paint.painted_modifier_facets.equals(paint->painted_modifier_facets));
    CHECK(placed_host.texture_uv == host->texture_uv);
    REQUIRE(placed_host.texture_displacement_layers.size() == 1);
    CHECK(placed_host.texture_displacement_layers.front().slot == 2);
    CHECK(*placed_host.texture_displacement_layers.front().image_data == *layer.image_data);
    REQUIRE(placed_text.text_configuration);
    CHECK(placed_text.text_configuration->text == text->text_configuration->text);
    CHECK(placed_text.text_configuration->style.prop.arc_radius.has_value());
    CHECK(placed_text.text_configuration->style.prop.family == "Test Family");
    CHECK(placed_text.text_configuration->style.prop.weight == "Bold");
    REQUIRE(placed_text.emboss_shape);
    REQUIRE(placed_text.emboss_shape->svg_file);
    CHECK(placed_text.emboss_shape->svg_file->path == "label.svg");
    CHECK(placed_text.emboss_shape->svg_file->path_in_3mf == "Metadata/label.svg");
    REQUIRE(placed_text.emboss_shape->svg_file->file_data);
    CHECK(*placed_text.emboss_shape->svg_file->file_data == "<svg/>");
    CHECK_FALSE(decode_selection_clipboard(std::string_view(*encoded).substr(0, encoded->size() - 1)));

    // Empty but present data must stay distinguishable from missing assets.
    host->texture_displacement_layers.front().image_data->clear();
    text->emboss_shape->svg_file->file_data->clear();
    const auto empty_bytes = encode_selection_clipboard(source);
    REQUIRE(empty_bytes);
    const auto empty_copy = decode_selection_clipboard(*empty_bytes);
    REQUIRE(empty_copy);
    const auto& volumes = std::get<ClipboardGeometry>(*empty_copy).model.objects.front()->volumes;
    REQUIRE(volumes.at(0)->texture_displacement_layers.at(0).image_data);
    CHECK(volumes.at(0)->texture_displacement_layers.at(0).image_data->empty());
    REQUIRE(volumes.at(2)->emboss_shape->svg_file->file_data);
    CHECK(volumes.at(2)->emboss_shape->svg_file->file_data->empty());
}

TEST_CASE("Part transfers resolve forward host references and reject invalid mesh links", "[SelectionClipboard]")
{
    ClipboardGeometry selection{ClipboardGeometry::Mode::Parts, {}, {}};
    auto* object = selection.model.add_object();
    object->add_instance();
    auto* host = object->add_volume(make_cube(2, 3, 4));
    host->name = "Shared mesh host";
    auto* paint = object->add_painted_modifier(*host);
    paint->painted_modifier_facets.set_triangle_from_string(1, "8");
    std::swap(object->volumes[0], object->volumes[1]);

    const auto bytes = encode_selection_clipboard(selection);
    REQUIRE(bytes);
    const auto decoded = decode_selection_clipboard(*bytes);
    REQUIRE(decoded);
    const auto& volumes = std::get<ClipboardGeometry>(*decoded).model.objects.front()->volumes;
    REQUIRE(volumes.size() == 2);
    CHECK(volumes[0]->mesh_ptr() == volumes[1]->mesh_ptr());
    CHECK(volumes[0]->painted_modifier_host == volumes[1]->id());
    CHECK(volumes[1]->id() != host->id());

    // The second record reuses a mesh. Its two indices precede the length-prefixed name.
    const size_t name = bytes->find(host->name);
    REQUIRE(name != std::string::npos);
    const size_t mesh = name - sizeof(uint64_t) - sizeof(uint32_t);
    auto corrupt = *bytes;
    corrupt.at(mesh) = 42;
    CHECK_FALSE(decode_selection_clipboard(corrupt));
    corrupt = *bytes;
    corrupt.replace(mesh - sizeof(int), sizeof(int), sizeof(int), '\0');
    CHECK_FALSE(decode_selection_clipboard(corrupt));

    paint->painted_modifier_host = paint->id();
    const auto self_link = encode_selection_clipboard(selection);
    REQUIRE(self_link);
    CHECK_FALSE(decode_selection_clipboard(*self_link));
}

TEST_CASE("Geometry decoding bounds nested containers and checks the transformation and painted faces", "[SelectionClipboard]")
{
    ClipboardGeometry selection{ClipboardGeometry::Mode::Objects, {}, {}};
    auto* object = selection.model.add_object();
    auto* instance = object->add_instance();
    auto* volume = object->add_volume(make_cube(2, 3, 4));
    volume->name = "Part name";
    volume->source.input_file = "source.3mf";
    volume->seam_facets.set_triangle_from_string(0, "4");
    const auto bytes = encode_selection_clipboard(selection);
    REQUIRE(bytes);
    const auto name = bytes->find(volume->name);
    REQUIRE(name != std::string::npos);
    auto corrupt = *bytes;
    corrupt.replace(name - sizeof(uint64_t), sizeof(uint64_t), sizeof(uint64_t), char(0xff));
    CHECK_FALSE(decode_selection_clipboard(corrupt));

    // A cube has 8 vertices and 12 faces, each stored as a triple of 32-bit scalars.
    const size_t faces = name - sizeof(uint64_t) - 12 * 3 * sizeof(int32_t);
    const size_t vertices = faces - sizeof(uint64_t) - 8 * 3 * sizeof(float);
    corrupt = *bytes;
    corrupt.replace(vertices - sizeof(uint64_t), sizeof(uint64_t), sizeof(uint64_t), char(0xff));
    CHECK_FALSE(decode_selection_clipboard(corrupt));
    corrupt = *bytes;
    corrupt.at(faces) = 8;
    CHECK_FALSE(decode_selection_clipboard(corrupt));

    auto matrix = Transform3d::Identity();
    matrix(0, 0) = 0;
    instance->set_transformation(Geometry::Transformation(matrix));
    const auto singular = encode_selection_clipboard(selection);
    REQUIRE(singular);
    CHECK_FALSE(decode_selection_clipboard(*singular));
    instance->set_transformation(Geometry::Transformation{});
    auto data = volume->seam_facets.get_data();
    data.triangles_to_split.front().triangle_idx = 12;
    volume->seam_facets.set_data(std::move(data));
    const auto bad_face = encode_selection_clipboard(selection);
    REQUIRE(bad_face);
    CHECK_FALSE(decode_selection_clipboard(*bad_face));
}

TEST_CASE("Texture layer and UV counts are bounded by the volume", "[SelectionClipboard]")
{
    ClipboardGeometry selection{ClipboardGeometry::Mode::Parts, {}, {}};
    auto* object = selection.model.add_object();
    object->add_instance();
    auto* volume = object->add_volume(make_cube(2, 3, 4));
    for (size_t i = 0; i < TEXTURE_DISPLACEMENT_MAX_LAYERS; ++i) {
        auto& layer = volume->texture_displacement_layers.emplace_back();
        layer.slot = int(i);
        layer.name = "Texture layer " + std::to_string(i);
        layer.lscm_uv_overrides.emplace_back(0, Vec2f(0.25f, 0.5f));
    }
    const size_t corners = 3 * volume->mesh().its.indices.size();
    volume->texture_uv.assign(corners, Vec2f(0.75f, 0.125f));

    const auto bytes = encode_selection_clipboard(selection);
    REQUIRE(bytes);
    const auto decoded = decode_selection_clipboard(*bytes);
    REQUIRE(decoded);
    const auto& restored = *std::get<ClipboardGeometry>(*decoded).model.objects.front()->volumes.front();
    REQUIRE(restored.texture_displacement_layers.size() == TEXTURE_DISPLACEMENT_MAX_LAYERS);
    CHECK(restored.texture_displacement_layers.back().lscm_uv_overrides == volume->texture_displacement_layers.back().lscm_uv_overrides);
    CHECK(restored.texture_uv == volume->texture_uv);
    CHECK(encode_selection_clipboard(*decoded) == bytes);

    const auto name = bytes->find(volume->texture_displacement_layers.front().name);
    REQUIRE(name != std::string::npos);
    // The first layer's slot and name length follow the layer count.
    const size_t layer_count = name - sizeof(int) - 2 * sizeof(uint64_t);
    // UV coordinates are followed by one presence flag per layer and the object's final flag.
    const size_t uv_count = bytes->size() - (TEXTURE_DISPLACEMENT_MAX_LAYERS + 1) * sizeof(bool)
                          - corners * 2 * sizeof(float) - sizeof(uint64_t);
    const auto reject_count = [&](size_t offset, uint64_t count) {
        auto corrupt = *bytes;
        std::memcpy(corrupt.data() + offset, &count, sizeof(count));
        CHECK_FALSE(decode_selection_clipboard(corrupt));
    };
    reject_count(layer_count, TEXTURE_DISPLACEMENT_MAX_LAYERS + 1);
    reject_count(uv_count, corners + 1);
    reject_count(uv_count, corners - 1);

    // Keep a valid UV count but cut the payload before the last coordinate.
    CHECK_FALSE(decode_selection_clipboard(std::string_view(*bytes).substr(0, uv_count + sizeof(uint64_t) + (corners - 1) * 2 * sizeof(float))));
}

TEST_CASE("A part selection cannot link to a source object's local identity", "[SelectionClipboard]")
{
    ClipboardGeometry source{ClipboardGeometry::Mode::Parts, {}, {}};
    auto* object = source.model.add_object();
    source.local_part_source = object->id();
    object->add_instance();
    object->add_volume(TriangleMesh(its_make_cube(2., 2., 2.)));
    const auto encoded = encode_selection_clipboard(source);
    REQUIRE(encoded);
    const auto decoded = decode_selection_clipboard(*encoded);
    REQUIRE(decoded);
    const auto& result = std::get<ClipboardGeometry>(*decoded);
    CHECK(result.mode == ClipboardGeometry::Mode::Parts);
    CHECK(result.local_part_source.invalid());
}

TEST_CASE("Pasting process settings keeps the height required by a range row", "[SelectionClipboard]")
{
    using Level = ClipboardProcessSettings::Level;
    ClipboardProcessSettings source{Level::Object, {}};
    source.config.set_deserialize_strict("wall_loops", "5");
    source.config.set_deserialize_strict("extruder", "2");
    DynamicPrintConfig global;
    global.set_deserialize_strict("layer_height", "0.2");
    global.set_deserialize_strict("wall_loops", "2");
    ModelConfig parent, target;
    target.set_key_value("extruder", new ConfigOptionInt(1));
    target.set_key_value("layer_height", new ConfigOptionFloat(0.12));
    auto paste = [&] { return clipboard_target_config(source, Level::HeightRange, target, parent, global, {"wall_loops"}); };
    const auto result = paste();
    REQUIRE(result.has("layer_height"));
    CHECK_THAT(result.opt_float("layer_height"), Catch::Matchers::WithinAbs(0.12, 1e-9));
    CHECK(result.opt_int("wall_loops") == 5);
    CHECK(result.opt_int("extruder") == 1);

    target.erase("layer_height");
    const auto fallback = paste();
    REQUIRE(fallback.has("layer_height"));
    CHECK_THAT(fallback.opt_float("layer_height"), Catch::Matchers::WithinAbs(0.2, 1e-9));
    parent.set_key_value("layer_height", new ConfigOptionFloat(0.16));
    source.config.set_deserialize_strict("layer_height", "0.16");
    const auto matching = paste();
    REQUIRE(matching.has("layer_height"));
    CHECK_THAT(matching.opt_float("layer_height"), Catch::Matchers::WithinAbs(0.16, 1e-9));
}

TEST_CASE("Pasting into a part respects region inheritance without copying object settings", "[SelectionClipboard]")
{
    using Level = ClipboardProcessSettings::Level;
    ClipboardProcessSettings source{Level::Object, {}};
    source.config.set_deserialize_strict("wall_loops", "5");
    source.config.set_deserialize_strict("layer_height", "0.12");
    source.config.set_deserialize_strict("extruder", "2");
    DynamicPrintConfig global;
    global.set_deserialize_strict("wall_loops", "2");
    global.set_deserialize_strict("sparse_infill_density", "15%");
    ModelConfig target, parent;
    parent.set_key_value("wall_loops", new ConfigOptionInt(5));
    parent.set_key_value("enable_support", new ConfigOptionBool(true));
    parent.set_key_value("sparse_infill_density", new ConfigOptionPercent(36));
    const auto result = clipboard_target_config(source, Level::Part, target, parent, global,
                                                 {"wall_loops", "sparse_infill_density"});
    CHECK_FALSE(result.has("extruder"));
    CHECK_FALSE(result.has("layer_height"));
    CHECK_FALSE(result.has("enable_support"));
    CHECK_FALSE(result.has("wall_loops"));
    REQUIRE(result.has("sparse_infill_density"));
    CHECK(result.opt_serialize("sparse_infill_density") == "15%");
}

TEST_CASE("Pasted groups clear every occupied footprint on successive pastes", "[SelectionClipboard]")
{
    const Polygon bed = Polygon::new_scale({{0, 0}, {250, 0}, {250, 250}, {0, 250}});
    const Vec2d size(50., 40.);
    const Vec2d start(60., 65.);
    std::vector<BoundingBoxf3> occupied{
        {Vec3d(43., 58., 0.), Vec3d(67., 72., 36.)},
        {Vec3d(90., 60., 0.), Vec3d(116., 83., 18.)},
        {Vec3d(130., 12., 0.), Vec3d(150., 32., 18.)}};
    for (int i = 0; i < 5; ++i) {
        const auto center = clipboard_paste_center(bed, start, size, occupied);
        REQUIRE(center);
        const Vec2d min = *center - size * 0.5;
        const Vec2d max = *center + size * 0.5;
        CHECK(min.minCoeff() >= 0.);
        CHECK(max.maxCoeff() <= 250.);
        const BoundingBoxf pasted(min, max);
        for (const auto& box : occupied)
            CHECK_FALSE(pasted.overlap(BoundingBoxf(box.min.head<2>(), box.max.head<2>())));
        occupied.emplace_back(Vec3d(min.x(), min.y(), 0.), Vec3d(max.x(), max.y(), 12.));
    }
}

TEST_CASE("The paste position considers the plate outline and rejects a footprint that cannot fit", "[SelectionClipboard]")
{
    const Polygon bed = Polygon::new_scale({{300, 50}, {350, 0}, {400, 50}, {350, 100}});
    const auto near_edge = clipboard_paste_center(bed, {309., 50.}, {20., 20.}, {});
    REQUIRE(near_edge);
    CHECK_THAT(near_edge->x(), Catch::Matchers::WithinAbs(320., 1e-5));
    CHECK_THAT(near_edge->y(), Catch::Matchers::WithinAbs(50., 1e-5));
    const auto centered = clipboard_paste_center(bed, {350., 50.}, {20., 20.}, {});
    REQUIRE(centered);
    CHECK_THAT((*centered - Vec2d(350., 50.)).norm(), Catch::Matchers::WithinAbs(0., 1e-5));
    CHECK_FALSE(clipboard_paste_center(bed, {350., 50.}, {80., 80.}, {}));
    const BoundingBoxf3 full_plate(Vec3d(300., 0., 0.), Vec3d(400., 100., 1.));
    CHECK_FALSE(clipboard_paste_center(bed, {350., 50.}, {5., 5.}, {full_plate}));
}
