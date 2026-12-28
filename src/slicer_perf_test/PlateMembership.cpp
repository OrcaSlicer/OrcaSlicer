#include "PlateMembership.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/miniz_extension.hpp"

#include <boost/algorithm/string/predicate.hpp>
#include <boost/iostreams/device/array.hpp>
#include <boost/iostreams/stream.hpp>
#include <boost/property_tree/xml_parser.hpp>
#include <expat.h>

#include <charconv>
#include <exception>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string_view>

namespace SlicerPerfTest {
namespace {

using boost::property_tree::ptree;

ptree read_xml_entry(mz_zip_archive& zip, const char* name)
{
    size_t                                    size = 0;
    std::unique_ptr<void, decltype(&mz_free)> bytes(mz_zip_reader_extract_file_to_heap(&zip, name, &size, 0), mz_free);
    if (!bytes)
        throw std::runtime_error(std::string("Cannot read 3MF entry: ") + name);
    boost::iostreams::stream<boost::iostreams::array_source> stream(static_cast<const char*>(bytes.get()), size);
    ptree                                                    tree;
    boost::property_tree::read_xml(stream, tree);
    return tree;
}

std::string root_model_path(mz_zip_archive& zip)
{
    const auto rels = read_xml_entry(zip, "_rels/.rels");
    for (const auto& entry : rels.get_child("Relationships")) {
        if (entry.first != "Relationship")
            continue;
        const auto type = entry.second.get<std::string>("<xmlattr>.Type", "");
        if (boost::starts_with(type, "http://schemas.microsoft.com/3dmanufacturing/") && boost::ends_with(type, "3dmodel")) {
            auto target = entry.second.get<std::string>("<xmlattr>.Target");
            if (!target.empty() && target.front() == '/')
                target.erase(0, 1);
            return target;
        }
    }
    throw std::runtime_error("Missing 3MF root model relationship");
}

// The native importer creates objects on first use in <build> and appends instances on subsequent uses.
// Stream the root XML so inline meshes do not need a second in-memory representation.
struct BuildIndex
{
    struct Object
    {
        size_t index;
        size_t copies;
    };
    std::map<std::pair<std::string, int>, Object> objects;
    bool                                          in_build = false;
    std::exception_ptr                            error;

    static void XMLCALL start(void* data, const char* name, const char** attrs)
    {
        auto& self = *static_cast<BuildIndex*>(data);
        if (std::string_view(name) == "build")
            self.in_build = true;
        if (!self.in_build || std::string_view(name) != "item" || self.error)
            return;
        try {
            int         id = 0;
            std::string path;
            for (; *attrs; attrs += 2) {
                const std::string_view key(attrs[0]), value(attrs[1]);
                if (key == "objectid") {
                    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), id);
                    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size())
                        throw std::runtime_error("Invalid build object ID");
                } else if (key == "p:path")
                    path = value;
            }
            if (id <= 0)
                throw std::runtime_error("Missing build object ID");
            auto& object = self.objects.try_emplace(std::make_pair(path, id), Object{self.objects.size(), 0}).first->second;
            ++object.copies;
        } catch (...) {
            self.error = std::current_exception();
        }
    }

    static void XMLCALL end(void* data, const char* name)
    {
        if (std::string_view(name) == "build")
            static_cast<BuildIndex*>(data)->in_build = false;
    }
};

BuildIndex read_build_index(mz_zip_archive& zip)
{
    const auto                                                   path = root_model_path(zip);
    std::unique_ptr<XML_ParserStruct, decltype(&XML_ParserFree)> parser(XML_ParserCreate(nullptr), XML_ParserFree);
    if (!parser)
        throw std::bad_alloc();
    BuildIndex index;
    XML_SetUserData(parser.get(), &index);
    XML_SetElementHandler(parser.get(), BuildIndex::start, BuildIndex::end);
    const auto parse = [](void* ctx, mz_uint64, const void* bytes, size_t size) -> size_t {
        if (size > std::numeric_limits<int>::max())
            return 0;
        return XML_Parse(static_cast<XML_Parser>(ctx), static_cast<const char*>(bytes), int(size), XML_FALSE) == XML_STATUS_OK ? size : 0;
    };
    if (!mz_zip_reader_extract_file_to_callback(&zip, path.c_str(), parse, parser.get(), 0) ||
        XML_Parse(parser.get(), nullptr, 0, XML_TRUE) == XML_STATUS_ERROR)
        throw std::runtime_error("Cannot read 3MF build items");
    if (index.error)
        std::rethrow_exception(index.error);
    return index;
}

