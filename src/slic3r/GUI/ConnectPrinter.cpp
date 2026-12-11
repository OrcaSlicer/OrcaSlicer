#include "ConnectPrinter.hpp"
#include "GUI_App.hpp"
#include "slic3r/Utils/NetworkAgentFactory.hpp"
#include "slic3r/GUI/GUI_Utils.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/DeviceCore/DevConfigUtil.h"
#include <slic3r/GUI/I18N.hpp>
#include "slic3r/GUI/Widgets/Button.hpp"
#include <slic3r/GUI/Widgets/Label.hpp>
#include <wx/string.h>
#include <wx/gdicmn.h>
#include <wx/sizer.h>
#include "slic3r/GUI/Widgets/TextInput.hpp"
#include "slic3r/GUI/Mcp/WindowNames.hpp"
#include <wx/event.h>
#include <string>
#include "slic3r/GUI/wxExtensions.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "IPrinterAgent.hpp"
#include "slic3r/Utils/Http.hpp"
#include <wx/filedlg.h>

#include "DeviceCore/DevManager.h"

namespace Slic3r { namespace GUI {
ConnectPrinterDialog::ConnectPrinterDialog(wxWindow *parent, wxWindowID id, const wxString &title, const wxPoint &pos, const wxSize &size, long style)
    : DPIDialog(parent, id, _L("Connect Printer (LAN)"), pos, size, style)
{
    SetBackgroundColour(*wxWHITE);
    this->SetSizeHints(wxDefaultSize, wxDefaultSize);

    wxBoxSizer *main_sizer;
    main_sizer = new wxBoxSizer(wxHORIZONTAL);

    main_sizer->Add(FromDIP(40), 0);

    wxBoxSizer *sizer_top;
    sizer_top = new wxBoxSizer(wxVERTICAL);

    sizer_top->Add(0, FromDIP(40));

    m_staticText_connection_code = new wxStaticText(this, wxID_ANY, _L("Please input the printer access code:"), wxDefaultPosition, wxDefaultSize, 0);
    m_staticText_connection_code->SetFont(Label::Body_15);
    m_staticText_connection_code->SetForegroundColour(wxColour(50, 58, 61));
    m_staticText_connection_code->Wrap(-1);
    sizer_top->Add(m_staticText_connection_code, 0, wxALL, 0);

    sizer_top->Add(0, FromDIP(10));
	
    wxBoxSizer *sizer_connect;
    sizer_connect = new wxBoxSizer(wxHORIZONTAL);

    m_textCtrl_code = new TextInput(this, wxEmptyString);
    // OrcaSonar uses a 12-character base32 access code. Keep this field long
    // enough for it while retaining the existing validation for LAN codes.
    m_textCtrl_code->GetTextCtrl()->SetMaxLength(12);
    m_textCtrl_code->SetName(Mcp::kSecretField);
    m_textCtrl_code->SetFont(Label::Body_14);
    m_textCtrl_code->SetCornerRadius(FromDIP(5));
    m_textCtrl_code->SetSize(wxSize(FromDIP(330), FromDIP(40)));
    m_textCtrl_code->SetMinSize(wxSize(FromDIP(330), FromDIP(40)));
    m_textCtrl_code->GetTextCtrl()->SetSize(wxSize(-1, FromDIP(22)));
    m_textCtrl_code->GetTextCtrl()->SetMinSize(wxSize(-1, FromDIP(22)));
    m_textCtrl_code->SetBackgroundColour(*wxWHITE);
    m_textCtrl_code->GetTextCtrl()->SetForegroundColour(wxColour(107, 107, 107));
    sizer_connect->Add(m_textCtrl_code, 0, wxALL | wxALIGN_CENTER_VERTICAL, 0);

    sizer_connect->Add(FromDIP(20), 0);

    m_button_confirm = new Button(this, _L("Confirm"));
    m_button_confirm->SetStyle(ButtonStyle::Confirm, ButtonType::Choice);

    sizer_connect->Add(m_button_confirm, 0, wxALL | wxALIGN_CENTER_VERTICAL, 0);
    
    sizer_connect->Add(FromDIP(60), 0);

    sizer_top->Add(sizer_connect);

    sizer_top->Add(0, FromDIP(20));
    auto* cafile_label = new Label(this, _L("HTTPS CA File"));
    sizer_top->Add(cafile_label, 0, wxBOTTOM, FromDIP(4));

    auto* cafile_sizer = new wxBoxSizer(wxHORIZONTAL);
    // TextInput supplies the theme-aware background, text and border colors.
    m_input_cafile = new TextInput(this, wxEmptyString);
    m_input_cafile->SetMinSize(wxSize(FromDIP(260), FromDIP(28)));
    m_input_cafile->SetMaxSize(wxSize(FromDIP(260), FromDIP(28)));
    cafile_sizer->Add(m_input_cafile, 1, wxALIGN_CENTER_VERTICAL);
    m_button_cafile = new Button(this, _L("Browse") + " ...");
    m_button_cafile->SetStyle(ButtonStyle::Regular, ButtonType::Parameter);
    m_button_cafile->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        const auto filemasks = _L("Certificate files (*.crt, *.pem)|*.crt;*.pem|All files|*.*");
        wxFileDialog dialog(this, _L("Open CA certificate file"), "", "", filemasks,
                            wxFD_OPEN | wxFD_FILE_MUST_EXIST);
        if (dialog.ShowModal() == wxID_OK)
            m_input_cafile->GetTextCtrl()->SetValue(dialog.GetPath());
    });
    cafile_sizer->Add(m_button_cafile, 0, wxLEFT | wxALIGN_CENTER_VERTICAL, FromDIP(10));
    sizer_top->Add(cafile_sizer);
    m_cafile_hint = new Label(this, _L("HTTPS CA file is optional. It is only needed if you use HTTPS with a self-signed certificate."));
    m_cafile_hint->Wrap(FromDIP(440));
    sizer_top->Add(m_cafile_hint, 0, wxTOP, FromDIP(4));

