#include <memory>
#include <string>
#include <stdexcept>
#include <utility>
#include <vector>
#include <mutex>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <wx/wx.h>
#include <type_traits>
#include "FileTransferUtils.hpp"
#include "PrinterCommLogger.hpp"

namespace Slic3r {

FileTransferModule::FileTransferModule(ModuleHandle networking_module, int required_abi_version) : networking_(networking_module)
{
    // basic
    ft_abi_version        = sym_lookup<fn_ft_abi_version>(networking_, "ft_abi_version");
    ft_free               = sym_lookup<fn_ft_free>(networking_, "ft_free");
    ft_job_result_destroy = sym_lookup<fn_ft_job_result_destroy>(networking_, "ft_job_result_destroy");
    ft_job_msg_destroy    = sym_lookup<fn_ft_job_msg_destroy>(networking_, "ft_job_msg_destroy");

    // tunnel
    ft_tunnel_create        = sym_lookup<fn_ft_tunnel_create>(networking_, "ft_tunnel_create");
    ft_tunnel_retain        = sym_lookup<fn_ft_tunnel_retain>(networking_, "ft_tunnel_retain");
    ft_tunnel_release       = sym_lookup<fn_ft_tunnel_release>(networking_, "ft_tunnel_release");
    ft_tunnel_start_connect = sym_lookup<fn_ft_tunnel_start_connect>(networking_, "ft_tunnel_start_connect");
    ft_tunnel_sync_connect  = sym_lookup<fn_ft_tunnel_sync_connect>(networking_, "ft_tunnel_sync_connect");
    ft_tunnel_set_status_cb = sym_lookup<fn_ft_tunnel_set_status_cb>(networking_, "ft_tunnel_set_status_cb");
    ft_tunnel_shutdown      = sym_lookup<fn_ft_tunnel_shutdown>(networking_, "ft_tunnel_shutdown");

    // job
    ft_job_create        = sym_lookup<fn_ft_job_create>(networking_, "ft_job_create");
    ft_job_retain        = sym_lookup<fn_ft_job_retain>(networking_, "ft_job_retain");
    ft_job_release       = sym_lookup<fn_ft_job_release>(networking_, "ft_job_release");
    ft_job_set_result_cb = sym_lookup<fn_ft_job_set_result_cb>(networking_, "ft_job_set_result_cb");
    ft_job_get_result    = sym_lookup<fn_ft_job_get_result>(networking_, "ft_job_get_result");
    ft_tunnel_start_job  = sym_lookup<fn_ft_tunnel_start_job>(networking_, "ft_tunnel_start_job");
    ft_job_cancel        = sym_lookup<fn_ft_job_cancel>(networking_, "ft_job_cancel");

    ft_job_set_msg_cb  = sym_lookup<fn_ft_job_set_msg_cb>(networking_, "ft_job_set_msg_cb");
    ft_job_try_get_msg = sym_lookup<fn_ft_job_try_get_msg>(networking_, "ft_job_try_get_msg");
    ft_job_get_msg     = sym_lookup<fn_ft_job_get_msg>(networking_, "ft_job_get_msg");
}

namespace {

struct NativeCallbackState
{
    std::mutex              mutex;
    std::condition_variable cv;
    int                     active = 0;
};

NativeCallbackState& native_callback_state()
{
    static NativeCallbackState state;
    return state;
}

struct NativeCallbackGuard
{
    NativeCallbackGuard()
    {
        NativeCallbackState& state = native_callback_state();
        std::lock_guard<std::mutex> lock(state.mutex);
        ++state.active;
    }
    ~NativeCallbackGuard()
    {
        NativeCallbackState& state = native_callback_state();
        std::lock_guard<std::mutex> lock(state.mutex);
        --state.active;
        if (state.active == 0)
            state.cv.notify_all();
    }
};

std::mutex& callback_controls_mutex()
{
    static std::mutex mutex;
    return mutex;
}

std::vector<std::shared_ptr<void>>& callback_controls()
{
    static std::vector<std::shared_ptr<void>> controls;
    return controls;
}

void destroy_job_result(FileTransferModule* module, ft_job_result& result) noexcept
{
    if (!module)
        return;
    try {
        if (module->ft_job_result_destroy) {
            module->ft_job_result_destroy(&result);
        } else if (module->ft_free) {
            if (result.json)
                module->ft_free((void*) result.json);
            if (result.bin)
                module->ft_free((void*) result.bin);
        }
    } catch (...) {
    }
    result.json = nullptr;
    result.bin  = nullptr;
    result.bin_size = 0;
}

void destroy_job_msg(FileTransferModule* module, ft_job_msg& msg) noexcept
{
    if (!module)
        return;
    try {
        if (module->ft_job_msg_destroy)
            module->ft_job_msg_destroy(&msg);
        else if (module->ft_free && msg.json)
            module->ft_free((void*) msg.json);
    } catch (...) {
    }
    msg.json = nullptr;
}

} // namespace

namespace detail {
void retain_callback_control(std::shared_ptr<void> control)
{
    if (!control)
        return;
    std::lock_guard<std::mutex> lock(callback_controls_mutex());
    callback_controls().push_back(std::move(control));
}

void release_callback_controls() noexcept
{
    std::vector<std::shared_ptr<void>> controls;
    {
        std::lock_guard<std::mutex> lock(callback_controls_mutex());
        controls.swap(callback_controls());
    }
    // Destroyed outside the lock while the module is no longer accessible to callbacks.
}

void wait_for_transfer_callbacks()
{
    NativeCallbackState& state = native_callback_state();
    std::unique_lock<std::mutex> lock(state.mutex);
    state.cv.wait(lock, [&state]() { return state.active == 0; });
}
} // namespace detail

struct FileTransferTunnel::Control
{
    std::mutex              mutex;
    bool                    closing = false;
    FileTransferModule*     module  = nullptr;
    int                         status  = 0;
    FileTransferTunnel::ConnectionCb   conn_cb;
    FileTransferTunnel::TunnelStatusCb status_cb;
};

FileTransferTunnel::FileTransferTunnel(FileTransferModule &m, const std::string &url)
    : m_(&m)
    , control_(std::make_shared<Control>())
{
    control_->module = &m;
    // Guard against missing symbols in older Bambu networking plugins.
    // These symbols were added in a newer plugin ABI; if the installed
    // plugin predates them, ft_tunnel_create/ft_tunnel_set_status_cb
    // will be null and calling them crashes.
    if (!m_->ft_tunnel_create || !m_->ft_tunnel_set_status_cb) {
        throw std::runtime_error("Bambu networking plugin is too old: missing ft_tunnel_* symbols. "
                                 "Please update the networking plugin.");
    }
    FT_TunnelHandle *h{};
    if (m_->ft_tunnel_create(url.c_str(), &h) != 0 || !h) {
        throw std::runtime_error("ft_tunnel_create failed");
    }
    h_ = h;
    detail::retain_callback_control(control_);
    PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("filetransfer", "tunnel_create",
                                           {{"url", PrinterCommLogger::redact_url(url)}}));

