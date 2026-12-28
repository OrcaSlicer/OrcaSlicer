#pragma once
#include <cstdint>
#include <nlohmann/json_fwd.hpp>
#include <string>

namespace Slic3r {

class MachineObject;


class DevStorage
{
public:
    DevStorage(MachineObject *obj) : m_owner(obj){}

public:

    enum SdcardState :  int {
        NO_SDCARD = 0,
        HAS_SDCARD_NORMAL = 1,
        HAS_SDCARD_ABNORMAL = 2,
        HAS_SDCARD_READONLY = 3,
        SDCARD_STATE_NUM = 4
    };

    /* sdcard */
    SdcardState get_sdcard_state() const { return  m_sdcard_state; };
    SdcardState set_sdcard_state(int state);
    // Canonical device.storage.print_medium: internal, removable, other or unknown; empty until reported.
    const std::string& get_print_medium() const { return m_print_medium; }

    static void ParseOpcp(const nlohmann::json &print_json, DevStorage *system);

    bool is_timelapse_storage_low(const std::string& storage) const;

private:
    [[maybe_unused]] MachineObject *m_owner;
    SdcardState    m_sdcard_state  { NO_SDCARD };
    std::string    m_print_medium;
    // Timelapse storage room from canonical device.cam.tl_free_kb/tl_total_kb.
    std::int64_t tl_free_kb{-1};
    std::int64_t tl_total_kb{-1};



};

} // namespace Slic3r