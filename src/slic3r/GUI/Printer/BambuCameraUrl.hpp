#pragma once

#include <cstddef>
#include <vector>

#include <wx/string.h>

namespace Slic3r { namespace GUI {

wxString hide_id_middle_string(wxString const &str, size_t offset = 0, size_t length = -1);
wxString hide_passwd(wxString url, std::vector<wxString> const &passwords);
void     refresh_agora_url(char const *device, char const *dev_ver, char const *channel, void *context,
                           void (*callback)(void *context, char const *url));

}} // namespace Slic3r::GUI
