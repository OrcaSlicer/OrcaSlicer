#ifndef slic3r_GUI_CalibrationWizardStartPage_hpp_
#define slic3r_GUI_CalibrationWizardStartPage_hpp_

#include "CalibrationWizardPage.hpp"
#include <wx/event.h>
#include <wx/gdicmn.h>
#include "libslic3r/calib.hpp"
#include <wx/sizer.h>
#include "slic3r/GUI/Widgets/Label.hpp"
#include <wx/string.h>
#include <optional>
#include <string>
#include "slic3r/GUI/DeviceManager.hpp"

namespace Slic3r { namespace GUI {



class CalibrationStartPage : public CalibrationWizardPage
{
public:
    CalibrationStartPage(wxWindow* parent,
        wxWindowID id = wxID_ANY,
        const wxPoint& pos = wxDefaultPosition,
        const wxSize& size = wxDefaultSize,
        long style = wxTAB_TRAVERSAL);

    // Keeps Auto-Calibration in step with an OPCP printer's manifest, which the printer sends again
    // whenever it changes (show_opcp_auto_cali()).
    void update(MachineObject* obj) override;

protected:
    CalibMode m_cali_mode;

    wxBoxSizer*   m_top_sizer{ nullptr };
    wxBoxSizer*   m_images_sizer{ nullptr };
    Label*        m_when_title{ nullptr };
    Label*        m_when_content{ nullptr };
    Label*        m_about_title{ nullptr };
    Label*        m_about_content{ nullptr };
    wxStaticBitmap* m_before_bmp{ nullptr };
    wxStaticBitmap* m_after_bmp{ nullptr };
    wxStaticBitmap* m_bmp_intro{ nullptr };
    PAPageHelpPanel* m_help_panel{ nullptr };

    void create_when(wxWindow* parent, wxString title, wxString content);
    void create_about(wxWindow* parent, wxString title, wxString content);
    void create_bitmap(wxWindow* parent, const wxBitmap& before_img, const wxBitmap& after_img);
    void create_bitmap(wxWindow* parent, std::string before_img, std::string after_img);
    void create_bitmap(wxWindow* parent, std::string img);

    // Whether an OPCP printer's manifest offers this page's Auto-Calibration (OPCP 04, Capability
    // flags). A page without one offers it to no OPCP printer.
    virtual bool opcp_offers_auto_cali(const MachineObject& obj) const { return false; }
    // Shows Auto-Calibration on an OPCP printer while opcp_offers_auto_cali() holds. Leaves the button
    // alone on any other printer.
    void show_opcp_auto_cali(MachineObject* obj);

private:
    // Whether Auto-Calibration is shown for the OPCP printer of the page; empty for any other printer.
    std::optional<bool> m_opcp_auto_cali_shown;
};

class CalibrationPAStartPage : public CalibrationStartPage
{
public:
    CalibrationPAStartPage(wxWindow* parent,
        wxWindowID id = wxID_ANY,
        const wxPoint& pos = wxDefaultPosition,
        const wxSize& size = wxDefaultSize,
        long style = wxTAB_TRAVERSAL);

    void create_page(wxWindow* parent);

    void on_reset_page() override;
    void on_device_connected(MachineObject* obj) override;
    void msw_rescale() override;

protected:
    // Pressure-advance calibration: print.extrusion_cali (OPCP 05, Commands outside the levels).
    bool opcp_offers_auto_cali(const MachineObject& obj) const override { return obj.is_support_pa_calibration; }
};

class CalibrationFlowRateStartPage : public CalibrationStartPage
{
public:
    CalibrationFlowRateStartPage(wxWindow* parent,
        wxWindowID id = wxID_ANY,
        const wxPoint& pos = wxDefaultPosition,
        const wxSize& size = wxDefaultSize,
        long style = wxTAB_TRAVERSAL);

    void create_page(wxWindow* parent);
    void on_reset_page() override;
    void on_device_connected(MachineObject* obj) override;
    void msw_rescale() override;

protected:
    // Flow-ratio calibration: print.flowrate_cali (OPCP 05, Commands outside the levels).
    bool opcp_offers_auto_cali(const MachineObject& obj) const override { return obj.is_support_flow_calibration; }
};

class CalibrationMaxVolumetricSpeedStartPage : public CalibrationStartPage
{
public:
    CalibrationMaxVolumetricSpeedStartPage(wxWindow* parent,
        wxWindowID id = wxID_ANY,
        const wxPoint& pos = wxDefaultPosition,
        const wxSize& size = wxDefaultSize,
        long style = wxTAB_TRAVERSAL);

    void create_page(wxWindow* parent);
    void msw_rescale() override;
};

}} // namespace Slic3r::GUI

#endif