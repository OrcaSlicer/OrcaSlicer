#include "U1EntryConversion.hpp"

#include <algorithm>
#include <expat.h>
#include <filesystem>
#include <map>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string_view>
#include <utility>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/dll/runtime_symbol_info.hpp>
#include <boost/log/trivial.hpp>
#include <nlohmann/json.hpp>

#include "libslic3r/I18N.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/MixedFilamentConfigRemap.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/format.hpp"
#include "libslic3r/Utils.hpp"
#include "u1c/threemf_engine.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace Slic3r {

struct U1PresetSnapshot
{
    struct Printer
    {
        std::string    preset_name;
        std::string    inherits;
        nlohmann::json values;
        std::string    differences;
        std::string    target_nozzle;
    };

    struct Process
    {
        std::string                             system_preset;
        std::string                             preset_name;
        std::string                             inherits;
        nlohmann::json                          values;
        nlohmann::json                          parent_values;
        std::optional<std::string>              compatible_printers_condition;
        std::optional<std::vector<std::string>> compatible_printers;
    };

    std::string            machine_id;
    Printer                printer;
    std::optional<Process> process;
};

// Keep warnings ordered by ZIP index.
struct U1EntryReportCollector
{
    nlohmann::json                              project;
    std::map<mz_uint, std::vector<std::string>> warnings;
    std::optional<U1EntryConversionError>       error;

    void record_error(U1EntryConversionError failure)
    {
        if (!error) {
            error = std::move(failure);
        }
    }

    bool failed()
    {
        return error.has_value();
    }
};

using U1EntryCache = std::map<mz_uint, U1EntryBytes>;

struct U1PresetGeneration
{
    u1c::ThreemfEngine&                            engine;
    std::filesystem::path                          installed;
    std::optional<std::filesystem::file_time_type> revision;
};

struct U1EntryConversionState
{
    std::string                             archive_path;
    std::shared_ptr<const U1PresetSnapshot> presets;
    std::shared_ptr<U1EntryReportCollector> report = std::make_shared<U1EntryReportCollector>();
    U1EntryCache                            source_entries;
    std::string                             root_path;
    std::string                             kernel_version;
    // Destroy the plan before releasing the preset generation it references.
    std::shared_ptr<const U1PresetGeneration>     preset_generation;
    std::optional<u1c::conv::EntryConversionPlan> plan;
    std::vector<unsigned int>                     filament_remap;
    std::string                                   application;
    mz_uint                                       root_index        = 0;
    bool                                          project_converted = false;
    bool                                          config_applied    = false;
};

