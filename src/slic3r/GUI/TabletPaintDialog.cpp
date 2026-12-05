#include "TabletPaintDialog.hpp"
#include "GUI_App.hpp"
#include "GUI.hpp"
#include "Event.hpp"
#include "slic3r/Utils/TabletPaintQr.hpp"
#include <wx/image.h>
#include <wx/bitmap.h>
#include <wx/statbmp.h>
#include "GUI_Utils.hpp"
#include "GUI_ObjectList.hpp"
#include "I18N.hpp"
#include "Plater.hpp"
#include "Selection.hpp"
#include "PartPlate.hpp"
#include "GLCanvas3D.hpp"
#include "Gizmos/GLGizmosManager.hpp"
#include "MsgDialog.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/ComboBox.hpp"
#include "Widgets/DialogButtons.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/TextInput.hpp"
#include "slic3r/Utils/DiscoveryNetwork.hpp"
#include "slic3r/Utils/TabletPaintServer.hpp"
#include "libslic3r/TabletPaint.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Color.hpp"
#include "libslic3r/Utils.hpp"
#include <boost/asio/ip/address_v4.hpp>
#include <boost/filesystem/path.hpp>
#include <nlohmann/json.hpp>
#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/string.h>
#include <wx/timer.h>
#include <wx/textctrl.h>
#include <wx/toplevel.h>
#include <algorithm>
#include <cstddef>
#include <exception>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r::GUI {
using nlohmann::json;
namespace {
json capture(Plater& plater, int index)
{
    if (index < 0 || size_t(index) >= plater.model().objects.size())
        throw std::runtime_error("The selected model is no longer available.");
    const auto& object = *plater.model().objects[index];
    json scene{{"version", 1}, {"object", object.id().id}, {"name", object.name},
               {"theme", wxGetApp().dark_mode() ? "dark" : "light"},
               {"colors", json::array()}, {"parts", json::array()}};
    auto colors = plater.get_extruders_colors();
    if (colors.empty() || colors.size() > 32) throw std::runtime_error("Tablet painting supports up to 32 filament colors.");
    for (const auto& color : colors) scene["colors"].push_back(encode_color(color));
    size_t faces = 0, budget = TabletPaint::max_nodes;
    for (const auto* volume : object.volumes) {
        if (!volume->is_model_part()) continue;
        const auto& mesh = volume->mesh().its;
        faces += mesh.indices.size();
        if (faces > TabletPaint::max_faces) throw std::runtime_error("This model is too detailed for tablet painting. Simplify a copy first.");
        auto trees = TabletPaint::encode(volume->mmu_segmentation_facets.get_data(), mesh.indices.size());
        TabletPaint::decode(trees, mesh.indices.size(), colors.size(), budget);
        json part{{"id", volume->id().id}, {"name", volume->name}, {"base", volume->extruder_id()},
                  {"vertices", json::array()}, {"faces", json::array()}, {"trees", trees},
                  {"normalSign", volume->get_matrix().linear().determinant() < 0 ? -1 : 1}};
        if (mesh.vertices.size() > TabletPaint::max_faces * 3) throw std::runtime_error("This model has too many vertices for tablet painting.");
        for (const auto& vertex : mesh.vertices) {
            const Vec3d v = volume->get_matrix() * vertex.cast<double>();
            if (!v.allFinite()) throw std::runtime_error("This model contains invalid coordinates.");
            part["vertices"].push_back({v.x(), v.y(), v.z()});
        }
        for (const auto& face : mesh.indices) part["faces"].push_back({face.x(), face.y(), face.z()});
        scene["parts"].push_back(std::move(part));
    }
    scene["instances"] = json::array();
    for (const auto* instance : object.instances) {
        json values = json::array();
        for (int row = 0; row < 4; ++row) for (int col = 0; col < 4; ++col) values.push_back(instance->get_matrix().matrix()(row, col));
        scene["instances"].push_back({{"id", instance->id().id}, {"transform", values}});
    }
    if (scene["parts"].empty()) throw std::runtime_error("Select a printable model first.");
    return scene;
}

class TabletPaintDialog final : public DPIDialog {
public:
    TabletPaintDialog(Plater& plater, int index)
        : DPIDialog(&plater, wxID_ANY, _L("Paint on iPad"), wxDefaultPosition, wxDefaultSize, wxCAPTION | wxCLOSE_BOX),
          m_plater(plater), m_index(index), m_scene(capture(plater, index)), m_config(*plater.config()),
          m_presets(wxGetApp().preset_bundle->filament_presets),
          m_plate(plater.get_partplate_list().get_curr_plate_index()), m_timer(this)
    {
        SetBackgroundColour(*wxWHITE);
        SetFont(Label::Body_14);
        auto* layout = new wxBoxSizer(wxVERTICAL);
        m_title = new wxStaticText(this, wxID_ANY, _L("Paint on your iPad"));
        m_title->SetFont(Label::Head_20);
        layout->Add(m_title, 0, wxALL, FromDIP(20));
        m_instructions = new wxStaticText(this, wxID_ANY,
            _L("Connect your iPad to the same trusted Wi-Fi as this computer. Then show the code to open your model on the iPad."));
        m_instructions->Wrap(FromDIP(440));
        layout->Add(m_instructions, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(20));
        if (plater.model().objects[index]->instances.size() > 1) {
            auto* copies = new wxStaticText(this, wxID_ANY, _L("This paints every copy of the selected model."));
            layout->Add(copies, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(20));
        }
        m_interfaces = discovery_interfaces(); // Interface enumeration only: no probes or DNS.
        m_options = new Button(this, _L("Connection options"));
        m_options->SetStyle(ButtonStyle::Regular, ButtonType::Compact);
        layout->Add(m_options, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(20));
        m_network = new ::ComboBox(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(FromDIP(440), -1), 0, nullptr, wxCB_READONLY);
        for (const auto& network : m_interfaces)
            m_network->Append(from_u8(network.name + " — " + boost::asio::ip::address_v4(network.address).to_string()));
        if (!m_interfaces.empty()) m_network->SetSelection(0);
        m_network->Hide();
        layout->Add(m_network, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(20));
        m_link = new ::TextInput(this, wxEmptyString, wxEmptyString, wxEmptyString, wxDefaultPosition, wxSize(FromDIP(440), -1), wxTE_READONLY);
        m_link->Hide();
        layout->Add(m_link, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(20));
        m_qr = new wxStaticBitmap(this, wxID_ANY, wxNullBitmap);
        m_qr->Hide();
        layout->Add(m_qr, 0, wxALIGN_CENTER | wxBOTTOM, FromDIP(16));
        m_status = new wxStaticText(this, wxID_ANY, m_interfaces.empty() ? _L("Connect your computer to Wi-Fi or Ethernet, then reopen this window.") : _L("Your model stays on your local network."));
        m_status->Wrap(FromDIP(440));
        layout->Add(m_status, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(20));
        auto* buttons = new DialogButtons(this, {L("Show connection code"), L("Copy link"), "Close"}, L("Show connection code"));
        m_start = buttons->GetButtonFromIndex(0);
        m_copy = buttons->GetButtonFromIndex(1);
        m_copy->Hide();
        m_start->Enable(!m_interfaces.empty());
        m_start->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { start(); });
        m_copy->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            if (wxTheClipboard->Open()) {
                const bool copied = wxTheClipboard->SetData(new wxTextDataObject(from_u8(m_url)));
                wxTheClipboard->Close();
                status(copied ? _L("Link copied. Open it in Safari on your iPad.") : _L("The link could not be copied. Scan the code with your iPad camera instead."));
            }
        });
        m_options->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            const bool show = !m_network->IsShown();
            m_network->Show(show);
            m_link->Show(show && !m_url.empty());
            GetSizer()->SetSizeHints(this);
            Fit();
        });
        buttons->GetButtonFromIndex(2)->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EndModal(wxID_CLOSE); });
        layout->Add(buttons, 0, wxEXPAND);
        Bind(wxEVT_TIMER, [this](wxTimerEvent&) { tick(); }, m_timer.GetId());
        SetSizerAndFit(layout);
        CenterOnParent();
        wxGetApp().UpdateDlgDarkUI(this);
    }
    ~TabletPaintDialog() override { m_timer.Stop(); }
