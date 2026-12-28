#include "DevStorage.h"
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>


using json = nlohmann::json;

namespace Slic3r {

DevStorage::SdcardState Slic3r::DevStorage::set_sdcard_state(int state)

{
    if (state < DevStorage::NO_SDCARD || state > DevStorage::SDCARD_STATE_NUM) {
        m_sdcard_state = DevStorage::NO_SDCARD;
    } else {
        m_sdcard_state = DevStorage::SdcardState(state);
    }
    return m_sdcard_state;
}

 void DevStorage::ParseOpcp(const json &print_json, DevStorage *system)
{
     if (system)
     {
        try {
            system->m_print_medium.clear();
            if (print_json.contains("sdcard")) {
                if (print_json["sdcard"].get<bool>())
                    system->m_sdcard_state = DevStorage::SdcardState::HAS_SDCARD_NORMAL;
                else
                    system->m_sdcard_state = DevStorage::SdcardState::NO_SDCARD;
            } else {
                system->m_sdcard_state = DevStorage::SdcardState::NO_SDCARD;
            }

            // Timelapse storage room from canonical device.cam.
            if (print_json.contains("device") && print_json["device"].is_object()) {
                const auto& device_json = print_json["device"];
                if (device_json.contains("storage") && device_json["storage"].is_object()) {
                    const auto& storage = device_json["storage"];
                    if (const auto it = storage.find("print_medium"); it != storage.end() && it->is_string()) {
                        const std::string& medium = it->get_ref<const std::string&>();
                        if (medium == "internal" || medium == "removable" || medium == "other" || medium == "unknown")
                            system->m_print_medium = medium;
                    }
                    if (const auto it = storage.find("removable_state");
                        it != storage.end() && it->is_string() &&
                        system->m_sdcard_state == DevStorage::SdcardState::HAS_SDCARD_NORMAL) {
                        // removable_state describes removable media only; sdcard remains the authority
                        // for whether the gcodes root is usable.
                        const bool removable_medium = system->m_print_medium.empty() ||
                                                      system->m_print_medium == "removable" ||
                                                      system->m_print_medium == "unknown";
                        if (removable_medium) {
                            const std::string& state = it->get_ref<const std::string&>();
                            if (state == "error")
                                system->m_sdcard_state = DevStorage::SdcardState::HAS_SDCARD_ABNORMAL;
                            else if (state == "read_only")
                                system->m_sdcard_state = DevStorage::SdcardState::HAS_SDCARD_READONLY;
                        }
                    }
                }
                if (device_json.contains("cam") && device_json["cam"].is_object()) {
                    const auto& cam_data = device_json["cam"];
                    if (const auto it = cam_data.find("tl_free_kb"); it != cam_data.end() && it->is_number_integer())
                        system->tl_free_kb = it->get<std::int64_t>();
                    if (const auto it = cam_data.find("tl_total_kb"); it != cam_data.end() && it->is_number_integer())
                        system->tl_total_kb = it->get<std::int64_t>();
                }
            }
        } catch (...) {}
     }
}

bool DevStorage::is_timelapse_storage_low(const std::string& /*storage*/) const
{
    constexpr std::int64_t THRESHOLD_KB = 20480; // Orca: 20MB (20480 KB; corrected mislabeled comment)
    return tl_free_kb >= 0 && tl_free_kb < THRESHOLD_KB;
}

} // namespace Slic3r