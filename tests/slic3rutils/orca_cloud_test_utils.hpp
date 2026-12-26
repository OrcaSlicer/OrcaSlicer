#pragma once

#include "slic3r/Utils/OrcaCloudServiceAgent.hpp"

#include <boost/filesystem/path.hpp>

#include <memory>

// Fixtures of the tests that sign an OrcaCloud agent in.
namespace Slic3r {

// A JWT whose only claim is {"exp":4102444800} (2100-01-01). A session signed in with it never
// expires, so the agent does not try to refresh the token during a test.
inline constexpr const char* FAR_FUTURE_JWT = "eyJhbGciOiJub25lIn0.eyJleHAiOjQxMDI0NDQ4MDB9.sig";

// The encrypted token file is the one secret backend a test can observe without a system
// keychain. Every agent pointed at the same directory shares it, like separate app instances
// share the keychain entry.
inline std::unique_ptr<OrcaCloudServiceAgent> make_file_backed_agent(const boost::filesystem::path& dir)
{
    auto agent = std::make_unique<OrcaCloudServiceAgent>(dir.string());
    agent->set_use_encrypted_token_file(true);
    agent->set_config_dir(dir.string());
    return agent;
}

} // namespace Slic3r
