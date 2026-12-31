#ifndef slic3r_PrinterAgentPluginCapability_hpp_
#define slic3r_PrinterAgentPluginCapability_hpp_

#include "../../PythonPluginInterface.hpp"

#include "slic3r/Utils/IPrinterAgent.hpp"
#include "slic3r/Utils/IPrinterFileOperations.hpp"
#include <pybind11/pybind11.h>
#include "slic3r/Utils/bambu_networking.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

namespace Slic3r {

// A printer-agent plugin capability implements IPrinterAgent directly: the host
// drives it through the native IPrinterAgent surface and the Python plugin
// overrides the individual operations. The capability is registered with the
// NetworkAgentFactory and handed out as the live IPrinterAgent for the selected
// printer agent.
class PrinterAgentPluginCapability : public PluginCapabilityInterface, public IPrinterAgent
{
public:
    ~PrinterAgentPluginCapability() override;

    static void RegisterBindings(pybind11::module_& module);

    PluginCapabilityType get_type() const override { return PluginCapabilityType::PrinterConnection; }

    // set_cloud_agent is the host-managed dependency injection point — the host hands the
    // capability its ICloudServiceAgent — so it is the one operation kept native here. Optional
    // operations inherit IPrinterAgent's defaults; the remaining operations are plugin-defined.
    void set_cloud_agent(std::shared_ptr<ICloudServiceAgent> cloud) final override { (void) cloud; }

    bool supports_feature(const std::string& dev_id, const std::string& feature) const override
    {
        (void) dev_id;
        (void) feature;
        return false;
    }

    PrinterStorageActions storage_actions(const std::string& dev_id) const override;

    // File bridge overrides. Batch operations stay inherited (unsupported/false), so the filesystem
    // uses its sequential per-file fallback for this capability.
    PrinterFileCapabilities file_capabilities(const std::string& dev_id) const final override;
    int list_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::string& path, std::size_t offset,
                           PrinterFileListFn callback) final override;
    int get_printer_file_thumbnail(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                                   PrinterFileThumbnailFn callback) final override;
    int read_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path, std::uint64_t size,
                          PrinterFileChunkFn chunk, PrinterFileReadFn done) final override;
    int delete_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                            PrinterFileDeleteFn callback) final override;
    int get_printer_file_metadata(const std::string& dev_id, const std::string& path,
                                  PrinterFileMetadataFn callback) final override;
    int read_project_file(const std::string& dev_id, const std::string& rel_path, PrinterProjectFileFn callback) final override;
    int move_printer_file(const std::string& dev_id, const std::string& path, const std::string& to,
                          PrinterFileChangeFn callback) final override;
    int make_printer_directory(const std::string& dev_id, const std::string& path, PrinterFileChangeFn callback) final override;
    int remove_printer_directory(const std::string& dev_id, const std::string& path, PrinterFileChangeFn callback) final override;

    // Host wiring, used by PluginLoader and the file bridge.
    void set_file_runtime_self(const std::shared_ptr<PrinterAgentPluginCapability>& self);
    std::shared_ptr<PrinterAgentPluginCapability> file_runtime_self() const;
    void initialize_file_hooks();
    std::uint32_t file_hook_mask() const noexcept { return m_file_hook_mask.load(std::memory_order_acquire); }
    bool file_hooks_initialized() const noexcept { return m_file_hooks_initialized.load(std::memory_order_acquire); }

    AgentInfo get_agent_info() override = 0;

    int connect_printer(const PrinterConnectionParams& params) override                                                                 = 0;
    int send_message(std::string dev_id, std::string json_str, int qos, int flag) override                                              = 0;
    int send_message_to_printer(std::string dev_id, std::string json_str, int qos, int flag) override                                   = 0;
    bool start_discovery(bool start, bool sending) override                                                                             = 0;
    int bind_detect(std::string dev_ip, std::string sec_link, detectResult& detect) override                                            = 0;
    std::string get_user_selected_machine() override                                                                                    = 0;
    int set_user_selected_machine(std::string dev_id) override                                                                          = 0;
    int start_send_gcode_to_sdcard(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn) override = 0;
    int start_local_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn) override                            = 0;

    int set_server_callback(OnServerErrFn fn) override                                                                   = 0;
    int start_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn) override = 0;
    int start_local_print_with_record(PrintParams params,
                                      OnUpdateStatusFn update_fn,
                                      WasCancelledFn cancel_fn,
                                      OnWaitFn wait_fn) override                                                         = 0;
    int start_sdcard_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn) override            = 0;

    int set_on_ssdp_msg_fn(OnMsgArrivedFn fn) override                 = 0;
    int set_on_printer_connected_fn(OnPrinterConnectedFn fn) override  = 0;
    int set_on_subscribe_failure_fn(GetSubscribeFailureFn fn) override = 0;
    int set_on_message_fn(OnMessageFn fn) override                     = 0;
    int set_on_user_message_fn(OnMessageFn fn) override                = 0;
    int set_on_local_connect_fn(OnLocalConnectedFn fn) override        = 0;
    int set_on_local_message_fn(OnMessageFn fn) override               = 0;
    int set_queue_on_main_fn(QueueOnMainFn fn) override                = 0;

private:
    mutable std::mutex                          m_file_self_mutex;
    std::weak_ptr<PrinterAgentPluginCapability> m_file_self;
    std::atomic<std::uint32_t>                  m_file_hook_mask{0};
    std::atomic<bool>                           m_file_hooks_initialized{false};
};

} // namespace Slic3r

#endif /* slic3r_PrinterAgentPluginCapability_hpp_ */
