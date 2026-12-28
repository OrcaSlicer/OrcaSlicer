#pragma once

#include "libslic3r/Format/bbs_3mf.hpp"
#include <filesystem>
#include <vector>

namespace SlicerPerfTest {

using PlateInstanceIds = std::vector<std::vector<int>>;

PlateInstanceIds resolve_plate_instances(const std::filesystem::path& input,
                                         Slic3r::Model&               model,
                                         const Slic3r::PlateDataPtrs& plates,
                                         bool                         is_bbl_project);

} // namespace SlicerPerfTest