namespace {

constexpr const char* PROJECT_SETTINGS = "Metadata/project_settings.config";
constexpr const char* MODEL_SETTINGS   = "Metadata/model_settings.config";

namespace fs = std::filesystem;

std::string error_code_name(u1c::ErrorCode value)
{
    switch (value) {
    case u1c::ErrorCode::InvalidOptionType: return "InvalidOptionType";
    case u1c::ErrorCode::InvalidOptionValue: return "InvalidOptionValue";
    case u1c::ErrorCode::UnknownOption: return "UnknownOption";
    case u1c::ErrorCode::ConflictingOptions: return "ConflictingOptions";
    case u1c::ErrorCode::RequiredArgumentMissing: return "RequiredArgumentMissing";
    case u1c::ErrorCode::InvalidInputPath: return "InvalidInputPath";
    case u1c::ErrorCode::InvalidOutputPath: return "InvalidOutputPath";
    case u1c::ErrorCode::UnknownMachine: return "UnknownMachine";
    case u1c::ErrorCode::UnknownProcessPreset: return "UnknownProcessPreset";
    case u1c::ErrorCode::IncompatibleProcessPreset: return "IncompatibleProcessPreset";
    case u1c::ErrorCode::UnknownFilamentPreset: return "UnknownFilamentPreset";
    case u1c::ErrorCode::IncompatibleFilamentPreset: return "IncompatibleFilamentPreset";
    case u1c::ErrorCode::NoCompatibleFilamentPreset: return "NoCompatibleFilamentPreset";
    case u1c::ErrorCode::InvalidFilamentAssignment: return "InvalidFilamentAssignment";
    case u1c::ErrorCode::InvalidSession: return "InvalidSession";
    case u1c::ErrorCode::InputFileNotFound: return "InputFileNotFound";
    case u1c::ErrorCode::InputReadFailed: return "InputReadFailed";
    case u1c::ErrorCode::OutputWriteFailed: return "OutputWriteFailed";
    case u1c::ErrorCode::ArchiveCreationFailed: return "ArchiveCreationFailed";
    case u1c::ErrorCode::NotInitialized: return "NotInitialized";
    case u1c::ErrorCode::InvalidAssetConfiguration: return "InvalidAssetConfiguration";
    case u1c::ErrorCode::RequiredAssetMissing: return "RequiredAssetMissing";
    case u1c::ErrorCode::RequiredAssetReadFailed: return "RequiredAssetReadFailed";
    case u1c::ErrorCode::RequiredAssetInvalid: return "RequiredAssetInvalid";
    case u1c::ErrorCode::RequiredMachinePresetMissing: return "RequiredMachinePresetMissing";
    case u1c::ErrorCode::RequiredProcessPresetMissing: return "RequiredProcessPresetMissing";
    case u1c::ErrorCode::Invalid3mfArchive: return "Invalid3mfArchive";
    case u1c::ErrorCode::Duplicate3mfEntry: return "Duplicate3mfEntry";
    case u1c::ErrorCode::Required3mfEntryMissing: return "Required3mfEntryMissing";
    case u1c::ErrorCode::Invalid3mfReference: return "Invalid3mfReference";
    case u1c::ErrorCode::Cyclic3mfReference: return "Cyclic3mfReference";
    case u1c::ErrorCode::MalformedInput: return "MalformedInput";
    case u1c::ErrorCode::UnsupportedInputVersion: return "UnsupportedInputVersion";
    case u1c::ErrorCode::UnsupportedInputFeature: return "UnsupportedInputFeature";
    case u1c::ErrorCode::InvalidGeometry: return "InvalidGeometry";
    case u1c::ErrorCode::InvalidTransform: return "InvalidTransform";
    case u1c::ErrorCode::EmptyModel: return "EmptyModel";
    case u1c::ErrorCode::InvalidSceneStructure: return "InvalidSceneStructure";
    case u1c::ErrorCode::SceneLimitExceeded: return "SceneLimitExceeded";
    case u1c::ErrorCode::UnrecognizedFilamentConfiguration: return "UnrecognizedFilamentConfiguration";
    case u1c::ErrorCode::InvariantViolation: return "InvariantViolation";
    case u1c::ErrorCode::UnexpectedException: return "UnexpectedException";
    case u1c::ErrorCode::UnknownException: return "UnknownException";
    }
    return "UnknownErrorCode(" + std::to_string(static_cast<int>(value)) + ")";
}

/** @return The symbolic name, retaining the numeric value for unknown enumerators. */
std::string error_kind_name(u1c::ErrKind value)
{
    switch (value) {
    case u1c::ErrKind::InvalidArgument: return "InvalidArgument";
    case u1c::ErrKind::Session: return "Session";
    case u1c::ErrKind::Threemf: return "Threemf";
    case u1c::ErrKind::Parse: return "Parse";
    case u1c::ErrKind::NotFound: return "NotFound";
    case u1c::ErrKind::Init: return "Init";
    case u1c::ErrKind::Io: return "Io";
    case u1c::ErrKind::Internal: return "Internal";
    }
    return "UnknownErrKind(" + std::to_string(static_cast<int>(value)) + ")";
}

const char* file_error_message(u1c::ErrorCode code) noexcept
{
    using u1c::ErrorCode;
    switch (code) {
    case ErrorCode::InvalidInputPath: return L("The source file path is invalid.");
    case ErrorCode::InputFileNotFound: return L("The source file was not found.");
    case ErrorCode::InputReadFailed: return L("The source file could not be read.");
    case ErrorCode::Invalid3mfArchive: return L("The 3MF file is damaged or invalid.");
    case ErrorCode::Duplicate3mfEntry: return L("The 3MF file contains duplicate entries.");
    case ErrorCode::Required3mfEntryMissing: return L("The 3MF file is missing required content.");
    case ErrorCode::Invalid3mfReference: return L("The 3MF file contains invalid model references.");
    case ErrorCode::Cyclic3mfReference: return L("The 3MF file contains circular model references.");
    case ErrorCode::MalformedInput: return L("The source file contains invalid data.");
    case ErrorCode::UnsupportedInputVersion: return L("This file format version is not supported.");
    case ErrorCode::UnsupportedInputFeature: return L("The source file contains unsupported data or features.");
    case ErrorCode::InvalidGeometry: return L("The model contains invalid geometry.");
    case ErrorCode::InvalidTransform: return L("The model contains invalid position, rotation, or scale data.");
    case ErrorCode::EmptyModel: return L("The file contains no valid model geometry.");
    case ErrorCode::InvalidSceneStructure: return L("The model hierarchy is invalid.");
    case ErrorCode::SceneLimitExceeded: return L("The model nesting depth or instance count exceeds the supported limit.");
    case ErrorCode::UnrecognizedFilamentConfiguration: return L("The project filament configuration could not be recognized.");
    default: return nullptr;
    }
}

bool contains_preset_files(const fs::path& directory)
{
    std::error_code error;
    for (fs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) {
        if (it->path().extension() == ".json" && it->is_regular_file(error)) {
            return true;
        }
        if (error) {
            return false;
        }
    }
    return false;
}

u1c::Result<fs::path> installed_preset_directory()
{
    if (data_dir().empty()) {
        return u1c::fail(u1c::ErrorCode::InvalidAssetConfiguration, "Orca data directory is not configured");
    }
    const auto root = fs::absolute(fs::u8path(data_dir()) / PRESET_SYSTEM_DIR / PresetBundle::SM_BUNDLE);
    for (const char* category : {PRESET_PRINTER_NAME, PRESET_PRINT_NAME, PRESET_FILAMENT_NAME}) {
        if (!contains_preset_files(root / category)) {
            return u1c::fail(u1c::ErrorCode::RequiredAssetMissing, "Missing installed Snapmaker presets in " + (root / category).u8string());
        }
    }
    return root;
}

/** @return The library beside the executable, in the macOS bundle, or in the Linux installation directory. */
fs::path library_path()
{
    const fs::path binary_dir = fs::path(boost::dll::program_location().native()).parent_path();
#ifdef _WIN32
    return binary_dir / "3mf_engine.dll";
#elif defined(__APPLE__)
    if (binary_dir.filename() == "MacOS" && binary_dir.parent_path().filename() == "Contents") {
        return binary_dir.parent_path() / "Frameworks" / "lib3mf_engine.dylib";
    }
    return binary_dir / "lib3mf_engine.dylib";
#else
    const fs::path local_library = binary_dir / "lib3mf_engine.so";
    if (fs::exists(local_library)) {
        return local_library;
    }
    return binary_dir / U1C_INSTALL_LIBRARY_DIR / "lib3mf_engine.so";
#endif
}

struct Library
{
#ifdef _WIN32
    HMODULE module = nullptr;
#else
    void* module = nullptr;
#endif
    u1c::ThreemfEngine*                       engine = nullptr;
    const fs::path                            assets = fs::u8path(resources_dir()) / "u1c";
    std::mutex                                preset_mutex;
    std::shared_ptr<const U1PresetGeneration> presets;

    Library()
    {
        const fs::path path = library_path();
        const auto     log_failure = [&path](const std::string& detail) {
            BOOST_LOG_TRIVIAL(warning) << "U1 entry conversion library is unavailable: " << path.u8string() << ": " << detail;
        };
#ifdef _WIN32
        module = LoadLibraryW(path.c_str());
        if (!module) {
            const auto error = GetLastError();
            log_failure("LoadLibraryW failed, GetLastError=" + std::to_string(error));
            return;
        }
        const auto symbol = [this, &log_failure](const char* name) {
            const auto address = GetProcAddress(module, name);
            if (!address) {
                const auto error = GetLastError();
                log_failure(std::string("GetProcAddress failed for ") + name + ", GetLastError=" + std::to_string(error));
            }
            return address;
        };
#else
        module = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!module) {
            const char* error = dlerror();
            log_failure(std::string("dlopen failed: ") + (error ? error : "unknown error"));
            return;
        }
        const auto symbol = [this, &log_failure](const char* name) -> void* {
            dlerror();
            void*       address = dlsym(module, name);
            const char* error   = dlerror();
            if (error || !address) {
                log_failure(std::string("dlsym failed for ") + name + ": " + (error ? error : "null symbol address"));
                return nullptr;
            }
            return address;
        };
#endif
        const auto make = reinterpret_cast<decltype(&u1c_make_threemf_engine)>(symbol("u1c_make_threemf_engine"));
        if (!make) {
            return;
        }
        engine = make();
        if (!engine) {
            log_failure("u1c_make_threemf_engine returned null");
        }
    }