    // C API: ft_status_cb(void* user, int old_status, int new_status, int err, const char* msg)
    auto tramp = [](void *user, int old_status, int new_status, int err_code, const char *msg) noexcept {
        auto *ctrl = static_cast<FileTransferTunnel::Control *>(user);
        if (!ctrl)
            return;
        NativeCallbackGuard active;
        TunnelStatusCb      cb;
        int                 status = 0;
        {
            std::lock_guard<std::mutex> lock(ctrl->mutex);
            ctrl->status = new_status;
            status       = new_status;
            if (!ctrl->closing)
                cb = ctrl->status_cb;
        }
        PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event(
            "filetransfer", "tunnel_status",
            {{"old_status", old_status},
             {"new_status", status},
             {"err", err_code},
             {"msg", PrinterCommLogger::body_for_log(msg ? msg : "", 4096)}}));
        if (!cb)
            return;
        try {
            cb(old_status, status, err_code, std::string(msg ? msg : ""));
        } catch (...) {}
    };
    if (m_->ft_tunnel_set_status_cb(h_, tramp, control_.get()) != ft_err::FT_OK) {
        if (m_->ft_tunnel_release)
            m_->ft_tunnel_release(h_);
        h_ = nullptr;
        throw std::runtime_error("ft_tunnel_set_status_cb failed");
    }
}

FileTransferTunnel::~FileTransferTunnel()
{
    if (control_) {
        std::lock_guard<std::mutex> lock(control_->mutex);
        control_->closing = true;
        control_->conn_cb = {};
        control_->status_cb = {};
    }
    if (h_) {
        if (m_->ft_tunnel_release)
            m_->ft_tunnel_release(h_);
        h_ = nullptr;
    }
}

