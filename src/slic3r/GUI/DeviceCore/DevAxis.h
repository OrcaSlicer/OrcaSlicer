#pragma once
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>

namespace Slic3r {

class MachineObject;

class DevAxis
{
public:
    static std::shared_ptr<DevAxis> Create(MachineObject *obj) { return std::shared_ptr<DevAxis>( new DevAxis(obj)); }
    virtual ~DevAxis() = default;

public:
    bool IsAxisAtHomeX() const { return axis_homed('x'); }
    bool IsAxisAtHomeY() const { return axis_homed('y'); }
    bool IsAxisAtHomeZ() const { return axis_homed('z'); }

    bool IsArchCoreXY() const;

public:
    void ParseAxis(const nlohmann::json &print_json);

protected:
    DevAxis(MachineObject *obj) noexcept : m_owner(obj) {}

private:
    bool axis_homed(char axis) const {
        if (!m_homed_axes)
            return true;
        return m_homed_axes->find(axis) != std::string::npos;
    }

    MachineObject *m_owner = nullptr;

    // The axes the Printer reports homed (homed_axes), "" when none is; unset treats every axis as homed.
    std::optional<std::string> m_homed_axes;
};

} // namespace Slic3r