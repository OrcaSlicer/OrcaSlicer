//#include "D:/dev/bamboo_slicer/build_release/src/slic3r/CMakeFiles/libslic3r_gui.dir/Release/cmake_pch.hxx"
#include "DevHMS.h"
#include <cstdint>
#include <string>
#include <cstdio>
#include <nlohmann/json.hpp>
#include <exception>
#include <cassert>
#include <limits>
#include <utility>
#include <boost/log/trivial.hpp>
#include <vector>

using json = nlohmann::json;

namespace Slic3r
{

bool DevHMSItem::parse_hms_info(unsigned attr, unsigned code)
{
    bool result = true;
    m_attr = attr;
    m_code = code;
    unsigned int model_id_int = (attr >> 24) & 0xFF;
    this->m_module_id = (ModuleID)model_id_int;
    this->m_module_num = (attr >> 16) & 0xFF;
    this->m_part_id = (attr >> 8) & 0xFF;
    this->m_reserved = (attr >> 0) & 0xFF;
    unsigned msg_level_int = code >> 16;
    if (msg_level_int < (unsigned)HMS_MSG_LEVEL_MAX)
    {
        this->m_msg_level = (HMSMessageLevel)msg_level_int;
    }
    else
    {
        this->m_msg_level = HMS_UNKNOWN;
    }

    this->m_msg_code = code & 0xFFFF;
    return result;
}

std::string DevHMSItem::get_long_error_code() const
{
    char buf[64];
    // Orca: HMS long-error-code format excludes the reserved byte and keys the Orca HMS wiki lookups
    ::sprintf(buf, "%02X%02X%02X00000%1X%04X",
        this->m_module_id,
        this->m_module_num,
        this->m_part_id,
        (int)this->m_msg_level,
        this->m_msg_code);
    return std::string(buf);
}

std::string DevHMSItem::get_raw_error_code() const
{
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%08X%08X", static_cast<unsigned>(m_attr), static_cast<unsigned>(m_code));
    return buf;
}

void DevHMS::ParseHMSItems(const json& hms_json)
{
    if (!hms_json.is_array()) {
        m_malformed = true;
        BOOST_LOG_TRIVIAL(warning) << "hms: malformed container";
        return;
    }
    auto read_uint32 = [](const json& value, uint32_t& out) {
        if (value.is_number_unsigned()) {
            const auto n = value.get<uint64_t>();
            if (n > std::numeric_limits<uint32_t>::max()) return false;
            out = static_cast<uint32_t>(n);
            return true;
        }
        if (value.is_number_integer()) {
            const auto n = value.get<int64_t>();
            if (n < 0 || static_cast<uint64_t>(n) > std::numeric_limits<uint32_t>::max()) return false;
            out = static_cast<uint32_t>(n);
            return true;
        }
        return false;
    };
    std::vector<DevHMSItem> items;
    bool malformed = false;
    for (const auto& entry : hms_json) {
        uint32_t attr, code;
        if (!entry.is_object() || !entry.contains("attr") || !entry.contains("code") ||
            !read_uint32(entry["attr"], attr) || !read_uint32(entry["code"], code) ||
            (entry.contains("message") && !entry["message"].is_string())) {
            BOOST_LOG_TRIVIAL(warning) << "hms: malformed item";
            malformed = true;
            continue;
        }
        DevHMSItem item;
        item.parse_hms_info(attr, code);
        if (entry.contains("message"))
            item.m_message = entry["message"].get<std::string>();
        items.push_back(std::move(item));
    }
    m_hms_list = std::move(items);
    m_malformed = malformed;
}
}