    u1c::Result<std::shared_ptr<const U1PresetGeneration>> acquire_presets()
    {
        std::lock_guard<std::mutex> lock(preset_mutex);
        // Keep the kernel's shared preset tables alive through all active entry plans.
        if (presets.use_count() > 1) {
            return presets;
        }

        auto directory = installed_preset_directory();
        if (!directory) {
            return u1c::fail(directory.error());
        }
        auto            installed = std::move(directory).value();
        const auto      marker    = installed.parent_path() / (installed.filename().u8string() + ".json");
        std::error_code error;
        const auto      time       = fs::last_write_time(marker, error);
        const auto      revision   = error ? std::nullopt : std::optional{time};
        const auto      initialize = [this](const fs::path& directory) { return engine->init(assets.u8string(), directory.u8string()); };

        if (presets && presets->installed == installed) {
            if (revision && presets->revision == revision) {
                return presets;
            }
            // A distinct spelling of the same directory invalidates the kernel's path-keyed caches.
            if (auto result = initialize(installed / "."); !result) {
                return u1c::fail(result.error());
            }
            presets.reset();
        }
        auto next = std::make_shared<const U1PresetGeneration>(U1PresetGeneration{*engine, std::move(installed), revision});
        if (auto result = initialize(next->installed); !result) {
            return u1c::fail(result.error());
        }
        BOOST_LOG_TRIVIAL(info) << "U1 entry conversion is using Snapmaker presets from " << next->installed.u8string();
        presets = std::move(next);
        return presets;
    }

    ~Library()
    {
        if (module) {
#ifdef _WIN32
            FreeLibrary(module);
#else
            dlclose(module);
#endif
        }
    }
};

u1c::Result<std::string> entry_name(mz_zip_archive& archive, mz_uint index)
{
    const auto length = mz_zip_reader_get_filename(&archive, index, nullptr, 0);
    if (length == 0) {
        return u1c::fail(u1c::ErrorCode::Invalid3mfArchive, "could not read source 3MF entry name");
    }
    std::string name(length, '\0');
    if (mz_zip_reader_get_filename(&archive, index, name.data(), length) != length) {
        return u1c::fail(u1c::ErrorCode::Invalid3mfArchive, "could not read source 3MF entry name");
    }
    name.pop_back();
    if (name.find('\0') != std::string::npos) {
        return u1c::fail(u1c::ErrorCode::Invalid3mfArchive, "3MF entry name contains a null character");
    }
    return name;
}

u1c::Result<std::string> read_source_entry(mz_zip_archive& archive, const mz_zip_archive_file_stat& stat, std::string_view path)
{
    if (stat.m_uncomp_size > std::string{}.max_size()) {
        return u1c::fail(u1c::ErrorCode::UnsupportedInputFeature, "3MF entry is too large: " + std::string(path));
    }
    std::string bytes(static_cast<size_t>(stat.m_uncomp_size), '\0');
    if (!mz_zip_reader_extract_to_mem(&archive, stat.m_file_index, bytes.data(), bytes.size(), 0)) {
        return u1c::fail(u1c::ErrorCode::InputReadFailed, "could not read 3MF entry " + std::string(path));
    }
    return bytes;
}

/** @return Root entry index with case-insensitive, native encoding and Unicode extra-field fallbacks. */
int find_root_entry(mz_zip_archive& archive, const std::string& path)
{
    if (path.empty()) {
        return -1;
    }
    int index = mz_zip_reader_locate_file(&archive, path.c_str(), nullptr, 0);
    if (index < 0) {
        const std::string native_path = encode_path(path.c_str());
        index                         = mz_zip_reader_locate_file(&archive, native_path.c_str(), nullptr, 0);
    }
    if (index < 0) {
        for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&archive); ++i) {
            const auto size = mz_zip_reader_get_extra(&archive, i, nullptr, 0);
            if (size <= 1) {
                continue;
            }
            std::string name(size, '\0');
            const auto  length = mz_zip_reader_get_filename_from_extra(&archive, i, name.data(), size);
            if (length > 0 && std::string_view(name.data(), length) == path) {
                return static_cast<int>(i);
            }
        }
    }
    return index;
}

/** @return Root metadata XML, stopping ZIP decompression before resources or build content. */
u1c::Result<std::string> read_model_header(mz_zip_archive& archive, mz_uint index, const std::string& path)
{
    struct Header
    {
        XML_Parser         parser   = nullptr;
        std::string        xml      = "<model>";
        int                depth    = 0;
        bool               metadata = false;
        bool               done     = false;
        bool               invalid  = false;
        std::exception_ptr error;
        ~Header()
        {
            if (parser) {
                XML_ParserFree(parser);
            }
        }
        void append(std::string_view text)
        {
            for (char ch : text) {
                switch (ch) {
                case '&': xml += "&amp;"; break;
                case '<': xml += "&lt;"; break;
                case '>': xml += "&gt;"; break;
                case '"': xml += "&quot;"; break;
                default: xml += ch; break;
                }
            }
            if (xml.size() > 1024 * 1024) {
                invalid = true;
                XML_StopParser(parser, XML_FALSE);
            }
        }
    } header;
    header.parser = XML_ParserCreate(nullptr);
    if (!header.parser) {
        return u1c::fail(u1c::ErrorCode::UnknownException, "could not create model header parser");
    }
    XML_SetUserData(header.parser, &header);
    XML_SetElementHandler(
        header.parser,
        [](void* opaque, const char* name, const char** attrs) {
            auto& h = *static_cast<Header*>(opaque);
            try {
                const std::string_view qualified(name);
                const auto             split = qualified.rfind(':');
                const auto             local = split == std::string_view::npos ? qualified : qualified.substr(split + 1);
                ++h.depth;
                if (h.depth == 2 && (local == "resources" || local == "build")) {
                    h.done = true;
                    XML_StopParser(h.parser, XML_FALSE);
                } else if (h.depth == 2 && local == "metadata") {
                    std::string_view key;
                    for (size_t i = 0; attrs[i]; i += 2) {
                        if (std::string_view(attrs[i]) == "name") {
                            key = attrs[i + 1];
                        }
                    }
                    h.metadata = key == "Application" || key == "OrcaSlicer";
                    if (h.metadata) {
                        h.xml += "<metadata name=\"";
                        h.append(key);
                        h.xml += "\">";
                    }
                }
            } catch (...) {
                h.error = std::current_exception();
                XML_StopParser(h.parser, XML_FALSE);
            }
        },
        [](void* opaque, const char* name) {
            auto& h = *static_cast<Header*>(opaque);
            try {
                const std::string_view qualified(name);
                const auto             split = qualified.rfind(':');
                const auto             local = split == std::string_view::npos ? qualified : qualified.substr(split + 1);
                if (h.depth == 2 && local == "metadata" && h.metadata) {
                    h.xml += "</metadata>";
                    h.metadata = false;
                    h.append({});
                }
                --h.depth;
            } catch (...) {
                h.error = std::current_exception();
                XML_StopParser(h.parser, XML_FALSE);
            }
        });
    XML_SetCharacterDataHandler(header.parser, [](void* opaque, const char* text, int size) {
        auto& h = *static_cast<Header*>(opaque);
        try {
            if (h.metadata) {
                h.append(std::string_view(text, static_cast<size_t>(size)));
            }
        } catch (...) {
            h.error = std::current_exception();
            XML_StopParser(h.parser, XML_FALSE);
        }
    });
    const auto read = mz_zip_reader_extract_to_callback(
        &archive, index,
        [](void* opaque, mz_uint64, const void* bytes, size_t size) -> size_t {
            auto& h = *static_cast<Header*>(opaque);
            if (size > static_cast<size_t>(std::numeric_limits<int>::max()) ||
                XML_Parse(h.parser, static_cast<const char*>(bytes), static_cast<int>(size), XML_FALSE) == XML_STATUS_ERROR) {
                return 0;
            }
            return size;
        },
        &header, 0);
    if (header.error) {
        std::rethrow_exception(header.error);
    }
    if (header.invalid || (!header.done && (!read || XML_Parse(header.parser, nullptr, 0, XML_TRUE) == XML_STATUS_ERROR))) {
        return u1c::fail(u1c::ErrorCode::MalformedInput, "invalid or oversized model header " + path);
    }
    header.xml += "</model>";
    return std::move(header.xml);
}

