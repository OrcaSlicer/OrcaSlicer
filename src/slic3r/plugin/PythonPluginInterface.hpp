#ifndef slic3r_PythonPluginInterface_hpp_
#define slic3r_PythonPluginInterface_hpp_

#include <atomic>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include <nlohmann/json.hpp>

#include <libslic3r/LifecycleEvents.hpp>

namespace Slic3r {

enum class PluginCapabilityType { PrinterConnection = 0, Pages, Analysis, Importer, Exporter, Visualization, Script, SlicingPipeline, ResourceTexture, ResourcePrinterAsset, Calibration, Unknown };

struct PluginCapabilityId
{
    PluginCapabilityType type = PluginCapabilityType::Unknown;
    std::string          name;
    std::string          plugin_key;

    bool empty() const { return type == PluginCapabilityType::Unknown || name.empty() || plugin_key.empty(); }
    friend bool operator==(const PluginCapabilityId& lhs, const PluginCapabilityId& rhs)
    {
        return lhs.type == rhs.type && lhs.name == rhs.name && lhs.plugin_key == rhs.plugin_key;
    }
    friend bool operator<(const PluginCapabilityId& lhs, const PluginCapabilityId& rhs)
    {
        if (lhs.plugin_key != rhs.plugin_key)
            return lhs.plugin_key < rhs.plugin_key;
        if (lhs.name != rhs.name)
            return lhs.name < rhs.name;
        return lhs.type < rhs.type;
    }
};

inline std::string plugin_capability_type_to_string(PluginCapabilityType type)
{
    switch (type) {
    case PluginCapabilityType::PrinterConnection: return "printer-connection";
    case PluginCapabilityType::Pages: return "pages";
    case PluginCapabilityType::Analysis: return "analysis";
    case PluginCapabilityType::Importer: return "importer";
    case PluginCapabilityType::Exporter: return "exporter";
    case PluginCapabilityType::Visualization: return "visualization";
    case PluginCapabilityType::Script: return "script";
    case PluginCapabilityType::SlicingPipeline: return "slicing-pipeline";
    case PluginCapabilityType::ResourceTexture: return "resource-texture";
    case PluginCapabilityType::ResourcePrinterAsset: return "resource-printer-asset";
    case PluginCapabilityType::Calibration: return "calibration";
    default: return "unknown";
    }
}

inline std::string plugin_capability_type_display_name(PluginCapabilityType type)
{
    switch (type) {
    case PluginCapabilityType::PrinterConnection: return "Printer connection";
    case PluginCapabilityType::Pages: return "Pages";
    case PluginCapabilityType::Analysis: return "Analysis";
    case PluginCapabilityType::Importer: return "Importer";
    case PluginCapabilityType::Exporter: return "Exporter";
    case PluginCapabilityType::Visualization: return "Visualization";
    case PluginCapabilityType::Script: return "Script";
    case PluginCapabilityType::SlicingPipeline: return "Slicing Pipeline";
    case PluginCapabilityType::ResourceTexture: return "Resource Texture";
    case PluginCapabilityType::ResourcePrinterAsset: return "Resource Printer Asset";
    case PluginCapabilityType::Calibration: return "Calibration";
    default: return "Unknown";
    }
}

inline PluginCapabilityType plugin_capability_type_from_string(std::string_view value)
{
    auto to_lower = [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); };
    std::string lowered;
    lowered.reserve(value.size());
    for (unsigned char ch : value) {
        lowered.push_back(to_lower(ch));
    }

    if (lowered == "printer-connection")
        return PluginCapabilityType::PrinterConnection;
    if (lowered == "pages")
        return PluginCapabilityType::Pages;
    if (lowered == "analysis")
        return PluginCapabilityType::Analysis;
    if (lowered == "importer")
        return PluginCapabilityType::Importer;
    if (lowered == "exporter")
        return PluginCapabilityType::Exporter;
    if (lowered == "visualization")
        return PluginCapabilityType::Visualization;
    if (lowered == "script")
        return PluginCapabilityType::Script;
    if (lowered == "slicing-pipeline")
        return PluginCapabilityType::SlicingPipeline;
    if (lowered == "resource-texture")
        return PluginCapabilityType::ResourceTexture;
    if (lowered == "resource-printer-asset")
        return PluginCapabilityType::ResourcePrinterAsset;
    if (lowered == "calibration")
        return PluginCapabilityType::Calibration;
    return PluginCapabilityType::Unknown;
}

struct PluginContext
{ std::string orca_version; };

enum class PluginResult { Success, Skipped, RecoverableError, FatalError };

struct ExecutionResult
{
    PluginResult status = PluginResult::Success;
    std::string message;
    std::string data;

    static ExecutionResult success(std::string message = {}, std::string data = {})
    { return {PluginResult::Success, std::move(message), std::move(data)}; }

    static ExecutionResult skipped(std::string message = {})
    {
        return {PluginResult::Skipped, std::move(message), {}};
    }

    static ExecutionResult failure(PluginResult status, std::string message, std::string data = {})
    { return {status, std::move(message), std::move(data)}; }
};

[[nodiscard]] inline std::uint64_t next_plugin_capability_instance_id() noexcept
{
    static std::atomic<std::uint64_t> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}

class PluginCapabilityInterface
{
public:
    class RefCounter
    {
    public:
        explicit RefCounter(const PluginCapabilityInterface& iface) : m_iface(&iface) { m_iface->increment(); }

