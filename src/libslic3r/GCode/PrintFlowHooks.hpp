#pragma once

#include <memory>
#include <string>
#include <vector>

namespace Slic3r {

struct Machine;
class PrintConfig;

// G-code a machine's equipment asks for at fixed points of the print flow. Each point returns nothing
// by default, and a caller writes only a non-empty result.
class PrintFlowHook
{
public:
    virtual ~PrintFlowHook() = default;

    // After the start sequence, before the first layer.
    virtual std::string before_layers(const PrintConfig &config) const;
    // The commands to run between a retract and an unretract once the first layer is done.
    virtual std::string before_second_layer(const PrintConfig &config) const;
    // After the last layer and the fan-off lines.
    virtual std::string after_layers(const PrintConfig &config) const;
};

// The hooks a machine's traits register, run in registration order.
class PrintFlowHooks
{
public:
    PrintFlowHooks() = default;
    explicit PrintFlowHooks(const Machine &machine);

    std::string before_layers(const PrintConfig &config) const;
    std::string before_second_layer(const PrintConfig &config) const;
    std::string after_layers(const PrintConfig &config) const;

private:
    std::vector<std::unique_ptr<PrintFlowHook>> m_hooks;
};

} // namespace Slic3r
