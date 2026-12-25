#pragma once

#include <array>
#include <cstddef>
#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <miniz.h>

namespace u1c {
enum class ErrorCode;
}

namespace Slic3r {

class Model;
class AppConfig;
class PresetBundle;

struct U1PresetSnapshot;

/** @brief Exposes a localized message and technical diagnostics for conversion failures. */
class U1EntryConversionError
{
public:
    U1EntryConversionError(std::string message, u1c::ErrorCode code, std::string_view kernel_version = {});
    U1EntryConversionError(std::string prefix, const std::exception& failure, std::string_view kernel_version);

    std::optional<u1c::ErrorCode> code() const noexcept { return m_code; }
    std::string                   user_message() const;
    std::string                   diagnostic() const;

private:
    std::string                   m_message;
    std::optional<u1c::ErrorCode> m_code;
    std::string                   m_kernel_version;
};

using U1EntryBytes = std::shared_ptr<const std::string>;

/** @brief Distinguishes converted bytes and conversion failures from a standard ZIP read. */
struct U1EntryRead
{
    U1EntryBytes bytes;
    bool         failed  = false;
};

/** @brief Holds conversion details and the warning count for the GUI. */
struct U1ConversionReport
{
    std::string report_json;
    std::size_t warning_count = 0;
};

/** @return Localized report text for the GUI. */
std::string format_u1_conversion_report(const std::string& report);

struct U1PartBounds
{
    std::string           part_id;
    std::array<double, 5> bounds;
};

struct U1InstanceBounds
{
    std::string                          object_id;
    std::optional<std::array<double, 5>> bounds;
    std::vector<U1PartBounds>            parts;
};

struct U1EntryConversionState;

/** @brief Manages one file conversion at a time; concurrent and reentrant imports are unsupported. */
class U1EntryConversion
{
public:
    static U1EntryConversion& instance();
    U1EntryConversion(const U1EntryConversion&)            = delete;
    U1EntryConversion& operator=(const U1EntryConversion&) = delete;

    /** @brief Clears the previous file's results and any pending preset snapshot. */
    void reset();
    /** @brief Starts a fresh file, consuming only its pending preset snapshot. */
    void begin_import(std::string_view archive_path);
    bool is_bound_to(std::string_view archive_path) const noexcept;
    /** @brief Captures the local baseline for the next import of this file. */
    void capture_presets(std::string_view archive_path, const PresetBundle& bundle, const AppConfig& app_config);
    /** @return Whether preparation succeeded or conversion was unnecessary; requires a matching file. */
    bool prepare_reader(mz_zip_archive& archive, std::string root_path, std::string_view archive_path);
    /** @return Application metadata selected by the kernel. */
    std::string application() const;
    /** @brief Completes placement before project settings are converted. */
    bool finish_geometry(const std::vector<U1InstanceBounds>& instances, std::vector<std::array<double, 2>>& offsets);
    /** @brief Applies pending numbering to native model data after configuration entries have been converted. */
    bool finish_import(Model& model);
    /** @brief Remaps paint, height ranges and layer commands; object and part settings are already converted. */
    static void remap_model_references(Model& model, const std::vector<unsigned int>& remap);
    bool active() const;
    bool failed() const;
    /** @return Supplied entry bytes, a conversion failure, or a standard ZIP read request. */
    U1EntryRead read_entry(mz_zip_archive& archive, const mz_zip_archive_file_stat& stat) const;
    void        release_reader(std::string_view archive_path);
    void        mark_project_converted(std::string_view archive_path);
    void        mark_config_applied(std::string_view archive_path);
    /** @return A completed report only after the GUI applies the imported configuration. */
    std::optional<U1ConversionReport> applied_report() const;

    /** @brief Retains the first failure for the active import. */
    void                                  record_error(U1EntryConversionError error);
    std::optional<U1EntryConversionError> error() const;

    /** @return A report after the importer marks conversion complete, or an empty optional. */
    std::optional<U1ConversionReport> completed_report() const;

private:
    U1EntryConversion() = default;
    std::shared_ptr<U1EntryConversionState> m_state;
    std::string                            m_pending_archive_path;
    std::shared_ptr<const U1PresetSnapshot> m_pending_presets;
};

} // namespace Slic3r