        ~RefCounter() { m_iface->decrement(); }

        RefCounter(const RefCounter&)            = delete;
        RefCounter& operator=(const RefCounter&) = delete;

    private:
        const PluginCapabilityInterface* m_iface;
    };

    virtual ~PluginCapabilityInterface() = default;

    // DO NOT CALL THESE OUTSIDE THE LOADER'S MATERIALIZATION BLOCK. get_name() is pure virtual and
    // always implemented in Python: the trampoline routes it through PYBIND11_OVERRIDE_PURE, so every
    // call acquires the GIL, dispatches into the plugin, and opens a filesystem-enforcement scope.
    // Capability lookup is by name and runs under the plugin registry lock, so calling this on a
    // lookup would hold that lock while taking the GIL — inverting the lock order against plugin
    // dispatch on the slicing threads — and it is undefined after the interpreter is finalized.
    // get_type() is virtual with a C++ default that the typed bases override in C++, but the untyped
    // trampoline still routes it to Python, so it is only GIL-free by accident of the base chosen.
    //
    // The loader resolves both exactly once, at materialization, under the GIL it already holds, and
    // caches them below. Everything else reads name()/type().
    virtual std::string get_name() const = 0;                                               // required — overridden in Python
    virtual PluginCapabilityType get_type() const { return PluginCapabilityType::Unknown; } // optional — typed bases override

    // Every capability is configurable and always gets the host's default JSON editor over its
    // stored config; this only says whether it supplies its own UI *instead of* that editor.
    // get_config_ui() is called only when it returns true.
    virtual bool has_config_ui() const { return false; }
    // An HTML snippet for the custom configuration UI. An empty or throwing result is treated as
    // "no custom UI" and falls back to the default JSON editor.
    virtual std::string get_config_ui() const { return ""; }

    // The config the "Restore defaults" action writes back. Not overridden -> an empty object, which
    // is right for a capability that keeps its stored config sparse and applies its own defaults on
    // read. Override it to write an explicit starting config instead (e.g. to seed a form UI with
    // every field present). The host neither invents nor validates this value.
    virtual nlohmann::json get_default_config() const { return nlohmann::json::object(); }

    virtual void on_load() {}
    virtual void on_unload() {}
    virtual void on_cancelled() {}

    virtual void on_lifecycle_event(LifecycleEvent event, const LifecycleEventContext& ctx) { (void) event; (void) ctx; }

    // ── C++-only host state, never exposed to Python. Set by the loader at materialization. ──
    //
    // The capability owns its own identity and enable flag: they are read once under the GIL, live
    // exactly as long as the capability does, and are discarded with it on unload. Nothing about a
    // capability outlives the capability — the durable record is the .install_state.json sidecar.

    // Cached identity. Plain C++ reads, safe under any lock and after the interpreter is gone. Also
    // doubles as the audited capability name (paired with audit_plugin_key()) so host APIs invoked
    // from Python can tell which capability they are serving.
    const std::string&   name() const { return m_name; }
    PluginCapabilityType type() const { return m_type; }
    PluginCapabilityId   identity() const { return {m_type, m_name, m_audit_plugin_key}; }
    void                 set_resolved_identity(std::string name, PluginCapabilityType type)
    {
        m_name = std::move(name);
        m_type = type;
    }

    // Logical enable/disable. A disabled capability stays loaded but is skipped by consumers.
    // Atomic because dispatch reads it off a shared_ptr handed out by the manager, i.e. without the
    // registry lock held. Seeded from the sidecar at load; PluginManager writes it through on change.
    bool is_enabled() const { return m_enabled.load(std::memory_order_acquire); }
    void set_enabled(bool enabled) { m_enabled.store(enabled, std::memory_order_release); }

    // Whether this capability supplies its own config UI (has_config_ui()), resolved once at
    // materialization under the GIL and cached here. Plain C++ read so the GUI can decide between
    // the capability's custom UI and the host's default JSON editor without touching Python.
    bool config_ui_available() const { return m_config_ui_available; }
    void set_config_ui_available(bool available) { m_config_ui_available = available; }

    // The owning package (PluginDescriptor::plugin_key), the canonical runtime id. Also scopes
    // filesystem enforcement for trampoline calls.
    void set_audit_plugin_key(std::string key) { m_audit_plugin_key = std::move(key); }
    const std::string& audit_plugin_key() const { return m_audit_plugin_key; }

    void increment() const { m_refs.fetch_add(1, std::memory_order_acq_rel); }
    void decrement() const { m_refs.fetch_sub(1, std::memory_order_acq_rel); }
    int ref_count() const { return m_refs.load(std::memory_order_acquire); }

    // Identifies this materialized capability instance for its whole lifetime. A reload creates a new
    // object and therefore a new id, so retained handles can reject a same-named replacement without
    // holding the Python capability alive.
    std::uint64_t instance_id() const noexcept { return m_instance_id; }

private:
    std::string m_name;
    PluginCapabilityType m_type = PluginCapabilityType::Unknown;
    std::atomic<bool> m_enabled{true};
    bool m_config_ui_available = false;
    std::string m_audit_plugin_key;

    mutable std::atomic<int> m_refs{0};
    const std::uint64_t m_instance_id = next_plugin_capability_instance_id();
};

} // namespace Slic3r

#endif /* slic3r_PythonPluginInterface_hpp_ */
