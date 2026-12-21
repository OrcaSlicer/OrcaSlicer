#pragma once

#include "WebDialog.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace Slic3r { namespace GUI {

// The host-owned window for a plugin calibration's HTML content. The plugin supplies only the page;
// this dialog owns presentation, the Prepare action's result, error reporting and closing. The page
// asks for preparation with:
//   window.orca.postMessage({"type": "calibration.prepare", "params": {...}})
// while window.orcaCalibration.defaults holds the capability's default Calib_Params as JSON.
class CalibrationPluginDialog : public WebDialog
{
public:
    // Returns true when the parameters prepared a test. On false, `error` is the message to show.
    using Prepare = std::function<bool(const nlohmann::json& parameters, std::string& error)>;

    CalibrationPluginDialog(
        wxWindow* parent, const std::string& title, const std::string& html, const nlohmann::json& defaults, Prepare prepare);
    ~CalibrationPluginDialog() override;

    // Called on the UI thread when the background preparation ends. Failures keep the dialog open
    // and report the error to both the person and the page; success or cancellation closes it.
    void complete(bool prepared, bool cancelled, std::string error);
    // A token the async completion checks before touching this window. The destructor clears it.
    std::weak_ptr<std::atomic<bool>> lifetime_token() const { return m_alive; }
    // The token the close action sets while a preparation is running.
    void set_cancel_token(std::shared_ptr<std::atomic<bool>> token) { m_cancel_token = std::move(token); }

protected:
    void on_script_message(const nlohmann::json& payload) override;

private:
    void handle_message(const nlohmann::json& data);
    void prepare(const nlohmann::json& parameters);
    void report_error(std::string error);

    Prepare m_prepare;
    bool m_preparing{false};

    // Set false by the destructor, before the window is gone, so a completion posted by a worker
    // cannot touch a destroyed dialog. The worker's completion holds only the weak token.
    std::shared_ptr<std::atomic<bool>> m_alive{std::make_shared<std::atomic<bool>>(true)};
    // The prepare call's cancellation token, set when the person closes the window while it runs.
    std::shared_ptr<std::atomic<bool>> m_cancel_token;
};

}} // namespace Slic3r::GUI
