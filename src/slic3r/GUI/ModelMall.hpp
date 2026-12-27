#ifndef slic3r_ModelMall_hpp_
#define slic3r_ModelMall_hpp_

#include "I18N.hpp"
#include "slic3r/Utils/CloudProvider.hpp"

#include "slic3r/GUI/GUI_Utils.hpp"
#include <string>
#include <wx/event.h>
#include <wx/font.h>
#include <wx/colour.h>
#include <wx/gdicmn.h>
#include <wx/panel.h>
#include <wx/settings.h>
#include <wx/setup.h>
#include <wx/string.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/gauge.h>
#include <wx/button.h>
#include <wx/bitmap.h>
#include <wx/image.h>
#include <wx/icon.h>
#include <wx/dialog.h>
#include <wx/webview.h>

#if wxUSE_WEBVIEW_IE
#include "wx/msw/webview_ie.h"
#endif
#if wxUSE_WEBVIEW_EDGE
#include "wx/msw/webview_edge.h"
#endif

#include "Widgets/WebView.hpp"
#include "wx/webviewarchivehandler.h"
#include "wx/webviewfshandler.h"

#include <curl/curl.h>
#include <wx/webrequest.h>
#include "wxExtensions.hpp"
#include "Plater.hpp"
#include "Widgets/StepCtrl.hpp"
#include "Widgets/Button.hpp"


#define MODEL_MALL_PAGE_SIZE wxSize(FromDIP(1400 * 0.85), FromDIP(1040 * 0.75))
#define MODEL_MALL_PAGE_CONTROL_SIZE wxSize(FromDIP(1400 * 0.85), FromDIP(40 * 0.75))
#define MODEL_MALL_PAGE_WEB_SIZE wxSize(FromDIP(1400 * 0.85), FromDIP(1000 * 0.75))

namespace Slic3r { namespace GUI {

    class ModelMallDialog : public DPIFrame
    {
    public:
        // provider selects the initial page and link interception behavior:
        //   BBL_CLOUD_PROVIDER     -> makerworld.com browse with model-link download interception
        //   SNAPMAKER_CLOUD_PROVIDER -> gateway home_page (Snapmaker Space online models)
        //   ORCA_CLOUD_PROVIDER    -> legacy blank browser (no cloud mall implemented)
        ModelMallDialog(Plater* plater = nullptr, const std::string& provider = Slic3r::ORCA_CLOUD_PROVIDER);
        ~ModelMallDialog();

        void OnScriptMessage(wxWebViewEvent& evt);
        void on_navigating(wxWebViewEvent& evt);
        void on_dpi_changed(const wxRect& suggested_rect) override;
        void on_show(wxShowEvent& event);
        void on_back(wxMouseEvent& evt);
        void on_forward(wxMouseEvent& evt);
        void go_to_url(wxString url);
        void show_control(bool show);
        void go_to_mall(wxString url);
        void go_to_publish(wxString url);
        void on_refresh(wxMouseEvent& evt);
    public:
        wxPanel* m_web_control_panel{nullptr};
        wxWebView* m_browser{nullptr};
        wxString m_url;
        std::string m_provider{Slic3r::ORCA_CLOUD_PROVIDER};
    };

}} // namespace Slic3r::GUI

#endif
