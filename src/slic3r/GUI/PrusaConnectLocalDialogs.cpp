#include "PrusaConnectLocalDialogs.hpp"

#include <exception>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <wx/arrstr.h>
#include <wx/busycursor.h>
#include <wx/combobox.h>
#include <wx/dialog.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/string.h>
#include <wx/utils.h>

#include "GUI.hpp"
#include "GUI_App.hpp"
#include "GUI_Utils.hpp"
#include "I18N.hpp"
#include "Jobs/BoostThreadWorker.hpp"
#include "Jobs/Job.hpp"
#include "Jobs/PlaterWorker.hpp"
#include "Jobs/Worker.hpp"
#include "PrintHostDialogs.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/DialogButtons.hpp"
#include "Widgets/HyperLink.hpp"
#include "Widgets/Label.hpp"
#include "format.hpp"
#include "slic3r/Utils/PrintHost.hpp"
#include "slic3r/Utils/PrusaConnectLocal.hpp"

namespace Slic3r { namespace GUI {

namespace {
class SignInDialog : public DPIDialog
{
public:
    SignInDialog(wxWindow* parent, const PrusaConnectLocal& host)
        : DPIDialog(parent, wxID_ANY, _L("Sign in to Prusa Connect Local"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE)
        , m_worker(std::make_unique<PlaterWorker<BoostThreadWorker>>(this, nullptr, "pairing_worker"))
        , m_host(host)
    {
        SetFont(wxGetApp().normal_font());
        SetBackgroundColour(*wxWHITE);

        m_message = new Label(this, _L("Asking the server for a code…"));
        m_code    = new Label(this, Label::Head_24, wxString());
        m_link    = new HyperLink(this, _L("Open the page again"));
        m_code->Hide();
        m_link->Hide();
        auto* buttons = new DialogButtons(this, {"Cancel"});
        buttons->GetCANCEL()->Bind(wxEVT_BUTTON, &SignInDialog::on_cancel, this);
        Bind(wxEVT_CLOSE_WINDOW, &SignInDialog::on_cancel, this);

        auto* sizer = new wxBoxSizer(wxVERTICAL);
        sizer->Add(m_message, 0, wxEXPAND | wxALL, FromDIP(20));
        sizer->Add(m_code, 0, wxALIGN_CENTER_HORIZONTAL | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(20));
        sizer->Add(m_link, 0, wxALIGN_CENTER_HORIZONTAL | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(20));
        sizer->Add(buttons, 0, wxEXPAND);
        sizer->SetMinSize(FromDIP(wxSize(420, -1)));
        SetSizerAndFit(sizer);
        CenterOnParent();
        wxGetApp().UpdateDlgDarkUI(this);

        replace_job(*m_worker, std::make_unique<PairingJob>(*this));
    }

    std::optional<PrusaConnectLocal::Credential> credential;
    wxString                                     error;

protected:
    void on_dpi_changed(const wxRect&) override
    {
        Fit();
        Refresh();
    }

private:
    class PairingJob : public Job
    {
    public:
        explicit PairingJob(SignInDialog& dialog) : m_dialog(dialog), m_host(dialog.m_host) {}

        void process(Ctl& ctl) override
        {
            m_credential = m_host.pair([this, &ctl](const PrusaConnectLocal::Pairing& pairing) {
                ctl.call_on_main_thread([this, pairing] { m_dialog.show_code(pairing); });
            }, [&ctl] { return ctl.was_canceled(); }, m_error);
        }

        void finalize(bool canceled, std::exception_ptr& e) override
        {
            if (e) {
                try {
                    std::rethrow_exception(std::exchange(e, nullptr));
                } catch (const std::exception& ex) {
                    m_error = from_u8(ex.what());
                }
            }
            m_dialog.credential = std::move(m_credential);
            m_dialog.error      = m_error;
            if (!canceled)
                m_dialog.EndModal(wxID_OK);
        }

    private:
        SignInDialog&                                m_dialog;
        PrusaConnectLocal                            m_host;
        std::optional<PrusaConnectLocal::Credential> m_credential;
        wxString                                     m_error;
    };

    void show_code(const PrusaConnectLocal::Pairing& pairing)
    {
        m_message->SetLabel(_L("Your browser opens a page of the server. Sign in and approve OrcaSlicer there. If the page asks for a code, enter this one:"));
        m_message->Wrap(FromDIP(380));
        m_code->SetLabel(from_u8(pairing.user_code));
        m_link->SetURL(from_u8(pairing.url));
        m_code->Show();
        m_link->Show();
        Layout();
        Fit();
        wxLaunchDefaultBrowser(from_u8(pairing.url));
    }

    void on_cancel(wxEvent&)
    {
        m_worker->cancel_all();
        m_worker->wait_for_idle();
        EndModal(wxID_CANCEL);
    }

    std::unique_ptr<Worker> m_worker;
    PrusaConnectLocal       m_host;
    Label*                  m_message;
    Label*                  m_code;
    HyperLink*              m_link;
};
} // namespace

bool sign_in_to_prusa_connect_local(wxWindow* parent, const PrusaConnectLocal& host, wxString& error)
{
    SignInDialog dialog(parent, host);
    dialog.ShowModal();
    error = dialog.error;
    if (!dialog.credential)
        return false;
    if (!host.sign_in(*dialog.credential))
        show_info(parent, _L("This computer has no place to keep the sign-in, so you have to sign in again after you close OrcaSlicer."), _L("Sign in to Prusa Connect Local"));
    if (host.test(error))
        return true;
    host.sign_out(); // it can't print, so don't leave a sign-in on the server
    return false;
}

namespace {
class PrusaConnectLocalSendDialog : public PrintHostSendDialog
{
public:
    PrusaConnectLocalSendDialog(const boost::filesystem::path& path, PrintHostPostUploadActions post_actions, std::vector<PrusaConnectLocal::Printer> printers, bool switch_to_device_tab)
        : PrintHostSendDialog(path, post_actions, {}, {}, {}, switch_to_device_tab), m_printers(std::move(printers))
    {}