// Cache configuration entries only; model XML is streamed by BBS.
struct SourceEntries
{
    mz_zip_archive& archive;
    U1EntryCache&   cache;

    u1c::Result<std::string_view> read(std::string_view path)
    {
        const std::string name(path);
        const int         index = mz_zip_reader_locate_file(&archive, name.c_str(), nullptr, 0);
        if (index < 0) {
            return u1c::fail(u1c::ErrorCode::Required3mfEntryMissing, "could not locate 3MF entry " + name);
        }
        if (const auto found = cache.find(index); found != cache.end()) {
            return std::string_view(*found->second);
        }

        mz_zip_archive_file_stat stat{};
        if (!mz_zip_reader_file_stat(&archive, index, &stat)) {
            return u1c::fail(u1c::ErrorCode::InputReadFailed, "could not read 3MF entry information for " + name);
        }
        auto result = read_source_entry(archive, stat, path);
        if (!result) {
            return u1c::fail(result.error());
        }
        auto bytes = std::make_shared<const std::string>(std::move(result).value());
        return std::string_view(*cache.emplace(stat.m_file_index, std::move(bytes)).first->second);
    }
};

const Preset* select_u1_printer(const PresetCollection& printers)
{
    auto is_u1 = [](const Preset& preset) {
        const auto* model = preset.config.option<ConfigOptionString>("printer_model");
        return model && model->value == "Snapmaker U1";
    };
    // The preset dialog may leave the edited copy unchanged until reset.
    const Preset* current = printers.find_preset2(printers.get_selected_preset_name(), false);
    if (current && is_u1(*current)) {
        return current;
    }
    // Prefer the installed default variant when no U1 is currently selected.
    const Preset* fallback = printers.find_preset2("Snapmaker U1 (0.4 nozzle)", false);
    if (fallback && fallback->is_system && fallback->is_visible && is_u1(*fallback)) {
        return fallback;
    }
    // Name ordering makes selection independent of preset collection insertion order.
    const Preset* installed = nullptr;
    for (const Preset& preset : printers) {
        if (preset.is_visible && !preset.is_default && is_u1(preset) && (!installed || preset.name < installed->name)) {
            installed = &preset;
        }
    }
    if (installed) {
        return installed;
    }
    // Fall back to the default system U1 preset even when its variant is not enabled.
    return fallback && fallback->is_system && is_u1(*fallback) ? fallback : nullptr;
}

/** @return Project JSON encoding for a typed native configuration option. */
nlohmann::json preset_value(const ConfigOption& option)
{
    if (!option.is_scalar()) {
        return static_cast<const ConfigOptionVectorBase&>(option).vserialize();
    }
    if (option.type() == coString) {
        return static_cast<const ConfigOptionString&>(option).value;
    }
    return option.serialize();
}

/** @return Process-owned values, excluding identity and compatibility metadata. */
nlohmann::json process_values(const DynamicPrintConfig& config)
{
    auto values = nlohmann::json::object();
    for (const std::string& key : Preset::print_options()) {
        if (key == "inherits" || key == "print_settings_id" || key == "compatible_printers" || key == "compatible_printers_condition") {
            continue;
        }
        if (const ConfigOption* option = config.option(key)) {
            values[key] = preset_value(*option);
        }
    }
    return values;
}

/** @brief Restores printer-owned values and differences in the final preset group. */
void restore_printer(nlohmann::json& config, const U1PresetSnapshot::Printer& printer)
{
    config.update(printer.values);
    config["different_settings_to_system"].back() = printer.differences;
    config["inherits_group"].back()               = printer.inherits;
    config["printer_settings_id"]                 = printer.preset_name;
}

/** @brief Preserves kernel-applied keys and recalculates preset differences after restoring saved process values. */
u1c::Result<void> restore_process(nlohmann::json&                  config,
                                  const U1PresetSnapshot::Process& process,
                                  const std::vector<std::string>&  kernel_keys)
{
    const auto& values = process.values;
    const auto& parent = process.parent_values;
    for (auto it = values.begin(); it != values.end(); ++it) {
        if (std::find(kernel_keys.begin(), kernel_keys.end(), it.key()) == kernel_keys.end()) {
            config[it.key()] = it.value();
        }
    }

    auto&                    process_diff = config["different_settings_to_system"][0];
    std::vector<std::string> kernel_diff;
    if (!unescape_strings_cstyle(process_diff.get_ref<const std::string&>(), kernel_diff)) {
        return u1c::fail(u1c::ErrorCode::InvariantViolation, "Converted project has invalid process preset differences");
    }
    std::set<std::string> changed(kernel_diff.begin(), kernel_diff.end());
    for (const std::string& key : Preset::print_options()) {
        if (config.contains(key) && (values.contains(key) || parent.contains(key))) {
            if (!parent.contains(key) || config[key] != parent[key]) {
                changed.insert(key);
            } else {
                changed.erase(key);
            }
        }
    }
    process_diff                = escape_strings_cstyle(std::vector<std::string>(changed.begin(), changed.end()));
    config["inherits_group"][0] = process.inherits;
    config["print_settings_id"] = process.preset_name;
    if (process.compatible_printers_condition) {
        config["compatible_machine_expression_group"][0] = *process.compatible_printers_condition;
    }
    if (process.compatible_printers) {
        config["print_compatible_printers"] = *process.compatible_printers;
    }
    return {};
}

