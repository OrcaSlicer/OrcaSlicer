#ifndef slic3r_GUI_PrusaConnectLocalDialogs_hpp_
#define slic3r_GUI_PrusaConnectLocalDialogs_hpp_

#include <memory>

#include <boost/filesystem/path.hpp>
#include <wx/string.h>

class wxWindow;

namespace Slic3r {

class DynamicPrintConfig;
class PrusaConnectLocal;

namespace GUI {

class PrintHostSendDialog;

// Shows the pairing code until it is approved in the browser. False with an empty `error` when somebody canceled.
bool sign_in_to_prusa_connect_local(wxWindow* parent, const PrusaConnectLocal& host, wxString& error);

// The upload dialog with the server's printers in it. Signs in first when that is needed.
// Null when there is nothing to show, and then the person already knows why.
std::unique_ptr<PrintHostSendDialog> make_prusa_connect_local_send_dialog(wxWindow* parent, const PrusaConnectLocal& host, const DynamicPrintConfig& config,
                                                                          const boost::filesystem::path& path, bool switch_to_device_tab);

}} // namespace Slic3r::GUI

#endif