private:
    void on_dpi_changed(const wxRect&) override {
        m_network->Rescale(); m_link->Rescale();
        m_start->Rescale(); m_copy->Rescale(); m_options->Rescale();
        m_network->SetMinSize(wxSize(FromDIP(440), -1));
        m_link->SetMinSize(wxSize(FromDIP(440), -1));
        m_instructions->Wrap(-1); m_instructions->Wrap(FromDIP(440));
        m_status->Wrap(-1); m_status->Wrap(FromDIP(440));
        if (!m_url.empty()) update_qr();
        GetSizer()->SetSizeHints(this);
        Layout(); Refresh();
    }
    void update_qr() {
        const auto modules = tablet_paint_qr(m_url);
        const int scale = std::max(1, FromDIP(180) / 45);
        wxImage image(45 * scale, 45 * scale);
        for (int y = 0; y < 45 * scale; ++y) for (int x = 0; x < 45 * scale; ++x) {
            const int mx = x / scale - 4, my = y / scale - 4;
            const unsigned char value = mx >= 0 && my >= 0 && mx < 37 && my < 37 && modules[my][mx] ? 0 : 255;
            image.SetRGB(x, y, value, value, value);
        }
        m_qr->SetBitmap(wxBitmap(image));
    }
    void status(const wxString& text) { m_status->SetLabel(text); m_status->Wrap(-1); m_status->Wrap(FromDIP(440)); GetSizer()->SetSizeHints(this); Layout(); }
    void start() {
        try {
            const int selection = m_network->GetSelection();
            if (selection < 0 || size_t(selection) >= m_interfaces.size()) return;
            auto assets = load_tablet_paint_assets((boost::filesystem::path(resources_dir()) / "web" / "tablet-paint").string());
            auto server = std::make_unique<TabletPaintServer>();
            const auto& network = m_interfaces[selection];
            m_url = server->start(network.address, network.netmask, m_scene.dump(), std::move(assets));
            m_server = std::move(server);
            m_link->GetTextCtrl()->SetValue(from_u8(m_url)); m_link->Show(m_network->IsShown());
            update_qr(); m_qr->Show();
            m_start->Hide(); m_network->Disable(); m_copy->Show();
            m_title->SetLabel(_L("Scan with your iPad"));
            m_instructions->SetLabel(_L("Open Camera on your iPad and scan this code. Keep this window open while you paint."));
            m_instructions->Wrap(FromDIP(440));
            status(_L("Waiting for your iPad…"));
            Fit();
            m_timer.Start(50);
        } catch (const std::exception& error) { status(from_u8(error.what())); }
    }
    void tick() {
        if (!m_server) return;
        try {
            m_server->poll();
            auto* session = m_server->session();
            if (session->expired()) { m_timer.Stop(); m_server.reset(); status(_L("This session has ended. Close this window and start again.")); return; }
            if (session->connected() && !m_connected) { m_connected = true; status(_L("Connected. Your painting will appear here when you tap Apply to Porca.")); }
            auto pending = session->take_pending();
            if (pending.empty()) return;
            try {
                if (m_plate != m_plater.get_partplate_list().get_curr_plate_index() ||
                    !m_config.equals(*m_plater.config()) || m_presets != wxGetApp().preset_bundle->filament_presets ||
                    capture(m_plater, m_index) != m_scene)
                    throw std::runtime_error("The model or filament setup changed in Porca. Your tablet draft is safe; start a new session before applying.");
                auto request = json::parse(pending, [](int depth, json::parse_event_t, json&) {
                    if (depth > 8) throw std::runtime_error("The painting is malformed.");
                    return true;
                });
                if (!request.is_object() || request.value("version", 0) != 1 || !request.contains("parts") ||
                    !request["parts"].is_array() || request["parts"].size() != m_scene["parts"].size())
                    throw std::runtime_error("The painting does not match this model.");
                std::vector<TriangleSelector::TriangleSplittingData> paints;
                size_t budget = TabletPaint::max_nodes;
                for (size_t i = 0; i < request["parts"].size(); ++i) {
                    const auto& part = request["parts"][i];
                    if (part.at("id") != m_scene["parts"][i]["id"]) throw std::runtime_error("The painting belongs to another model.");
                    paints.push_back(TabletPaint::decode(part.at("trees").get<std::vector<std::string>>(),
                        m_scene["parts"][i]["faces"].size(), m_scene["colors"].size(), budget));
                }
                auto& object = *m_plater.model().objects[m_index];
                size_t i = 0;
                bool changed = false;
                for (const auto* volume : object.volumes)
                    if (volume->is_model_part()) changed |= volume->mmu_segmentation_facets.get_data() != paints[i++];
                if (changed) {
                    m_plater.take_snapshot(_u8L("Paint on iPad"));
                    i = 0;
                    for (auto* volume : object.volumes)
                        if (volume->is_model_part()) volume->mmu_segmentation_facets.set_data(std::move(paints[i++]));
                    wxGetApp().obj_list()->update_info_items(m_index);
                    for (size_t instance = 0; instance < object.instances.size(); ++instance)
                        m_plater.get_partplate_list().notify_instance_update(m_index, int(instance));
                    auto* canvas = m_plater.get_view3D_canvas3D();
                    canvas->reload_scene(true);
                    canvas->post_event(SimpleEvent(EVT_GLCANVAS_SCHEDULE_BACKGROUND_PROCESS));
                }
                session->finish(true, "Applied to Porca. You can close this page.");
                status(_L("Your painting is in Porca. Close this window to review it. You can undo it as one edit."));
            } catch (const std::exception& error) { session->finish(false, error.what()); status(from_u8(error.what())); }
        } catch (const std::exception& error) { m_timer.Stop(); m_server.reset(); status(from_u8(error.what())); }
    }
    Plater& m_plater;
    int m_index;
    json m_scene;
    DynamicPrintConfig m_config;
    std::vector<std::string> m_presets;
    int m_plate;
    wxTimer m_timer;
    std::vector<DiscoveryInterface> m_interfaces;
    ::ComboBox* m_network;
    ::TextInput* m_link;
    wxStaticText *m_status, *m_title, *m_instructions;
    wxStaticBitmap* m_qr;
    Button *m_start, *m_copy, *m_options;
    std::string m_url;
    bool m_connected = false;
    std::unique_ptr<TabletPaintServer> m_server;
};
} // namespace
bool can_paint_on_tablet(Plater& plater)
{
    return plater.config()->opt_enum<PrinterTechnology>("printer_technology") == ptFFF &&
        plater.get_selection().get_object_idx() >= 0 &&
        plater.get_selection().is_single_full_instance() &&
        plater.get_partplate_list().get_curr_plate()->contain_instance(
            plater.get_selection().get_object_idx(), plater.get_selection().get_instance_idx());
}
void paint_on_tablet(Plater& plater)
{
    if (!can_paint_on_tablet(plater)) return;
    try {
        plater.get_view3D_canvas3D()->get_gizmos_manager().reset_all_states();
        TabletPaintDialog dialog(plater, plater.get_selection().get_object_idx());
        dialog.ShowModal();
    } catch (const std::exception& error) { show_error(&plater, from_u8(error.what())); }
}
} // namespace Slic3r::GUI