/** @return Converted settings with local printer and compatible saved process metadata. */
u1c::Result<std::string> restore_presets(std::string_view                bytes,
                                         const U1PresetSnapshot&         presets,
                                         const std::vector<std::string>& kernel_keys)
{
    auto config = nlohmann::json::parse(bytes, nullptr, false);
    if (!config.is_object() || !config.contains("filament_colour") || !config["filament_colour"].is_array() ||
        config["filament_colour"].empty()) {
        return u1c::fail(u1c::ErrorCode::InvariantViolation, "Converted project has invalid preset metadata");
    }

    // Preset groups contain the process, one entry per filament, and the printer.
    const size_t count = config["filament_colour"].size() + 2;
    for (const char* key : {"different_settings_to_system", "inherits_group", "compatible_machine_expression_group"}) {
        if (!config.contains(key)) {
            config[key] = nlohmann::json::array();
        }
        auto& group = config[key];
        if (!group.is_array() || group.size() > count ||
            !std::all_of(group.begin(), group.end(), [](const auto& value) { return value.is_string(); })) {
            return u1c::fail(u1c::ErrorCode::InvariantViolation, "Converted project has invalid preset groups");
        }
        while (group.size() < count) {
            group.push_back("");
        }
    }

    restore_printer(config, presets.printer);
    if (presets.process) {
        if (auto result = restore_process(config, *presets.process, kernel_keys); !result) {
            return u1c::fail(result.error());
        }
    }
    return config.dump();
}

/** @brief Dispatches one ZIP entry to the kernel and merges local presets into project settings. */
u1c::Result<U1EntryRead> read_converted_entry(u1c::ThreemfEngine&                   engine,
                                              const u1c::conv::EntryConversionPlan& plan,
                                              std::string&                          path,
                                              mz_zip_archive&                       archive,
                                              const mz_zip_archive_file_stat&       stat,
                                              U1EntryBytes                          source,
                                              const U1PresetSnapshot*               presets,
                                              U1EntryReportCollector*               report)
{
    const bool is_project_settings = boost::algorithm::iequals(path, PROJECT_SETTINGS);
    const bool is_model_settings   = boost::algorithm::iequals(path, MODEL_SETTINGS);
    if (!is_project_settings && !is_model_settings) {
        return U1EntryRead{std::move(source)};
    }

    if (!source) {
        auto bytes = read_source_entry(archive, stat, path);
        if (!bytes) {
            return u1c::fail(bytes.error());
        }
        source = std::make_shared<const std::string>(std::move(bytes).value());
    }
    auto convert = [&]() -> u1c::Result<u1c::conv::EntryEdit> {
        if (is_project_settings) {
            auto result = engine.convert_project_settings_with_process(*source, plan);
            if (!result) {
                return u1c::fail(result.error());
            }
            auto& converted = result.value();
            auto& edit      = converted.edit;
            if (presets && edit.operation != u1c::conv::EntryOperation::Remove) {
                const auto& bytes    = edit.operation == u1c::conv::EntryOperation::Keep ? *source : edit.bytes;
                auto        restored = restore_presets(bytes, *presets, converted.kernel_process_keys);
                if (!restored) {
                    return u1c::fail(restored.error());
                }
                edit.bytes     = std::move(restored).value();
                edit.operation = u1c::conv::EntryOperation::Replace;
            }
            if (report) {
                auto details = nlohmann::json::parse(converted.report_json, nullptr, false);
                if (presets && details.is_object()) {
                    details["machine"]["preserved_preset"] = presets->printer.preset_name;
                    details["machine"]["target_nozzle"]    = presets->printer.target_nozzle;
                    if (presets->process) {
                        details["process_preset"]["print_settings_id"] = presets->process->preset_name;
                    }
                }
                report->project = std::move(details);
            }
            return std::move(edit);
        }
        if (is_model_settings) {
            return engine.convert_model_settings(*source, plan);
        }
        return u1c::conv::EntryEdit{};
    };
    auto result = convert();
    if (!result) {
        return u1c::fail(result.error());
    }
    auto edit = std::move(result).value();
    for (const auto& warning : edit.warnings) {
        BOOST_LOG_TRIVIAL(warning) << "U1 conversion " << path << ": " << warning;
    }
    if (report && !edit.warnings.empty()) {
        report->warnings.try_emplace(stat.m_file_index, std::move(edit.warnings));
    }
    switch (edit.operation) {
    case u1c::conv::EntryOperation::Keep: return U1EntryRead{std::move(source)};
    case u1c::conv::EntryOperation::Replace: return U1EntryRead{std::make_shared<const std::string>(std::move(edit.bytes))};
    case u1c::conv::EntryOperation::Remove: break;
    }
    return u1c::fail(u1c::ErrorCode::InvariantViolation, "Unexpected U1 conversion operation for " + path);
}

/** @return The stored preset against which project differences are calculated. */
const Preset* preset_baseline(const PresetCollection& collection, const Preset& preset)
{ return preset.is_system ? collection.find_preset2(preset.name, false) : collection.get_preset_parent(preset); }

/** @return Serialized printer fields and their differences against the stored baseline. */
U1PresetSnapshot::Printer snapshot_printer(const PresetCollection& collection, const Preset& preset)
{
    U1PresetSnapshot::Printer snapshot;
    snapshot.preset_name   = preset.name;
    snapshot.inherits      = preset.is_system ? std::string() : preset.inherits();
    snapshot.values        = nlohmann::json::object();
    snapshot.target_nozzle = preset.config.opt_serialize("nozzle_diameter");

    const Preset*            parent = preset_baseline(collection, preset);
    std::vector<std::string> changed;
    for (const std::string& key : Preset::printer_options()) {
        if (key == "inherits" || key == "printer_settings_id" || key == "host_type" || key == "bbl_use_printhost" ||
            boost::algorithm::starts_with(key, "print_host") || boost::algorithm::starts_with(key, "printhost")) {
            continue;
        }
        const auto* option = preset.config.option(key);
        if (!option) {
            continue;
        }

        if (key == "bed_custom_texture" || key == "bed_custom_model") {
            snapshot.values[key] = option->serialize();
        } else {
            snapshot.values[key] = preset_value(*option);
        }
        const auto* baseline = parent ? parent->config.option(key) : nullptr;
        if (!baseline || option->serialize() != baseline->serialize()) {
            changed.push_back(key);
        }
    }
    snapshot.differences = escape_strings_cstyle(changed);
    return snapshot;
}

/** @return Serialized process fields, compatibility, and baseline values for the final merge. */
U1PresetSnapshot::Process snapshot_process(const PresetCollection& collection, const Preset& preset, const std::string& system_preset)
{
    U1PresetSnapshot::Process snapshot;
    snapshot.system_preset = system_preset;
    snapshot.preset_name   = preset.name;
    snapshot.inherits      = preset.is_system ? std::string() : preset.inherits();
    snapshot.values        = process_values(preset.config);
    const Preset* parent   = preset_baseline(collection, preset);
    snapshot.parent_values = parent ? process_values(parent->config) : nlohmann::json::object();

    if (const auto* condition = preset.config.option<ConfigOptionString>("compatible_printers_condition")) {
        snapshot.compatible_printers_condition = condition->value;
    }
    if (const auto* printers = preset.config.option<ConfigOptionStrings>("compatible_printers")) {
        snapshot.compatible_printers = printers->values;
    }
    return snapshot;
}

} // namespace