void FileTransferTunnel::start_connect()
{
    // C API: ft_conn_cb(void* user, int ok, int err, const char* msg)
    auto tramp = [](void *user, int ok, int ec, const char *msg) noexcept {
        auto *ctrl = static_cast<FileTransferTunnel::Control *>(user);
        if (!ctrl)
            return;
        NativeCallbackGuard active;
        ConnectionCb        cb;
        {
            std::lock_guard<std::mutex> lock(ctrl->mutex);
            if (!ctrl->closing)
                cb = ctrl->conn_cb;
        }
        if (!cb)
            return;
        try {
            cb(ok == 0, ec, std::string(msg ? msg : ""));
        } catch (...) {}
    };
    if (!m_->ft_tunnel_start_connect || m_->ft_tunnel_start_connect(h_, tramp, control_.get()) != ft_err::FT_OK)
        throw std::runtime_error("ft_tunnel_start_connect failed");
}

bool FileTransferTunnel::sync_start_connect()
{
    return h_ && m_->ft_tunnel_sync_connect && m_->ft_tunnel_sync_connect(h_) == FT_OK;
}

void FileTransferTunnel::on_connection(ConnectionCb cb)
{
    std::lock_guard<std::mutex> lock(control_->mutex);
    if (!control_->closing)
        control_->conn_cb = std::move(cb);
}

void FileTransferTunnel::on_status(TunnelStatusCb cb)
{
    std::lock_guard<std::mutex> lock(control_->mutex);
    if (!control_->closing)
        control_->status_cb = std::move(cb);
}

int FileTransferTunnel::get_status() const
{
    if (!control_)
        return 0;
    std::lock_guard<std::mutex> lock(control_->mutex);
    return control_->status;
}

void FileTransferTunnel::shutdown()
{
    if (m_->ft_tunnel_shutdown && h_) (void) m_->ft_tunnel_shutdown(h_);
}

struct FileTransferJob::Control
{
    std::mutex              mutex;
    bool                    closing = false;
    FileTransferModule*     module  = nullptr;
    FileTransferJob::ResultCb result_cb;
    FileTransferJob::MsgCb    msg_cb;
    bool                    finished = false;
    int                     res = 0;
    int                     resp_ec = 0;
    std::string             res_json;
    std::vector<std::byte>  res_bin;
};

FileTransferJob::FileTransferJob(FileTransferModule &m, const std::string &params_json)
    : m_(&m)
    , control_(std::make_shared<Control>())
{
    control_->module = &m;
    PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("filetransfer", "job_create", PrinterCommLogger::body_for_log(params_json, 65536)));
    FT_JobHandle *h{};
    if (!m_->ft_job_create || m_->ft_job_create(params_json.c_str(), &h) != 0 || !h) {
        h = nullptr;
    }
    h_ = h;
    if (!h_)
        return;

    detail::retain_callback_control(control_);

    // C API: ft_job_result_cb(void* user, int tunnel_err, ft_job_result result)
    auto tramp = [](void *user, ft_job_result r) noexcept {
        auto *ctrl = static_cast<FileTransferJob::Control *>(user);
        if (!ctrl)
            return;
        NativeCallbackGuard guard;
        FileTransferModule* module = nullptr;
        ResultCb            cb;
        int                 res = 0;
        int                 resp_ec = 0;
        std::string         json;
        std::vector<std::byte> bin;
        {
            std::lock_guard<std::mutex> lock(ctrl->mutex);
            ctrl->finished = true;
            ctrl->res      = r.ec;
            ctrl->resp_ec  = r.resp_ec;
            ctrl->res_bin.clear();
            if (r.bin && r.bin_size)
                ctrl->res_bin.assign(reinterpret_cast<const std::byte*>(r.bin),
                                     reinterpret_cast<const std::byte*>(r.bin) + r.bin_size);
            ctrl->res_json.assign(r.json ? r.json : "");
            module  = ctrl->module;
            res     = ctrl->res;
            resp_ec = ctrl->resp_ec;
            json    = ctrl->res_json;
            bin     = ctrl->res_bin;
            if (!ctrl->closing)
                cb = ctrl->result_cb;
        }
        PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("filetransfer", "job_result",
                                                {{"ec", res},
                                                 {"resp_ec", resp_ec},
                                                 {"json", PrinterCommLogger::body_for_log(json, 65536)},
                                                 {"bin_size", bin.size()}}));
        if (cb) {
            try {
                cb(res, resp_ec, std::move(json), std::move(bin));
            } catch (...) {
            }
        }
        destroy_job_result(module, r);
    };

    if (!m_->ft_job_set_result_cb || m_->ft_job_set_result_cb(h_, tramp, control_.get()) != ft_err::FT_OK) {
        if (m_->ft_job_release)
            m_->ft_job_release(h_);
        h_ = nullptr;
        throw std::runtime_error("ft_job_set_result_cb failed");
    }
}

