include("${CMAKE_CURRENT_LIST_DIR}/runtime.cmake")

set(_mesa_version 26.3.1)
set(_mesa_download_options)
set(_mesa_extract_command)
if (DEPS_ARCH STREQUAL "arm64")
    set(_mesa_repo mmozeiko/build-mesa)
    set(_mesa_archive "mesa-llvmpipe-arm64-${_mesa_version}.7z")
    set(_mesa_sha256 c74c960c0416f3fa7f55dd877c34bbb1408f097cdf20a5638cd10ac1c90ae3c5)
    set(_mesa_dll_dir "<SOURCE_DIR>")

    # CMake's 7z extractor does not support this archive's ARM64 filter.
    set(_mesa_7zip_version 26.06)
    set(_mesa_7zip_dir "${DEP_DOWNLOAD_DIR}/Mesa-7zip-${_mesa_7zip_version}")
    ExternalProject_Add(dep_Mesa_7zip
        DOWNLOAD_DIR "${_mesa_7zip_dir}"
        URL "https://github.com/ip7z/7zip/releases/download/${_mesa_7zip_version}/7zr.exe"
        URL_HASH SHA256=e80db2dad715a6c5adabe292d31ed54e11f4e9b99ca349827b50573b175891bc
        TLS_VERIFY ON
        DOWNLOAD_NO_EXTRACT TRUE
        CONFIGURE_COMMAND ""
        BUILD_COMMAND ""
        INSTALL_COMMAND ""
    )
    set(_mesa_download_options DOWNLOAD_NO_EXTRACT TRUE DEPENDS dep_Mesa_7zip)
    set(_mesa_extract_command
        COMMAND "${_mesa_7zip_dir}/7zr.exe" e -y "-o<SOURCE_DIR>" "<DOWNLOADED_FILE>" opengl32.dll)
else ()
    set(_mesa_repo pal1000/mesa-dist-win)
    set(_mesa_archive "mesa3d-${_mesa_version}-release-msvc.7z")
    set(_mesa_sha256 64e84cf13d67dd354640bf443ed0445e6a83afd06a5729f0750b3744d633b3f1)
    set(_mesa_dll_dir "<SOURCE_DIR>/${DEPS_ARCH}")
endif ()
set(_mesa_archive_dlls)
foreach(_dll IN LISTS ORCA_MESA_DLLS)
    list(APPEND _mesa_archive_dlls "${_mesa_dll_dir}/${_dll}")
endforeach()
set(_mesa_license_files)
foreach(_license IN LISTS ORCA_MESA_LICENSES)
    list(APPEND _mesa_license_files "${CMAKE_CURRENT_LIST_DIR}/licenses/${_license}")
endforeach()

ExternalProject_Add(dep_Mesa
    PREFIX "${CMAKE_CURRENT_BINARY_DIR}/dep_Mesa-${_mesa_version}-prefix"
    DOWNLOAD_DIR "${DEP_DOWNLOAD_DIR}/Mesa-${DEPS_ARCH}"
    URL "https://github.com/${_mesa_repo}/releases/download/${_mesa_version}/${_mesa_archive}"
    URL_HASH "SHA256=${_mesa_sha256}"
    TLS_VERIFY ON
    ${_mesa_download_options}
    INSTALL_DIR "${DESTDIR}"
    CONFIGURE_COMMAND ""
    BUILD_COMMAND ""
    INSTALL_COMMAND "${CMAKE_COMMAND}" -E make_directory "<INSTALL_DIR>/mesa"
    ${_mesa_extract_command}
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${_mesa_archive_dlls} ${_mesa_license_files} "<INSTALL_DIR>/mesa"
)