U1EntryConversionError::U1EntryConversionError(std::string message, u1c::ErrorCode code, std::string_view kernel_version)
    : m_message(std::move(message)), m_code(code), m_kernel_version(kernel_version)
{}

U1EntryConversionError::U1EntryConversionError(std::string prefix, const std::exception& failure, std::string_view kernel_version)
    : m_message(std::move(prefix) + failure.what()), m_kernel_version(kernel_version)
{}

std::string U1EntryConversionError::user_message() const
{
    const auto* message = file_error_message(m_code.value_or(u1c::ErrorCode::UnexpectedException));
    return message ? I18N::translate(message) : _u8L("Internal error.");
}

std::string U1EntryConversionError::diagnostic() const
{
    const auto  code     = m_code.value_or(u1c::ErrorCode::UnexpectedException);
    const char* category = file_error_message(code) ? "File" : "Internal";
    std::string details  = std::string("category=") + category + "\ncode=" + error_code_name(code) +
                           ", kind=" + error_kind_name(u1c::error_kind(code)) + "\nmessage=" + m_message +
                           "\nkernel_version=" + (m_kernel_version.empty() ? "unavailable" : m_kernel_version);
    if (m_code) {
        details += "\nkernel_error_code=" + std::to_string(static_cast<int>(code));
    }
    return details;
}

/** @return Saved U1 printer and compatible process settings, or an empty pointer without a matching printer. */
static std::shared_ptr<const U1PresetSnapshot> capture_u1_presets(const PresetBundle& bundle, const AppConfig& app_config)
{
    const Preset* target = select_u1_printer(bundle.printers);
    if (!target) {
        return {};
    }
    const auto*   nozzles = target->config.option<ConfigOptionFloats>("nozzle_diameter");
    const Preset* system  = nullptr;
    for (const Preset& candidate : bundle.printers) {
        const auto* model    = candidate.config.option<ConfigOptionString>("printer_model");
        const auto* diameter = candidate.config.option<ConfigOptionFloats>("nozzle_diameter");
        if (candidate.is_system && model && model->value == "Snapmaker U1" && nozzles && !nozzles->values.empty() && diameter &&
            !diameter->values.empty() &&
            std::all_of(nozzles->values.begin(), nozzles->values.end(), [&](double value) { return value == diameter->values.front(); }) &&
            (!system || candidate.name < system->name)) {
            system = &candidate;
        }
    }
    if (!system) {
        return {};
    }

    auto snapshot        = std::make_shared<U1PresetSnapshot>();
    snapshot->machine_id = system->name;
    snapshot->printer    = snapshot_printer(bundle.printers, *target);

    const auto*   default_profile = system->config.option<ConfigOptionString>("default_print_profile");
    const Preset* default_process = default_profile ? bundle.prints.find_preset2(default_profile->value, false) : nullptr;
    if (!default_process || !default_process->is_system) {
        return snapshot;
    }
    const auto target_profile     = bundle.printers.get_preset_with_vendor_profile(*target);
    auto       compatible_process = [&](const Preset* preset) {
        return preset && !preset->is_default && !preset->is_external && !preset->is_project_embedded &&
               is_compatible_with_printer(bundle.prints.get_preset_with_vendor_profile(*preset), target_profile);
    };

    const bool    current_target = target->name == bundle.printers.get_selected_preset_name();
    const Preset* process        = current_target ? bundle.prints.find_preset2(bundle.prints.get_selected_preset_name(), false) : nullptr;
    if (!compatible_process(process) && (current_target || app_config.get_bool("remember_printer_config"))) {
        const auto saved = app_config.get_printer_setting(target->name, PRESET_PRINT_NAME);
        process          = bundle.prints.find_preset2(saved, false);
    }
    if (!compatible_process(process)) {
        process = default_process;
    }
    if (compatible_process(process)) {
        snapshot->process = snapshot_process(bundle.prints, *process, default_process->name);
    }
    return snapshot;
}

U1EntryConversion& U1EntryConversion::instance()
{
    static U1EntryConversion conversion;
    return conversion;
}

void U1EntryConversion::reset()
{
    m_state.reset();
    m_pending_presets.reset();
    m_pending_archive_path.clear();
}

void U1EntryConversion::begin_import(std::string_view archive_path)
{
    auto presets = m_pending_archive_path == archive_path ? std::move(m_pending_presets) : nullptr;
    reset();
    m_state               = std::make_shared<U1EntryConversionState>();
    m_state->archive_path = archive_path;
    m_state->presets      = std::move(presets);
}

void U1EntryConversion::capture_presets(std::string_view archive_path, const PresetBundle& bundle, const AppConfig& app_config)
{
    m_pending_presets.reset();
    m_pending_archive_path = archive_path;
    m_pending_presets      = capture_u1_presets(bundle, app_config);
}

void U1EntryConversion::mark_config_applied(std::string_view archive_path)
{
    if (is_bound_to(archive_path) && m_state->project_converted && !failed()) {
        m_state->config_applied = true;
    }
}

std::optional<U1ConversionReport> U1EntryConversion::applied_report() const
{ return m_state && m_state->config_applied ? completed_report() : std::nullopt; }

namespace {
/** @brief Collects placement warnings under the root entry's ZIP index. */
void record_geometry_warnings(const std::shared_ptr<U1EntryConversionState>& state, const std::vector<std::string>& warnings)
{
    if (warnings.empty()) {
        return;
    }
    auto& saved = state->report->warnings[state->root_index];
    for (const auto& warning : warnings) {
        if (std::find(saved.begin(), saved.end(), warning) == saved.end()) {
            saved.push_back(warning);
            BOOST_LOG_TRIVIAL(warning) << "U1 conversion " << state->root_path << ": " << warning;
        }
    }
}
} // namespace

std::string U1EntryConversion::application() const { return m_state ? m_state->application : std::string{}; }

