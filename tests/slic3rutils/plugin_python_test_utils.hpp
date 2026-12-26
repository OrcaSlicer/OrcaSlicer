#pragma once

#include "plugin_test_utils.hpp"

#include <slic3r/plugin/PluginAuditManager.hpp>

#include <string>

namespace Slic3r {

// The interpreter's audit hook is installed only once per process. Grant each plugin fixture's
// data directory explicitly, including when another test initialized the interpreter first.
// Global grants persist for the process; each temporary directory has a unique path and is removed
// when its fixture ends.
struct ScopedPluginDataDir : ScopedDataDir
{
    explicit ScopedPluginDataDir(const std::string& tag) : ScopedDataDir(tag)
    {
        PluginAuditManager::instance().add_global_allowed_root(dir);
    }
};

} // namespace Slic3r