FileTransferJob::~FileTransferJob()
{
    if (control_) {
        std::lock_guard<std::mutex> lock(control_->mutex);
        control_->closing = true;
        control_->result_cb = {};
        control_->msg_cb = {};
        control_->res_json.clear();
        control_->res_bin.clear();
    }
    if (h_) {
        if (m_->ft_job_release)
            m_->ft_job_release(h_);
        h_ = nullptr;
    }
}

void FileTransferJob::on_result(ResultCb cb)
{
    std::lock_guard<std::mutex> lock(control_->mutex);
    if (!control_->closing)
        control_->result_cb = std::move(cb);
}

bool FileTransferJob::get_result(int &ec, int &resp_ec, std::string &json, std::vector<std::byte> &bin, uint32_t timeout_ms)
{
    if (!h_) throw std::runtime_error("job handle invalid");
    ft_job_result result;
    if (!m_->ft_job_get_result || m_->ft_job_get_result(h_, timeout_ms, &result) != ft_err::FT_OK) return false;
    {
        std::lock_guard<std::mutex> lock(control_->mutex);
        control_->finished = true;
        control_->res      = result.ec;
        control_->resp_ec  = result.resp_ec;
        control_->res_bin.clear();
        if (result.bin && result.bin_size)
            control_->res_bin.assign(reinterpret_cast<const std::byte*>(result.bin),
                                     reinterpret_cast<const std::byte*>(result.bin) + result.bin_size);
        control_->res_json.assign(result.json ? result.json : "");
        ec      = control_->res;
        resp_ec = control_->resp_ec;
        json    = control_->res_json;
        bin     = control_->res_bin;
    }
    destroy_job_result(m_, result);
    return true;
}

void FileTransferJob::start_on(FileTransferTunnel &t)
{
    if (!h_ || !t.native()) throw std::runtime_error("job handle invalid");
    if (!m_->ft_tunnel_start_job || m_->ft_tunnel_start_job(t.native(), h_) != ft_err::FT_OK)
        throw std::runtime_error("ft_tunnel_start_job failed");
}

void FileTransferJob::on_msg(MsgCb cb)
{
    {
        std::lock_guard<std::mutex> lock(control_->mutex);
        if (control_->closing)
            return;
        control_->msg_cb = std::move(cb);
    }
    if (!h_) return;

    // C API: ft_job_msg_cb(void* user, int kind, const char* json)
    auto tramp = [](void *user, ft_job_msg m) noexcept {
        auto *ctrl = static_cast<FileTransferJob::Control *>(user);
        if (!ctrl)
            return;
        NativeCallbackGuard guard;
        FileTransferModule* module = nullptr;
        MsgCb               cb;
        {
            std::lock_guard<std::mutex> lock(ctrl->mutex);
            module = ctrl->module;
            if (!ctrl->closing)
                cb = ctrl->msg_cb;
        }
        PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("filetransfer", "job_msg",
                                                {{"kind", m.kind}, {"json", PrinterCommLogger::body_for_log(m.json ? m.json : "", 65536)}}));
        if (cb) {
            try {
                cb(m.kind, std::string(m.json ? m.json : ""));
            } catch (...) {
            }
        }
        destroy_job_msg(module, m);
    };

    if (!m_->ft_job_set_msg_cb || m_->ft_job_set_msg_cb(h_, tramp, control_.get()) != ft_err::FT_OK)
        throw std::runtime_error("ft_job_set_msg_cb failed");
}

bool FileTransferJob::try_get_msg(int &kind, std::string &json)
{
    if (!h_ || !m_->ft_job_try_get_msg) return false;
    ft_job_msg m{};
    int        rc = m_->ft_job_try_get_msg(h_, &m);
    if (rc != 0) return false;

    kind = m.kind;
    json.assign(m.json ? m.json : "");
    destroy_job_msg(m_, m);
    return true;
}

bool FileTransferJob::get_msg(uint32_t timeout_ms, int &kind, std::string &json)
{
    if (!h_ || !m_->ft_job_get_msg) return false;
    ft_job_msg m{};
    int        rc = m_->ft_job_get_msg(h_, timeout_ms, &m);
    if (rc != 0) return false;

    kind = m.kind;
    json.assign(m.json ? m.json : "");
    destroy_job_msg(m_, m);
    return true;
}

bool FileTransferJob::finished() const
{
    if (!control_)
        return false;
    std::lock_guard<std::mutex> lock(control_->mutex);
    return control_->finished;
}

} // namespace Slic3r