bool U1EntryConversion::finish_geometry(const std::vector<U1InstanceBounds>& instances, std::vector<std::array<double, 2>>& offsets)
{
    if (failed()) {
        return false;
    }
    if (!active()) {
        return true;
    }
    const auto state = m_state;
    try {
        std::vector<u1c::conv::InstanceBounds> bounds;
        bounds.reserve(instances.size());
        for (const auto& instance : instances) {
            u1c::conv::InstanceBounds entry{instance.object_id, instance.bounds, {}};
            entry.parts.reserve(instance.parts.size());
            for (const auto& part : instance.parts) {
                entry.parts.push_back({part.part_id, part.bounds});
            }
            bounds.push_back(std::move(entry));
        }
        auto finished = state->preset_generation->engine.finish_entry_geometry(bounds, *state->plan);
        if (!finished) {
            record_error(U1EntryConversionError("U1 placement failed: " + finished.error().message(), finished.error().code(),
                                                state->kernel_version));
            return false;
        }
        record_geometry_warnings(state, finished.value().warnings);
        offsets = std::move(finished.value().offsets);
        state->filament_remap = std::move(finished.value().filament_remap);
        state->plan.emplace(std::move(finished.value().plan));
    } catch (const std::exception& error) {
        record_error(U1EntryConversionError("U1 placement failed: ", error, state->kernel_version));
    } catch (...) {
        record_error(U1EntryConversionError("U1 placement failed", u1c::ErrorCode::UnknownException, state->kernel_version));
    }
    return !failed();
}

void U1EntryConversion::remap_model_references(Model& model, const std::vector<unsigned int>& remap)
{
    if (remap.empty()) {
        return;
    }
    const size_t            count = *std::max_element(remap.begin(), remap.end());
    EnforcerBlockerStateMap states;
    for (size_t i = 0; i < states.size(); ++i) {
        const auto mapped = i < remap.size() ? remap[i] : static_cast<unsigned int>(i);
        states[i]         = mapped < states.size() ? EnforcerBlockerType(mapped) : EnforcerBlockerType::NONE;
    }
    for (ModelObject* object : model.objects) {
        for (ModelVolume* volume : object->volumes) {
            volume->remap_extruder_ids(count, states);
        }
        for (auto& range : object->layer_config_ranges) {
            remap_model_config_filament_ids(range.second, remap, count);
        }
    }
    for (auto& plate : model.plates_custom_gcodes) {
        auto& commands = plate.second.gcodes;
        commands.erase(std::remove_if(commands.begin(), commands.end(),
                                      [&](CustomGCode::Item& command) {
                                          if (command.extruder <= 0 || static_cast<size_t>(command.extruder) >= remap.size()) {
                                              return false;
                                          }
                                          const auto mapped = remap[command.extruder];
                                          if (mapped == 0 && command.type == CustomGCode::ToolChange) {
                                              return true;
                                          }
                                          command.extruder = static_cast<int>(mapped);
                                          return false;
                                      }),
                       commands.end());
    }
}

bool U1EntryConversion::finish_import(Model& model)
{
    if (failed()) {
        return false;
    }
    if (!m_state || m_state->filament_remap.empty()) {
        return true;
    }
    try {
        remap_model_references(model, m_state->filament_remap);
        m_state->filament_remap.clear();
    } catch (const std::exception& error) {
        record_error(U1EntryConversionError("U1 filament remapping failed: ", error, m_state->kernel_version));
    } catch (...) {
        record_error(U1EntryConversionError("U1 filament remapping failed", u1c::ErrorCode::UnknownException, m_state->kernel_version));
    }
    return !failed();
}

bool U1EntryConversion::active() const { return m_state && m_state->plan.has_value(); }

bool U1EntryConversion::failed() const { return m_state && m_state->report->failed(); }

U1EntryRead U1EntryConversion::read_entry(mz_zip_archive& archive, const mz_zip_archive_file_stat& stat) const
{
    const std::shared_ptr<const U1EntryConversionState> state = m_state;
    if (!state) {
        return {};
    }
    if (state->report->failed()) {
        return {{}, true};
    }
    if (boost::algorithm::iends_with(std::string_view(stat.m_filename), ".model")) {
        return {};
    }
    const auto found  = state->source_entries.find(stat.m_file_index);
    auto       source = found == state->source_entries.end() ? U1EntryBytes{} : found->second;
    if (!state->plan) {
        return {std::move(source)};
    }

    std::string path = stat.m_filename;
    try {
        auto name = entry_name(archive, stat.m_file_index);
        if (!name) {
            state->report->record_error(U1EntryConversionError("U1 conversion failed for " + path + ": " + name.error().message(),
                                                               name.error().code(), state->kernel_version));
            return {{}, true};
        }
        path           = std::move(name).value();
        auto converted = read_converted_entry(state->preset_generation->engine, *state->plan, path, archive, stat, std::move(source),
                                              state->presets.get(), state->report.get());
        if (converted) {
            return std::move(converted).value();
        }
        state->report->record_error(U1EntryConversionError("U1 conversion failed for " + path + ": " + converted.error().message(),
                                                           converted.error().code(), state->kernel_version));
    } catch (const std::exception& failure) {
        state->report->record_error(U1EntryConversionError("U1 conversion failed for " + path + ": ", failure, state->kernel_version));
    } catch (...) {
        state->report->record_error(U1EntryConversionError("U1 conversion failed for " + path + ": unknown exception",
                                                           u1c::ErrorCode::UnknownException, state->kernel_version));
    }
    return {{}, true};
}

void U1EntryConversion::record_error(U1EntryConversionError error)
{
    if (m_state) {
        m_state->report->record_error(std::move(error));
    }
}

std::optional<U1EntryConversionError> U1EntryConversion::error() const
{
    if (!m_state) {
        return std::nullopt;
    }
    return m_state->report->error;
}

std::string format_u1_conversion_report(const std::string& report)
{
    auto j = nlohmann::json::parse(report, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
#ifndef NDEBUG
        return report;
#else
        return _u8L("Unable to display the conversion report.");
#endif
    }

    auto str = [](const nlohmann::json& o, const char* key) -> std::string {
        if (!o.is_object() || !o.contains(key) || o[key].is_null()) {
            return "-";
        }
        return o[key].is_string() ? o[key].get<std::string>() : o[key].dump();
    };

    std::string text;
    if (j.contains("machine")) {
        const auto& m = j["machine"];
        text += _u8L("Printer") + ": " + str(m, "source_printer") + " -> " + str(m, "selected") + "\n";
        // Older reports only contain the nozzle detected in the source project.
        text += _u8L("Nozzle diameter") + ": " + str(m, m.contains("target_nozzle") ? "target_nozzle" : "detected_nozzle") + "\n";
    }
    if (j.contains("filament_slots") && j["filament_slots"].is_array() && !j["filament_slots"].empty()) {
        text += "\n" + _u8L("Filament mapping") + ":\n";
        for (const auto& s : j["filament_slots"]) {
            int slot = s.contains("output_slot") && s["output_slot"].is_number_integer() ? s["output_slot"].get<int>() + 1 : 0;
            text += "  " + std::to_string(slot) + ". " + str(s, "source_name") + " (" + str(s, "source_type") + ") -> " + str(s, "preset") +
                    "\n";
        }
    }

    if (j.contains("process_preset")) {
        const auto& p = j["process_preset"];
        text += "\n" + _u8L("Process preset") + ": " + str(p, "source") + " -> " + str(p, "print_settings_id") + "\n";
    }
    if (j.contains("craft") && j["craft"].contains("total")) {
        text += Slic3r::format(_u8L("Migrated process settings: %s"), str(j["craft"], "total")) + "\n";
    }

#ifndef NDEBUG
    const size_t n_warn = j.contains("warnings") && j["warnings"].is_array() ? j["warnings"].size() : 0;
    text += "\n" + Slic3r::format(_u8L("Warnings (%d)"), n_warn) + ":\n";
    if (n_warn == 0) {
        text += "  " + _u8L("None") + "\n";
    } else {
        for (const auto& w : j["warnings"]) {
            text += "  - " + (w.is_string() ? w.get<std::string>() : w.dump()) + "\n";
        }
    }
#endif
    return text;
}