    sizer_top->Add(0, FromDIP(25));

    m_staticText_hints = new wxStaticText(this, wxID_ANY, _L("You can find it in \"Settings > Network > Access code\"\non the printer, as shown in the figure:"), wxDefaultPosition, wxDefaultSize, 0);
    m_staticText_hints->SetFont(Label::Body_15);
    m_staticText_hints->SetForegroundColour(wxColour(50, 58, 61));
    m_staticText_hints->Wrap(-1);
    sizer_top->Add(m_staticText_hints, 0, wxALL, 0);

    sizer_top->Add(0, FromDIP(25));

    wxBoxSizer *sizer_diagram;
    sizer_diagram = new wxBoxSizer(wxHORIZONTAL);

    m_bitmap_diagram = new wxStaticBitmap(this, wxID_ANY, wxNullBitmap, wxDefaultPosition, wxSize(FromDIP(340), -1), 0);
    m_bitmap_diagram->SetBitmap(m_diagram_img);
    sizer_diagram->Add(m_bitmap_diagram);

    sizer_top->Add(sizer_diagram);

    sizer_top->Add(0, FromDIP(40), 0, wxEXPAND, 0);

    main_sizer->Add(sizer_top);

    this->SetSizerAndFit(main_sizer);
    main_sizer->SetSizeHints(this);
    this->Layout();
    CentreOnParent();

    m_textCtrl_code->Bind(wxEVT_TEXT, &ConnectPrinterDialog::on_input_enter, this);
    m_button_confirm->Bind(wxEVT_BUTTON, &ConnectPrinterDialog::on_button_confirm, this);
    wxGetApp().UpdateDlgDarkUI(this);
}

ConnectPrinterDialog::~ConnectPrinterDialog() {}

void ConnectPrinterDialog::end_modal(wxStandardID id)
{
    EndModal(id);
}

void ConnectPrinterDialog::init_bitmap()
{
    AppConfig *config = get_app_config();
    std::string language = config->get("language");

    if (m_obj) {
        std::string img_str = DevPrinterConfigUtil::get_printer_connect_help_img(m_obj->printer_type);
        if(img_str.empty()){img_str = "input_access_code_x1"; }

        if (language == "zh_CN") {
            m_diagram_bmp = create_scaled_bitmap(img_str+"_cn", nullptr, 190);
        }
        else {
            m_diagram_bmp = create_scaled_bitmap(img_str+"_en", nullptr, 190);
        }

        // traverse the guide text
        {
            // traverse the guide text
            if (m_obj->printer_type == "O1D")
            {
                m_staticText_hints->SetLabel(_L("You can find it in \"Setting > Setting > LAN only > Access Code\"\non the printer, as shown in the figure:"));
            }
            else
            {
                m_staticText_hints->SetLabel(_L("You can find it in \"Settings > Network > Access code\"\non the printer, as shown in the figure:"));
            }
        }
    }
    else{
        if (language == "zh_CN") {
            m_diagram_bmp = create_scaled_bitmap("input_access_code_x1_cn", nullptr, 190);
        }
        else {
            m_diagram_bmp = create_scaled_bitmap("input_access_code_x1_en", nullptr, 190);
        }
    }
    m_diagram_img = m_diagram_bmp.ConvertToImage();
    auto bmp_size = m_diagram_bmp.GetSize();
    float scale = (float)FromDIP(340) / (float)bmp_size.x;
    m_diagram_img.Rescale(FromDIP(340), bmp_size.y * scale);
    m_bitmap_diagram->SetBitmap(m_diagram_img);
    Fit();
}