std::map<int, Slic3r::ModelInstancePtrs> index_instances(const BuildIndex& build, const Slic3r::Model& model, bool is_bbl_project)
{
    std::map<int, Slic3r::ModelInstancePtrs> result;
    size_t                                   next_object = build.objects.size();
    if (next_object > model.objects.size())
        throw std::runtime_error("Build object count differs from the imported model");
    for (const auto& [key, object] : build.objects) {
        auto [it, inserted] = result.emplace(key.second, model.objects[object.index]->instances);
        if (!inserted)
            throw std::runtime_error("Plate metadata uses an object ID shared by multiple build paths");
        auto& copies = it->second;
        // For third-party models the importer visits (path, ID) in order and moves the
        // last instance first into a new object. Copy zero stays on the original object.
        if (!is_bbl_project && copies.size() == 1 && object.copies > 1) {
            copies.resize(object.copies);
            for (size_t copy = object.copies - 1; copy > 0; --copy) {
                if (next_object >= model.objects.size() || model.objects[next_object]->instances.size() != 1)
                    throw std::runtime_error("Cannot resolve split instances in the imported model");
                copies[copy] = model.objects[next_object++]->instances.front();
            }
        }
        if (copies.size() != object.copies)
            throw std::runtime_error("Build instance count differs from the imported model");
    }
    if (next_object != model.objects.size())
        throw std::runtime_error("Build object count differs from the imported model");
    return result;
}

int metadata_value(const ptree& node, const char* key, int fallback)
{
    for (const auto& entry : node)
        if (entry.first == "metadata" && entry.second.get<std::string>("<xmlattr>.key") == key)
            return entry.second.get<int>("<xmlattr>.value");
    return fallback;
}

} // namespace

PlateInstanceIds resolve_plate_instances(const std::filesystem::path& input,
                                         Slic3r::Model&               model,
                                         const Slic3r::PlateDataPtrs& plates,
                                         bool                         is_bbl_project)
{
    PlateInstanceIds result(plates.size());
    size_t           imported_labels = 0;
    size_t           instance_count  = 0;
    for (const auto* object : model.objects)
        for (const auto* instance : object->instances) {
            ++instance_count;
            imported_labels += instance->loaded_id != 0;
        }
    for (size_t i = 0; i < plates.size(); ++i)
        if (plates[i])
            for (const auto& member : plates[i]->obj_inst_map)
                result[i].push_back(member.second.second);
    if (imported_labels == instance_count)
        return result;

    // obj_inst_map retains only one entry per object per plate. Use the original membership
    // tuples to recover every copy, including any explicit label on a subsequent copy.
    mz_zip_archive zip{};
    if (!Slic3r::open_zip_reader(&zip, input.u8string()))
        throw std::runtime_error("Cannot open 3MF to resolve plate membership");
    Slic3r::ScopeGuard close([&] { Slic3r::close_zip_reader(&zip); });
    const auto         config = read_xml_entry(zip, "Metadata/model_settings.config");
    // Models can contain objects that were never assigned to a plate. Their missing labels
    // do not require reconstructing membership when all listed instances already have labels.
    size_t listed_instances = 0;
    for (const auto& entry : config.get_child("config"))
        if (entry.first == "plate")
            listed_instances += entry.second.count("model_instance");
    if (listed_instances == imported_labels)
        return result;

    const auto                       instances = index_instances(read_build_index(zip), model, is_bbl_project);
    std::set<int>                    used;
    std::set<size_t>                 seen_plates;
    std::set<Slic3r::ModelInstance*> seen_instances;
    std::vector<std::vector<std::pair<Slic3r::ModelInstance*, int>>> members(plates.size());
    for (const auto& entry : config.get_child("config")) {
        if (entry.first != "plate")
            continue;
        const int plate = metadata_value(entry.second, "plater_id", -1);
        if (plate <= 0 || size_t(plate) > plates.size() || !seen_plates.insert(plate).second)
            throw std::runtime_error("Invalid plate index in 3MF membership");
        for (const auto& item : entry.second) {
            if (item.first != "model_instance")
                continue;
            const auto obj  = instances.find(metadata_value(item.second, "object_id", -1));
            const int  copy = metadata_value(item.second, "instance_id", -1);
            if (obj == instances.end() || copy < 0 || size_t(copy) >= obj->second.size())
                throw std::runtime_error("Invalid object or instance in plate metadata");
            auto*     instance = obj->second[copy];
            const int id       = metadata_value(item.second, "identify_id", 0);
            if (!seen_instances.insert(instance).second)
                throw std::runtime_error("Duplicate instance membership in plate metadata");
            if (instance->loaded_id != 0 && instance->loaded_id != size_t(id))
                throw std::runtime_error("Plate instance ID differs from the imported model");
            members[plate - 1].emplace_back(instance, id);
            used.insert(id);
        }
    }
    if (seen_plates.size() != plates.size())
        throw std::runtime_error("Plate count differs from the imported model");
    int next_id = 0;
    for (size_t i = 0; i < members.size(); ++i) {
        result[i].clear();
        for (auto [instance, id] : members[i]) {
            if (id == 0) {
                do {
                    if (next_id == std::numeric_limits<int>::max())
                        throw std::runtime_error("No available plate instance ID");
                    ++next_id;
                } while (used.count(next_id));
                id = next_id;
            }
            instance->loaded_id = id;
            result[i].push_back(id);
        }
    }
    return result;
}

} // namespace SlicerPerfTest
