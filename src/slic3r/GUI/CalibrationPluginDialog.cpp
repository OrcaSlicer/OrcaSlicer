#include "CalibrationPluginDialog.hpp"

#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MsgDialog.hpp"

#include <string>
#include <slic3r/GUI/WebDialog.hpp>
#include <atomic>
#include <wx/defs.h>
#include <wx/event.h>

#include <cstddef>
#include <exception>
#include <utility>
#include <wx/string.h>

namespace Slic3r { namespace GUI {
namespace {

std::string observed_json(const nlohmann::json& value)
{
    std::string text = value.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    // A string value may contain "</script>", which would end the inline script early.
    for (std::size_t at = text.find("</"); at != std::string::npos; at = text.find("</", at + 1))
        text.insert(at + 1, "\\");
    return text;
}

std::string with_defaults(std::string html, const nlohmann::json& defaults)
{
    html = "<script>window.orcaCalibration = {api: 1, defaults: " + observed_json(defaults) + "};</script>" + html;
    return html;
}

} // namespace

CalibrationPluginDialog::CalibrationPluginDialog(
    wxWindow* parent, const std::string& title, const std::string& html, const nlohmann::json& defaults, Prepare prepare)
    : WebDialog(
          parent,
          wxString::FromUTF8(title.c_str()),
          with_defaults(html, defaults),
          wxSize(820, 620),
          [this](const nlohmann::json& data) { handle_message(data); },
          nullptr,
          [this] {
              if (m_preparing && m_cancel_token)
                  m_cancel_token->store(true, std::memory_order_release);
          },
          nullptr)
    , m_prepare(std::move(prepare))
{}

void CalibrationPluginDialog::on_script_message(const nlohmann::json& payload)
{
    // A page message is untrusted JSON. A malformed or non-object envelope has no command to run, and
    // the base handler also expects an object, so drop it instead of letting a type error escape the
    // webview callback.
    if (!payload.is_object())
        return;
    const auto channel = payload.find("channel");
    const auto kind    = payload.find("kind");
    if (channel != payload.end() && channel->is_string() && *channel == "orca" && kind != payload.end() && kind->is_string() &&
        *kind == "message") {
        const auto data_it        = payload.find("data");
        const nlohmann::json data = data_it != payload.end() ? *data_it : nlohmann::json();
        if (data.is_object()) {
            const auto type = data.find("type");
            if (type != data.end() && type->is_string() && *type == "calibration.prepare") {
                handle_message(data);
                return;
            }
        }
    }
    // A generic submit must not dismiss the window while the host is preparing: only the host's
    // completion closes it then. A close still cancels (on_close below).
    if (m_preparing && payload.value("channel", std::string()) == "orca" &&
        payload.value("kind", std::string()) == "submit")
        return;
    try {
        WebDialog::on_script_message(payload);
    } catch (const std::exception&) {
        // The shared base also parses an untrusted envelope. A malformed one is ignored here.
    } catch (...) {}
}

void CalibrationPluginDialog::handle_message(const nlohmann::json& data)
{
    if (!data.is_object())
        return;
    const auto type = data.find("type");
    if (type == data.end() || !type->is_string() || *type != "calibration.prepare")
        return;
    const auto params = data.find("params");
    prepare(params != data.end() ? *params : nlohmann::json::object());
}

CalibrationPluginDialog::~CalibrationPluginDialog()
{
    // Any route out of the modal loop must cancel a run still using this window, not only the
    // explicit close handler: the dialog cannot outlive its completion.
    if (m_preparing && m_cancel_token)
        m_cancel_token->store(true, std::memory_order_release);
    m_alive->store(false, std::memory_order_release);
}

void CalibrationPluginDialog::prepare(const nlohmann::json& parameters)
{
    if (m_preparing)
        return;

    std::string error;
    bool launched = false;
    try {
        launched = m_prepare && m_prepare(parameters, error);
    } catch (const std::exception& exception) {
        error = exception.what();
    } catch (...) {
        error = _u8L("The calibration failed.");
    }

    if (launched) {
        // The worker owns the outcome now; the dialog stays open and complete() closes it.
        m_preparing = true;
        return;
    }

    report_error(std::move(error));
}

void CalibrationPluginDialog::complete(bool prepared, bool cancelled, std::string error)
{
    if (!m_preparing)
        return;
    m_preparing = false;

    if (prepared || cancelled) {
        if (IsModal())
            EndModal(prepared ? wxID_OK : wxID_CANCEL);
        else
            Close();
        return;
    }

    report_error(std::move(error));
}

void CalibrationPluginDialog::report_error(std::string error)
{
    if (error.empty())
        error = _u8L("The calibration could not be prepared.");
    if (wxTheApp == nullptr)
        return;
    // This may run on the stack of a WebView script-message callback; showing a modal dialog or
    // touching window state there is unsafe, so deliver the error on the next UI turn and re-check
    // the dialog's lifetime token before dereferencing it.
    auto alive = m_alive;
    wxGetApp().CallAfter([this, alive, error = std::move(error)]() mutable {
        if (!alive->load(std::memory_order_acquire))
            return;
        MessageDialog dialog(this, wxString::FromUTF8(error.c_str()), _L("Calibration"), wxOK | wxICON_ERROR);
        dialog.ShowModal();
        push_message({{"type", "calibration.error"}, {"message", error}});
    });
}

}} // namespace Slic3r::GUI
