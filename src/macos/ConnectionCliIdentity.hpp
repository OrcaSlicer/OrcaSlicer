#pragma once

#include <string_view>

namespace SnapmakerControl {

inline constexpr char kLauncher[] = "SnapmakerControl";
inline constexpr char kArm64[]    = "snapmaker_control_macos_arm64";
inline constexpr char kX64[]      = "snapmaker_control_macos_x64";

/** @brief Accepts only the launcher and the two CLI binaries shipped in SnapmakerControl.app. */
inline constexpr bool is_helper_executable(std::string_view name)
{ return name == kLauncher || name == kArm64 || name == kX64; }

} // namespace SnapmakerControl