std::optional<U1ConversionReport> U1EntryConversion::completed_report() const
{
    if (!m_state || !m_state->project_converted) {
        return std::nullopt;
    }

    const auto& report = m_state->report;
    if (report->error) {
        return std::nullopt;
    }
    auto details = report->project;
    if (!details.is_object()) {
        return U1ConversionReport{};
    }

    auto& warnings = details["warnings"];
    warnings       = nlohmann::json::array();
    for (const auto& entry : report->warnings) {
        for (const auto& warning : entry.second) {
            warnings.push_back(warning);
        }
    }
    return U1ConversionReport{details.dump(), warnings.size()};
}

bool U1EntryConversion::is_bound_to(std::string_view archive_path) const noexcept
{ return m_state && std::string_view(m_state->archive_path) == archive_path; }

void U1EntryConversion::release_reader(std::string_view archive_path)
{
    if (m_pending_archive_path == archive_path) {
        m_pending_presets.reset();
        m_pending_archive_path.clear();
    }
    if (is_bound_to(archive_path)) {
        m_state->plan.reset();
        m_state->preset_generation.reset();
        m_state->source_entries.clear();
        m_state->root_path.clear();
        m_state->application.clear();
        m_state->root_index = 0;
        m_state->kernel_version.clear();
        m_state->presets.reset();
    }
}

void U1EntryConversion::mark_project_converted(std::string_view archive_path)
{
    if (is_bound_to(archive_path) && !m_state->report->failed()) {
        m_state->project_converted = true;
    }
}

bool U1EntryConversion::prepare_reader(mz_zip_archive& archive, std::string root_path, std::string_view archive_path)
{
    if (!is_bound_to(archive_path)) {
        return false;
    }
    auto state   = m_state;
    auto presets = state->presets;
    auto report  = state->report;
    if (report->failed() || state->plan || mz_zip_reader_locate_file(&archive, PROJECT_SETTINGS, nullptr, 0) < 0) {
        return !report->failed();
    }

    SourceEntries source{archive, state->source_entries};
    const char*   failure_prefix = "Could not probe 3MF for U1 conversion: ";
    auto&         kernel_version = state->kernel_version;
    try {
        auto prepare = [&]() -> u1c::Result<void> {
            static Library library;
            if (!library.engine) {
                return {};
            }
            if (!root_path.empty() && root_path.front() == '/') {
                root_path.erase(0, 1);
            }

            // Route signed archives through standard import to preserve their signed contents.
            const auto count = mz_zip_reader_get_num_files(&archive);
            for (mz_uint index = 0; index < count; ++index) {
                auto name = entry_name(archive, index);
                if (!name) {
                    return u1c::fail(name.error());
                }
                if (boost::algorithm::istarts_with(name.value(), "_xmlsignatures/")) {
                    BOOST_LOG_TRIVIAL(info) << "Using standard 3MF import for project with " << name.value();
                    return {};
                }
            }

            auto* engine    = library.engine;
            kernel_version  = engine->version();
            const int root_index = find_root_entry(archive, root_path);
            if (root_index < 0) {
                return u1c::fail(u1c::ErrorCode::Required3mfEntryMissing, "missing root model " + root_path);
            }
            auto root_model = read_model_header(archive, static_cast<mz_uint>(root_index), root_path);
            if (!root_model) {
                return u1c::fail(root_model.error());
            }
            auto project_settings = source.read(PROJECT_SETTINGS);
            if (!project_settings) {
                return u1c::fail(project_settings.error());
            }
            auto probe = engine->probe_project(root_model.value(), project_settings.value());
            if (!probe) {
                return u1c::fail(probe.error());
            }
            if (probe.value().is_snapmaker()) {
                return {};
            }

            failure_prefix = "Could not prepare U1 entry conversion: ";
            std::optional<std::string_view> model_settings;
            if (mz_zip_reader_locate_file(&archive, MODEL_SETTINGS, nullptr, 0) >= 0) {
                auto settings = source.read(MODEL_SETTINGS);
                if (!settings) {
                    return u1c::fail(settings.error());
                }
                model_settings = settings.value();
            }
            const u1c::conv::ProjectInput input{project_settings.value(), model_settings, {root_path, root_model.value()}};

            // Apply source project changes over the saved U1 process baseline when available.
            nlohmann::json options{{"conversion_mode", "modified"}};
            if (presets) {
                options["machine_id"] = presets->machine_id;
                if (presets->process) {
                    options["process_preset"] = presets->process->system_preset;
                    options["process_config"] = presets->process->values;
                }
            }

            auto acquired = library.acquire_presets();
            if (!acquired) {
                return u1c::fail(acquired.error());
            }

            auto       preset_directory = std::move(acquired).value();
            const auto options_json     = options.dump();
            auto       prepared         = engine->prepare_entry_conversion(input, options_json);

            if (!prepared) {
                return u1c::fail(prepared.error());
            }
            auto application = engine->entry_application(prepared.value());
            if (!application) {
                return u1c::fail(application.error());
            }
            state->application   = std::move(application).value();
            state->root_index        = static_cast<mz_uint>(root_index);
            state->root_path         = std::move(root_path);
            state->preset_generation = std::move(preset_directory);
            // Publish the plan only after its supporting resources are installed.
            state->plan.emplace(std::move(prepared).value());
            return {};
        }();
        if (!prepare) {
            report->record_error(
                U1EntryConversionError(std::string(failure_prefix) + prepare.error().message(), prepare.error().code(), kernel_version));
        }
    } catch (const std::exception& failure) {
        report->record_error(U1EntryConversionError(failure_prefix, failure, kernel_version));
    } catch (...) {
        report->record_error(
            U1EntryConversionError(std::string(failure_prefix) + "unknown exception", u1c::ErrorCode::UnknownException, kernel_version));
    }
    return !report->failed();
}

} // namespace Slic3r