    void init() override
    {
        PrintHostSendDialog::init();
        get_button(wxID_OK)->Hide(); // the server keeps no file that isn't printed

        wxArrayString names;
        for (const PrusaConnectLocal::Printer& printer : m_printers) {
            const wxString name = from_u8(printer.name.empty() ? printer.uuid : printer.name);
            names.Add(printer.ready ? name : format_wxstr(_L("%1% (can't print now)"), name));
        }
        m_combo = new wxComboBox(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, names, wxCB_READONLY);
        m_combo->SetSelection(m_printers.size() == 1 ? 0 : wxNOT_FOUND);
        m_combo->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { update_print_button(); });
        content_sizer->Insert(0, m_combo, 0, wxEXPAND | wxBOTTOM, FromDIP(12));
        content_sizer->Insert(0, new wxStaticText(this, wxID_ANY, _L("Printer")));
        update_print_button();
        GetSizer()->SetSizeHints(this);
        Layout();
    }

    std::map<std::string, std::string> extendedInfo() const override { return {{"printer_uuid", printer().uuid}}; }

private:
    PrusaConnectLocal::Printer printer() const
    {
        const int selected = m_combo->GetSelection();
        return selected == wxNOT_FOUND ? PrusaConnectLocal::Printer{} : m_printers[selected];
    }
    void update_print_button() { get_button(wxID_YES)->Enable(printer().ready); }

    std::vector<PrusaConnectLocal::Printer> m_printers;
    wxComboBox*                             m_combo{nullptr};
};
} // namespace

std::unique_ptr<PrintHostSendDialog> make_prusa_connect_local_send_dialog(wxWindow* parent, const PrusaConnectLocal& host, const DynamicPrintConfig& config,
                                                                          const boost::filesystem::path& path, bool switch_to_device_tab)
{
    if (path.extension() == ".3mf") {
        show_error(parent, _L("Prusa Connect Local prints G-code files only. Turn off \"Use 3MF instead of G-code\" in the printer settings."));
        return nullptr;
    }
    std::vector<PrusaConnectLocal::Printer> printers;
    wxString                                error;
    const auto                              list = [&] {
        wxBusyCursor wait;
        return host.list_printers(PrusaConnectLocal::printer_model(config), printers, error);
    };
    bool listed = list();
    if (!listed && !host.get_host().empty() && !host.is_logged_in()) {
        if (!sign_in_to_prusa_connect_local(parent, host, error)) {
            if (!error.empty())
                show_error(parent, error);
            return nullptr;
        }
        listed = list();
    }
    if (listed && printers.empty())
        error = _L("The server has no printer of this model that you may use.");
    if (!listed || printers.empty()) {
        show_error(parent, error);
        return nullptr;
    }
    return std::make_unique<PrusaConnectLocalSendDialog>(path, host.get_post_upload_actions(), std::move(printers), switch_to_device_tab);
}

}} // namespace Slic3r::GUI
