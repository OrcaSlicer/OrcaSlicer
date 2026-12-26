#include "DevUpgrade.h"

#include <exception>
#include <string>
#include <boost/log/trivial.hpp>
#include <wx/string.h>
#include "slic3r/GUI/I18N.hpp"

using json = nlohmann::json;

namespace Slic3r {

int DevUpgrade::GetUpgradeProgressInt() const
{
    try {
        return std::stoi(m_upgrade_progress);
    } catch (const std::exception &e) {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": " << e.what();
    }

    return 0;
}

#define UpgradeNoError 0
#define UpgradeDownloadFailed -1
#define UpgradeVerfifyFailed -2
#define UpgradeFlashFailed -3
#define UpgradePrinting -4

wxString DevUpgrade::GetUpgradeErrCodeStr() const
{
    switch (m_upgrade_err_code) {
    case UpgradeNoError: return _L("Update successful.");
    case UpgradeDownloadFailed: return _L("Downloading failed.");
    case UpgradeVerfifyFailed: return _L("Verification failed.");
    case UpgradeFlashFailed: return _L("Update failed.");
    case UpgradePrinting: return _L("Update failed.");
    default: return _L("Update failed.");
    }

    return "";
}

} // namespace Slic3r