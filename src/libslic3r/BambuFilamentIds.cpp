#include "BambuFilamentIds.hpp"
#include "Utils.hpp"

#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <exception>
#include <nlohmann/json.hpp>
#include <string>

namespace Slic3r {

const BambuFilamentIdMap &bambu_filament_id_map()
{
    static const BambuFilamentIdMap map = [] {
        BambuFilamentIdMap m;
        const std::string  path = resources_dir() + "/printers/bambu_filament_ids.json";
        try {
            boost::nowide::ifstream file(path);
            if (!file.is_open()) {
                BOOST_LOG_TRIVIAL(warning) << "Bambu filament id map not found, ids pass through untranslated: " << path;
                return m;
            }
            nlohmann::json doc;
            file >> doc;
            for (const auto &[orca_filament_id, row] : doc.at("filaments").items()) {
                const std::string bambu_id = row.at("bambu_id").get<std::string>();
                m.to_bambu.emplace(orca_filament_id, bambu_id);
                m.to_orca.emplace(bambu_id, orca_filament_id);
            }
        } catch (const std::exception &e) {
            BOOST_LOG_TRIVIAL(error) << "Bambu filament id map unreadable, ids pass through untranslated: " << e.what();
            m = {};
        }
        return m;
    }();
    return map;
}

std::string bambu_filament_id(const std::string &orca_filament_id)
{
    const auto &map = bambu_filament_id_map().to_bambu;
    const auto  it  = map.find(orca_filament_id);
    return it != map.end() ? it->second : orca_filament_id;
}

} // namespace Slic3r