void ConnectPrinterDialog::set_machine_object(MachineObject* obj)
{
    m_obj = obj;
    const bool bbl_agent = is_bbl_agent();
    const bool editable = bbl_agent || Http::ca_file_supported();
    m_input_cafile->Enable(editable);
    m_button_cafile->Enable(editable);
    m_cafile_hint->SetLabel(editable ? _L("HTTPS CA file is optional. It is only needed if you use HTTPS with a self-signed certificate.") :
                                      _L("This system uses HTTPS certificates from the system Certificate Store or Keychain. To use a custom CA file, import it there."));
    m_cafile_hint->Wrap(FromDIP(440));
    wxString ca_file;
    if (bbl_agent) {
        if (m_obj)
            ca_file = from_u8(m_obj->get_ca_file());
    } else if (wxGetApp().preset_bundle) {
        const auto& config = wxGetApp().preset_bundle->printers.get_edited_preset().config;
        if (config.has("printhost_cafile"))
            ca_file = from_u8(config.opt_string("printhost_cafile"));
    }
    m_input_cafile->GetTextCtrl()->ChangeValue(ca_file);
    init_bitmap();
    GetSizer()->SetSizeHints(this);
}

bool ConnectPrinterDialog::is_bbl_agent() const
{
    std::string agent_id = m_obj ? m_obj->printer_agent_id : std::string();
    if (agent_id.empty())
        if (DeviceManager* dev = wxGetApp().getDeviceManager())
            agent_id = dev->get_current_printer_agent_id();
    return agent_id.empty() || agent_id == BBL_PRINTER_AGENT_ID;
}

void ConnectPrinterDialog::on_input_enter(wxCommandEvent& evt)
{
    m_input_access_code = evt.GetString();
}


void ConnectPrinterDialog::on_button_confirm(wxCommandEvent &event)
{
    wxString code = m_textCtrl_code->GetTextCtrl()->GetValue();
    // Validate only what the user typed; the no-key sentinel is applied afterwards (it contains
    // non-alphanumeric characters, so it must not go through this check).
    for (char c : code) {
        if (!(('0' <= c && c <= '9') || ('a' <= c && c <= 'z') || ('A' <= c && c <= 'Z'))) {
            show_error(this, _L("Invalid input"));
            return;
        }
    }
    if (code.empty())
        code = NO_API_KEY_SENTINEL;
    const std::string ca_file = into_u8(m_input_cafile->GetTextCtrl()->GetValue().Strip(wxString::both));
    if (!is_bbl_agent() && Http::ca_file_supported() && wxGetApp().preset_bundle) {
        auto& config = wxGetApp().preset_bundle->printers.get_edited_preset().config;
        config.opt_string("printhost_cafile") = ca_file;
    }
    if (m_obj) {
        if (is_bbl_agent())
            m_obj->set_ca_file(ca_file, false);
        m_obj->set_access_code(code.ToStdString());
    }
    EndModal(wxID_OK);
}

void ConnectPrinterDialog::on_dpi_changed(const wxRect &suggested_rect)
{
    init_bitmap();
    m_bitmap_diagram->SetBitmap(m_diagram_img);
    m_textCtrl_code->GetTextCtrl()->SetSize(wxSize(-1, FromDIP(22)));
    m_textCtrl_code->GetTextCtrl()->SetMinSize(wxSize(-1, FromDIP(22)));

    m_button_confirm->Rescale(); // ORCA No need to set style again
    m_button_cafile->Rescale();
    m_input_cafile->Rescale();
    m_input_cafile->SetMinSize(wxSize(FromDIP(260), FromDIP(28)));
    m_input_cafile->SetMaxSize(wxSize(FromDIP(260), FromDIP(28)));
    m_cafile_hint->Wrap(FromDIP(440));
    GetSizer()->SetSizeHints(this);
    
    Layout();
    this->Refresh();
}
}} // namespace Slic3r::GUI
