orcaslicer_add_cmake_project(libnoise
    URL https://github.com/SoftFever/Orca-deps-libnoise/archive/refs/tags/1.0.zip
    URL_HASH SHA256=96ffd6cc47898dd8147aab53d7d1b1911b507d9dbaecd5613ca2649468afd8b6
    # Keep git apply relative to the extracted source even for builds inside the checkout.
    PATCH_COMMAND ${CMAKE_COMMAND} -E env "GIT_CEILING_DIRECTORIES=<SOURCE_DIR>/.."
                  ${PATCH_CMD} ${CMAKE_CURRENT_LIST_DIR}/0001-Use-unsigned-arithmetic-in-IntValueNoise3D.patch
)
