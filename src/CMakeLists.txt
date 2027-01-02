cmake_minimum_required(VERSION 3.13)
project(OrcaSlicer-native)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Include dev-utils for encoding check and other utilities
add_subdirectory(dev-utils)
# add_subdirectory(avrdude)
# Note: semver and hints are now included from deps_src/CMakeLists.txt

find_package(libnoise REQUIRED)

add_subdirectory(libslic3r)

if (SLIC3R_GUI)
    # Before wxWidgets is found, so the automation core builds without wx (see its CMakeLists.txt).
    add_subdirectory(libslic3r_automation)
    add_subdirectory(glad)
    # imgui, imguizmo, and hidapi are now included from deps_src
    add_subdirectory(libvgcode)

    if(WIN32)
        message(STATUS "WXWIN environment set to: $ENV{WXWIN}")
    elseif(UNIX)
        set(wxWidgets_USE_UNICODE ON)
        if(SLIC3R_STATIC)
            set(wxWidgets_USE_STATIC ON)
        else()
            set(wxWidgets_USE_STATIC OFF)
        endif()
    endif()

    if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set (wxWidgets_CONFIG_OPTIONS "--toolkit=gtk${SLIC3R_GTK}")
        find_package(wxWidgets 3.3 REQUIRED COMPONENTS base core adv html gl aui net media webview)
    else ()
        # propgrid is required by wxInspector.
        find_package(wxWidgets 3.3 CONFIG REQUIRED COMPONENTS html adv gl core base webview aui net media propgrid)
    endif ()

    if(UNIX)
        message(STATUS "wx-config path: ${wxWidgets_CONFIG_EXECUTABLE}")
    endif()

    if(wxWidgets_USE_FILE)
        include(${wxWidgets_USE_FILE})
    endif()

    if(APPLE AND TARGET wx::wxgl)
        # Newer wxWidgets CMake exports may inject the macOS OpenGL framework
        # as a quoted file path inside wx::wxgl, which Ninja then treats as a
        # missing input file. Orca links OpenGL explicitly elsewhere, so strip
        # these broken pseudo-paths from the imported target.
        get_target_property(_wx_gl_libs wx::wxgl INTERFACE_LINK_LIBRARIES)
        if(_wx_gl_libs)
            list(FILTER _wx_gl_libs EXCLUDE REGEX "framework OpenGL")
            set_target_properties(wx::wxgl PROPERTIES INTERFACE_LINK_LIBRARIES "${_wx_gl_libs}")
        endif()
    endif()

    find_package(JPEG QUIET)

    string(REGEX MATCH "wxpng" WX_PNG_BUILTIN ${wxWidgets_LIBRARIES})
    if (PNG_FOUND AND NOT WX_PNG_BUILTIN)
        list(FILTER wxWidgets_LIBRARIES EXCLUDE REGEX png)
        list(APPEND wxWidgets_LIBRARIES ${PNG_LIBRARIES})
    endif ()

    string(REGEX MATCH "wxjpeg" WX_JPEG_BUILTIN ${wxWidgets_LIBRARIES})
    if (JPEG_FOUND AND NOT WX_JPEG_BUILTIN)
        list(FILTER wxWidgets_LIBRARIES EXCLUDE REGEX jpeg)
        list(APPEND wxWidgets_LIBRARIES ${JPEG_LIBRARIES})
    endif ()

    string(REGEX MATCH "wxexpat" WX_EXPAT_BUILTIN ${wxWidgets_LIBRARIES})
    if (EXPAT_FOUND AND NOT WX_EXPAT_BUILTIN)
        list(FILTER wxWidgets_LIBRARIES EXCLUDE REGEX expat)
        list(APPEND wxWidgets_LIBRARIES ${EXPAT_LIBRARIES})
    endif ()

    # This is an issue in the new wxWidgets cmake build, doesn't deal with librt
    find_library(LIBRT rt)
    if(LIBRT)
        list(APPEND wxWidgets_LIBRARIES ${LIBRT})
    endif()

    # This fixes a OpenGL linking issue on OSX. wxWidgets cmake build includes
    # wrong libs for opengl in the link line and it does not link to it by himself.
    # libslic3r_gui will link to opengl anyway, so lets override wx
    list(FILTER wxWidgets_LIBRARIES EXCLUDE REGEX OpenGL)

#    list(REMOVE_ITEM wxWidgets_LIBRARIES oleacc)

    find_package(wxInspector REQUIRED)
    # wxInspector 1.0.0 installs its headers but accidentally declares the
    # INSTALL_INTERFACE include directory PRIVATE, so its imported target does
    # not expose them to consumers. Restore the package prefix include path until
    # the upstream export is fixed.
    get_filename_component(WXINSPECTOR_PREFIX "${wxInspector_DIR}/../../.." ABSOLUTE)
    target_include_directories(wxInspector::wxInspector INTERFACE "${WXINSPECTOR_PREFIX}/include")

    # wxInspector's exported interface names the release wxWidgets import
    # libraries, which a Debug build cannot link. wx is linked above instead.
    get_target_property(_wxinspector_interface wxInspector::wxInspector INTERFACE_LINK_LIBRARIES)
    if (_wxinspector_interface)
        list(FILTER _wxinspector_interface EXCLUDE REGEX "wx(base|msw)3[0-9]u[_.]")
        set_target_properties(wxInspector::wxInspector PROPERTIES
            INTERFACE_LINK_LIBRARIES "${_wxinspector_interface}")
    endif ()

    list(APPEND wxWidgets_LIBRARIES "wxInspector::wxInspector")

    message(STATUS "wx libs: ${wxWidgets_LIBRARIES}")

    add_subdirectory(slic3r)
endif()

if(ORCA_TOOLS)
    # OrcaSlicer_profile_validator
    if(APPLE)
        add_executable(OrcaSlicer_profile_validator MACOSX_BUNDLE dev-utils/OrcaSlicer_profile_validator.cpp)
        set_target_properties(OrcaSlicer_profile_validator PROPERTIES
            MACOSX_BUNDLE TRUE
            MACOSX_BUNDLE_BUNDLE_NAME "OrcaSlicer Profile Validator"
            MACOSX_BUNDLE_BUNDLE_VERSION "${SLIC3R_VERSION}"
            MACOSX_BUNDLE_SHORT_VERSION_STRING "${SLIC3R_VERSION}"
            MACOSX_BUNDLE_IDENTIFIER "com.orcaslicer.OrcaSlicer.profile-validator"
            MACOSX_BUNDLE_COPYRIGHT "© 2026 OrcaSlicer Pte Ltd All Rights Reserved"
            MACOSX_BUNDLE_GUI_IDENTIFIER "com.orcaslicer.OrcaSlicer.profile-validator"
        )
    else()
        add_executable(OrcaSlicer_profile_validator dev-utils/OrcaSlicer_profile_validator.cpp)
    endif()
    target_link_libraries(OrcaSlicer_profile_validator libslic3r boost_headeronly libcurl OpenSSL::SSL OpenSSL::Crypto)
    target_compile_definitions(OrcaSlicer_profile_validator PRIVATE -DBOOST_ALL_NO_LIB -DBOOST_USE_WINAPI_VERSION=0x602 -DBOOST_SYSTEM_USE_UTF8)
endif()

# Create a slic3r executable
# Process manifests for various platforms.
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/dev-utils/platform/msw/OrcaSlicer.rc.in ${CMAKE_CURRENT_BINARY_DIR}/OrcaSlicer.rc @ONLY)
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/dev-utils/platform/msw/OrcaSlicerUpdater.rc.in ${CMAKE_CURRENT_BINARY_DIR}/OrcaSlicerUpdater.rc @ONLY)
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/dev-utils/platform/msw/OrcaSlicer.manifest.in ${CMAKE_CURRENT_BINARY_DIR}/OrcaSlicer.manifest @ONLY)
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/dev-utils/platform/osx/Info.plist.in ${CMAKE_CURRENT_BINARY_DIR}/Info.plist @ONLY)
if (WIN32)
    add_library(OrcaSlicer SHARED OrcaSlicer.cpp OrcaSlicer.hpp)
else ()
    add_executable(OrcaSlicer OrcaSlicer.cpp OrcaSlicer.hpp)
endif ()

if (MINGW)
    target_link_options(OrcaSlicer PUBLIC "-Wl,-allow-multiple-definition")
    set_target_properties(OrcaSlicer PROPERTIES PREFIX "")
endif (MINGW)

# The GUI embeds the bundled shared libpython (libslic3r_gui -> pybind11::embed);
# the dep recipe stamps it with an @rpath id / plain SONAME, so the executable
# needs an rpath entry for each layout in the "Bundled Python/uv layout" map
# further down. Dead entries are skipped by the loader.
# OrcaSlicer_profile_validator links libslic3r only (no Python).
if (APPLE)
    # A linker flag rather than the BUILD_RPATH property because the release
    # flow uses the Xcode generator, which does not honor BUILD_RPATH.
    target_link_options(OrcaSlicer PRIVATE "LINKER:-rpath,@executable_path/python/lib")
elseif (UNIX AND NOT WIN32)
    set_target_properties(OrcaSlicer PROPERTIES
        # Build tree + AppImage, which packages the build-tree binary.
        BUILD_RPATH "$ORIGIN/python/lib;$ORIGIN/../lib/python/lib"
        # Flatpak (cmake --install).
        INSTALL_RPATH "$ORIGIN/../libpython/lib")
endif ()

if (NOT WIN32 AND NOT APPLE)
    # Binary name on unix like systems (Linux, Unix)
    set_target_properties(OrcaSlicer PROPERTIES OUTPUT_NAME "orca-slicer")
    set(SLIC3R_APP_CMD "orca-slicer")
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/dev-utils/platform/unix/build_linux_image.sh.in ${CMAKE_CURRENT_BINARY_DIR}/build_linux_image.sh USE_SOURCE_PERMISSIONS @ONLY)
endif ()

target_link_libraries(OrcaSlicer libslic3r cereal::cereal)
# target_include_directories(OrcaSlicer PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/slic3r)
if (APPLE)
#    add_compile_options(-stdlib=libc++)
#    add_definitions(-DBOOST_THREAD_DONT_USE_CHRONO -DBOOST_NO_CXX11_RVALUE_REFERENCES -DBOOST_THREAD_USES_MOVE)
    # -liconv: boost links to libiconv by default
    target_link_libraries(OrcaSlicer "-liconv -framework IOKit" "-framework CoreFoundation" "-framework AVFoundation" "-framework AVKit" "-framework CoreMedia" "-framework VideoToolbox" -lc++)
elseif (MSVC)
    # Manifest is provided through OrcaSlicer.rc, don't generate your own.
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} /MANIFEST:NO")
else ()
    # Boost on Raspberry-Pi does not link to pthreads explicitly.
    target_link_libraries(OrcaSlicer ${CMAKE_DL_LIBS} -lstdc++ Threads::Threads pangoft2-1.0)
endif ()

if (SLIC3R_GUI)
#    target_link_libraries(OrcaSlicer ws2_32 uxtheme setupapi libslic3r_gui ${wxWidgets_LIBRARIES})
target_link_libraries(OrcaSlicer libslic3r_gui wxInspector::wxInspector)
    if (MSVC)
        # Generate debug symbols even in release mode.
        target_link_options(OrcaSlicer PUBLIC "$<$<CONFIG:RELEASE>:/DEBUG>")
        target_link_libraries(OrcaSlicer ws2_32.lib user32.lib Setupapi.lib)
    elseif (MINGW)
        target_link_libraries(OrcaSlicer ws2_32 uxtheme setupapi)
    elseif (APPLE)
        target_link_libraries(OrcaSlicer "-framework OpenGL")
    else ()
        target_link_libraries(OrcaSlicer -ldl)
    endif ()
    #if (WIN32)
    #    find_library(PSAPI_LIB NAMES Psapi)
    #    target_link_libraries(OrcaSlicer ${PSAPI_LIB})
    #endif ()
endif ()

# On Windows, a shim application is required to produce a console / non console version of the Slic3r application.
# Also the shim may load the Mesa software OpenGL renderer if the default renderer does not support OpenGL 2.0 and higher.
if (WIN32)
    if (MINGW)
        set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -municode")
    endif()

    cmake_policy(PUSH)
    if (POLICY CMP0112)
        # Let stage_mesa use TARGET_FILE_DIR without depending on the launcher.
        cmake_policy(SET CMP0112 NEW)
    endif ()
    add_executable(OrcaSlicer_app_gui WIN32 OrcaSlicer_app_msvc.cpp ${CMAKE_CURRENT_BINARY_DIR}/OrcaSlicer.rc)
    cmake_policy(POP)
    # Generate debug symbols even in release mode.
    if(MSVC)
        target_link_options(OrcaSlicer_app_gui PUBLIC "$<$<CONFIG:RELEASE>:/DEBUG>")
    endif()
    target_compile_definitions(OrcaSlicer_app_gui PRIVATE "$<$<NOT:$<CONFIG:RelWithDebInfo>>:SLIC3R_WRAPPER_NOCONSOLE>")
    add_dependencies(OrcaSlicer_app_gui OrcaSlicer)
    set_target_properties(OrcaSlicer_app_gui PROPERTIES
        OUTPUT_NAME "orca-slicer"
        WIN32_EXECUTABLE "$<NOT:$<CONFIG:RelWithDebInfo>>"
    )
    target_link_libraries(OrcaSlicer_app_gui PRIVATE boost_headeronly)

    if (SLIC3R_GUI AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|X86|ARM64)$")
        include("${CMAKE_CURRENT_SOURCE_DIR}/../deps/mesa/runtime.cmake")
        set(_mesa_files)
        foreach(_file IN LISTS ORCA_MESA_DLLS ORCA_MESA_LICENSES)
            list(APPEND _mesa_files "${CMAKE_PREFIX_PATH}/mesa/${_file}")
        endforeach()

        set(_mesa_output "$<TARGET_FILE_DIR:OrcaSlicer_app_gui>/mesa")
        set(_mesa_copy_commands
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_mesa_output}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_mesa_files} "${_mesa_output}")
        if (POLICY CMP0112)
            add_custom_target(stage_mesa ${_mesa_copy_commands} DEPENDS ${_mesa_files} VERBATIM)
            add_dependencies(OrcaSlicer_app_gui stage_mesa)
        else ()
            add_custom_command(TARGET OrcaSlicer_app_gui POST_BUILD ${_mesa_copy_commands} VERBATIM)
        endif ()
        install(FILES ${_mesa_files} DESTINATION mesa)
    endif ()
endif ()

# The updater helper: a tiny separate GUI binary that outlives the application,
# downloads and verifies the new build and hands it to the per-platform install.
# Deliberately built from its own sources only, so it never pulls the Plater or
# the main application's GUI headers.
if (SLIC3R_GUI AND WIN32)
    set(UPDATER_HELPER_SOURCES
        slic3r/UpdateHelper/main.cpp
        slic3r/UpdateHelper/UpdateHelperFrame.cpp
        slic3r/UpdateHelper/UpdateHelperFrame.hpp
        slic3r/UpdateHelper/HttpDownloader.cpp
        slic3r/UpdateHelper/HttpDownloader.hpp
        slic3r/UpdateHelper/InstallApply.cpp
        slic3r/UpdateHelper/InstallApply.hpp
        slic3r/UpdateHelper/InstallDecision.hpp
        slic3r/UpdateHelper/InstallPlatform.hpp
        slic3r/UpdateHelper/apply_windows.cpp
        # The helper's window is the application's startup splash, compiled from the same
        # file: the widget holds no dependency on libslic3r_gui, so both targets can build it.
        slic3r/GUI/Widgets/SplashScreen.cpp
        slic3r/GUI/Widgets/SplashScreen.hpp
    )

    add_executable(OrcaSlicerUpdater WIN32 ${UPDATER_HELPER_SOURCES} ${CMAKE_CURRENT_BINARY_DIR}/OrcaSlicerUpdater.rc)

    target_include_directories(OrcaSlicerUpdater PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    if (wxWidgets_INCLUDE_DIRS)
        target_include_directories(OrcaSlicerUpdater PRIVATE ${wxWidgets_INCLUDE_DIRS})
    endif ()
    # Mirror libslic3r_gui: wxWidgets' own build flags must match the static
    # widget libraries we link, or wx's assertion helpers go missing.
    target_compile_definitions(OrcaSlicerUpdater PRIVATE ${wxWidgets_DEFINITIONS}
        $<$<CONFIG:Debug>:${wxWidgets_DEFINITIONS_DEBUG}>)
    if (SLIC3R_STATIC)
        target_compile_definitions(OrcaSlicerUpdater PRIVATE -DwxDEBUG_LEVEL=0)
    endif ()

    # The publisher the downloaded artifact must be signed by: the Authenticode signer's
    # display name. Empty disables the check with a warning, which is what a local build
    # wants; version.inc refuses to configure with ORCA_RELEASE_BUILD=ON and an empty
    # pin, so a build that ships installers always carries one.
    target_compile_definitions(OrcaSlicerUpdater PRIVATE
        "ORCA_UPDATER_PUBLISHER=\"${ORCA_UPDATER_PUBLISHER}\"")

    target_link_libraries(OrcaSlicerUpdater libslic3r boost_headeronly cereal::cereal ${wxWidgets_LIBRARIES} libcurl OpenSSL::SSL OpenSSL::Crypto)
    # libcurl's peer.c calls if_nametoindex, which lives in iphlpapi.
    target_link_libraries(OrcaSlicerUpdater iphlpapi)
    if (TARGET Threads::Threads)
        target_link_libraries(OrcaSlicerUpdater Threads::Threads)
    endif ()

    # `just build` builds only OrcaSlicer, and the update flow is useless without
    # the helper next to it.
    add_dependencies(OrcaSlicer OrcaSlicerUpdater)
endif ()

# Link the resources dir to where Slic3r GUI expects it
set(output_dlls_Release "")
set(output_dlls_Debug "")
set(output_dlls_RelWithDebInfo "")
# ---- Bundled Python/uv layout (canonical map) ---------------------------
# The runtime and uv are staged three ways because packaging differs:
#   install() rules          - Windows installer; on FHS/Flatpak they stage
#                              only uv (Flatpak's runtime comes from the deps
#                              build installing to /app/libpython; plain FHS
#                              installs bundle no python runtime)
#   POST_BUILD copies (here) - build-tree runs, and the macOS .app/AppImage
#                              flows, which package the build tree and
#                              never run install()
#   packaging scripts        - build_release_macos.sh (copies the .app),
#                              build_linux_image.sh.in (assembles $APPDIR)
# Final locations relative to the executable:
#   Windows:  <exe dir>/python            <resources>/tools/uv
#   macOS:    Contents/MacOS/python       Contents/MacOS/tools/uv
#   AppImage: $APPDIR/lib/python          $APPDIR/resources/tools/uv
#   Flatpak:  /app/libpython (dep prefix) /app/share/OrcaSlicer/tools/uv
# Runtime lookup: PythonInterpreter::initialize() / bundled_uv_path().
# libpython resolution: rpath on the OrcaSlicer target (above); the dep
# recipe gives the bundled interpreter a self-relative rpath.
# --------------------------------------------------------------------------
if (WIN32)
    # This has to be a separate target due to the windows command line length limits
    add_custom_target(COPY_DLLS ALL DEPENDS OrcaSlicer)

    if (CMAKE_CONFIGURATION_TYPES)
        foreach (CONF ${CMAKE_CONFIGURATION_TYPES})
            file(TO_NATIVE_PATH "${CMAKE_CURRENT_BINARY_DIR}/${CONF}" WIN_CONF_OUTPUT_DIR)
            file(TO_NATIVE_PATH "${CMAKE_CURRENT_BINARY_DIR}/${CONF}/resources" WIN_RESOURCES_SYMLINK)
            add_custom_command(TARGET OrcaSlicer POST_BUILD
                COMMAND if exist "${WIN_CONF_OUTPUT_DIR}" "("
                        if not exist "${WIN_RESOURCES_SYMLINK}" "("
                            mklink /J "${WIN_RESOURCES_SYMLINK}" "${SLIC3R_RESOURCES_DIR_WIN}"
                        ")"
                    ")"
                COMMENT "Symlinking the resources directory into the build tree"
                VERBATIM
            )
        endforeach ()
    else ()
        file(TO_NATIVE_PATH "${CMAKE_CURRENT_BINARY_DIR}/resources" WIN_RESOURCES_SYMLINK)
        add_custom_command(TARGET OrcaSlicer POST_BUILD
            COMMAND if not exist "${WIN_RESOURCES_SYMLINK}" "(" mklink /J "${WIN_RESOURCES_SYMLINK}" "${SLIC3R_RESOURCES_DIR_WIN}" ")"
            COMMENT "Symlinking the resources directory into the build tree"
            VERBATIM
        )
    endif ()
    # copy libpython to the bin folder for Windows
    add_custom_command(TARGET OrcaSlicer POST_BUILD
        COMMAND ${CMAKE_COMMAND} "-DSOURCE=${CMAKE_PREFIX_PATH}/libpython"
            "-DDESTINATION=$<TARGET_FILE_DIR:OrcaSlicer>/python"
            "-DSTAMP=${CMAKE_CURRENT_BINARY_DIR}/python_runtime_$<CONFIG>.stamp"
            -P "${CMAKE_SOURCE_DIR}/cmake/modules/StagePythonRuntime.cmake"
        COMMENT "Updating the Python runtime in the build tree"
        VERBATIM)

    if (CMAKE_CONFIGURATION_TYPES)
        # Multi-config generators (Visual Studio, Ninja Multi-Config): copy per config.
        foreach (cfg ${CMAKE_CONFIGURATION_TYPES})
            if ("${cfg}" STREQUAL "Debug")
                orcaslicer_copy_dlls(COPY_DLLS "Debug" "d" output_dlls_Debug)
            elseif("${cfg}" STREQUAL "RelWithDebInfo")
                orcaslicer_copy_dlls(COPY_DLLS "RelWithDebInfo" "" output_dlls_RelWithDebInfo)
            else()
                orcaslicer_copy_dlls(COPY_DLLS "${cfg}" "" output_dlls_${cfg})
            endif()
        endforeach()
    else()
        # Single-config generators (Ninja): use CMAKE_BUILD_TYPE.
        if ("${CMAKE_BUILD_TYPE}" STREQUAL "Debug")
            orcaslicer_copy_dlls(COPY_DLLS "Debug" "d" output_dlls_Debug)
        elseif("${CMAKE_BUILD_TYPE}" STREQUAL "RelWithDebInfo")
            orcaslicer_copy_dlls(COPY_DLLS "RelWithDebInfo" "" output_dlls_RelWithDebInfo)
        else()
            orcaslicer_copy_dlls(COPY_DLLS "Release" "" output_dlls_Release)
        endif()
    endif()

else ()
    if (NOT APPLE)
        set(output_sos_Release "")
        set(output_sos_Debug "")
        add_custom_target(OrcaSlicerSosCopy ALL DEPENDS OrcaSlicer)
        if ("${CMAKE_BUILD_TYPE}" STREQUAL "Debug")
            orcaslicer_copy_sos(OrcaSlicerSosCopy "Debug" "d" output_sos_Debug)
        else()
            orcaslicer_copy_sos(OrcaSlicerSosCopy "Release" "" output_sos_Release)
        endif()
    endif()
    if (APPLE AND NOT CMAKE_MACOSX_BUNDLE)
        # On OSX, the name of the binary matches the name of the Application.
        add_custom_command(TARGET OrcaSlicer POST_BUILD
            COMMAND ln -sf OrcaSlicer orca-slicer
            WORKING_DIRECTORY "$<TARGET_FILE_DIR:OrcaSlicer>"
            VERBATIM)
    endif ()
    if (XCODE)
        # Because of Debug/Release/etc. configurations (similar to MSVC) the slic3r binary is located in an extra level
        set(BIN_RESOURCES_DIR "${CMAKE_CURRENT_BINARY_DIR}/resources")
        set(BIN_DIR "${CMAKE_CURRENT_BINARY_DIR}")
        set(BIN_CONF_DIR "Debug")
    else ()
        set(BIN_RESOURCES_DIR "${CMAKE_CURRENT_BINARY_DIR}/../resources")
        set(BIN_DIR "$<TARGET_FILE_DIR:OrcaSlicer>")
    endif ()
    if (CMAKE_MACOSX_BUNDLE)
        if (CMAKE_CONFIGURATION_TYPES)
            set(BIN_RESOURCES_DIR "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/OrcaSlicer.app/Contents/Resources")
            set(BIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/OrcaSlicer.app/Contents/MacOS")
        else()
            set(BIN_RESOURCES_DIR "${CMAKE_CURRENT_BINARY_DIR}/OrcaSlicer.app/Contents/Resources")
            set(BIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/OrcaSlicer.app/Contents/MacOS")
        endif()
        set(MACOSX_BUNDLE_ICON_FILE Icon.icns)
        set(MACOSX_BUNDLE_BUNDLE_NAME "OrcaSlicer")
        set(MACOSX_BUNDLE_SHORT_VERSION_STRING ${SoftFever_VERSION})
        # Sparkle orders updates by CFBundleVersion alone, so the version has to come
        # before the time: a patch of an older release, built later, must not outrank a
        # newer one. rank = major*10000 + minor*100 + patch (2.6.0 -> 20600), then a slot
        # that puts the final release of a version above every prerelease of it
        # (a later-built rc must not be offered to a user on the final), then the
        # timestamp to the minute. rank * 10^13 is 2.06e17 for 2.6.0, inside the
        # 64-bit integer Sparkle reads; the limits are a major up to 92 and a patch
        # below 100. Two builds of one version order by time unless they land in the
        # same minute. The build timestamp is already required of a release, e.g.
        # 2026-11-30T12:34:56Z -> 202611301234.
        if (ORCA_BUILD_TIMESTAMP)
            string(REGEX REPLACE "[^0-9]" "" _orca_timestamp "${ORCA_BUILD_TIMESTAMP}")
            string(LENGTH "${_orca_timestamp}" _orca_timestamp_len)
            if ("${_orca_timestamp_len}" GREATER 12)
                string(SUBSTRING "${_orca_timestamp}" 0 12 _orca_timestamp)
            endif ()
            math(EXPR _orca_version_rank
                "${ORCA_VERSION_MAJOR} * 10000 + ${ORCA_VERSION_MINOR} * 100 + ${ORCA_VERSION_PATCH}")
            # A suffix (-dev, -rc1, -beta, -alpha) makes it a prerelease.
            if ("${SoftFever_VERSION}" MATCHES "-")
                set(_orca_release_slot 0)
            else ()
                set(_orca_release_slot 1000000000000)
            endif ()
            math(EXPR _orca_bundle_version
                "${_orca_version_rank} * 10000000000000 + ${_orca_release_slot} + ${_orca_timestamp}")
            set(MACOSX_BUNDLE_BUNDLE_VERSION "${_orca_bundle_version}")
        else ()
            # A developer build has nothing to order by, and an empty CFBundleVersion is
            # not a value LaunchServices or Sparkle will read.
            set(MACOSX_BUNDLE_BUNDLE_VERSION "0")
        endif ()
        set(MACOSX_BUNDLE_COPYRIGHT "Copyright(C) 2022-2024 Li Jiang All Rights Reserved")
        if (XCODE)
            # Xcode's CodeSign phase fails on the bundled Python runtime's dotted
            # dirs (python3.12) under Contents/MacOS. Skip it for local dev builds
            # and let the linker ad-hoc sign; the shipped bundle is signed by the
            # Ninja/CI packaging path (build_release_macos.sh, build_orca.yml).
            set_target_properties(OrcaSlicer PROPERTIES XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED NO)
        endif()
    endif()
    add_custom_command(TARGET OrcaSlicer POST_BUILD
        COMMAND ln -sfn "${SLIC3R_RESOURCES_DIR}" "${BIN_RESOURCES_DIR}"
        COMMENT "Symlinking the resources directory into the build tree"
        VERBATIM)
    add_custom_command(TARGET OrcaSlicer POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E rm -rf "${BIN_DIR}/python"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_PREFIX_PATH}/libpython" "${BIN_DIR}/python"
        COMMENT "Copying Python runtime into the build tree"
        VERBATIM)
    # Stage uv next to the binary for the build-tree/.app flows, which never
    # run install() -- see the layout map above; lookup is bundled_uv_path().
    if(ORCA_BUNDLED_UV_EXECUTABLE AND EXISTS "${ORCA_BUNDLED_UV_EXECUTABLE}")
        add_custom_command(TARGET OrcaSlicer POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${BIN_DIR}/tools/uv"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${ORCA_BUNDLED_UV_EXECUTABLE}" "${BIN_DIR}/tools/uv/${ORCA_BUNDLED_UV_FILENAME}"
            COMMAND chmod +x "${BIN_DIR}/tools/uv/${ORCA_BUNDLED_UV_FILENAME}"
            COMMENT "Copying bundled uv into the build tree"
            VERBATIM)
    endif()
    if (CMAKE_MACOSX_BUNDLE)
        # Sparkle is linked by libslic3r_gui and loaded through the rpath
        # @executable_path/../Frameworks, so the framework has to sit inside the bundle.
        # build_release_macos.sh packages this copy. ditto, not copy_directory: the
        # framework is a versioned bundle whose symlinks and signature must survive the copy.
        orca_find_sparkle_framework()
        if (ORCA_SPARKLE_FRAMEWORK)
            add_custom_command(TARGET OrcaSlicer POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_CONTENT_DIR:OrcaSlicer>/Frameworks"
                COMMAND ditto "${ORCA_SPARKLE_FRAMEWORK}" "$<TARGET_BUNDLE_CONTENT_DIR:OrcaSlicer>/Frameworks/Sparkle.framework"
                COMMENT "Copying Sparkle.framework into the app bundle"
                VERBATIM)
            # The copy runs after linking, so a new Sparkle in the deps has to relink the app.
            set_property(TARGET OrcaSlicer APPEND PROPERTY LINK_DEPENDS "${ORCA_SPARKLE_FRAMEWORK}/Sparkle")
        endif ()
    endif ()
endif ()

# Slic3r binary install target. Default build type is release in case no CMAKE_BUILD_TYPE is provided.
if( ("${CMAKE_BUILD_TYPE}" STREQUAL "Release") OR ("${CMAKE_BUILD_TYPE}" STREQUAL "") )
    set (build_type "Release")
    set(CMAKE_BUILD_POSTFIX "")
elseif ("${CMAKE_BUILD_TYPE}" STREQUAL "RelWithDebInfo")
    set (build_type "RelWithDebInfo")
    set(CMAKE_BUILD_POSTFIX "")
else()
    set (build_type "Debug")
    set(CMAKE_BUILD_POSTFIX "d")
endif()
message(STATUS "libslic3r-CMAKE_BUILD_TYPE: ${build_type}")
message(STATUS "CMAKE_CURRENT_BINARY_DIR: ${CMAKE_CURRENT_BINARY_DIR}")
if (WIN32)
    install(TARGETS OrcaSlicer RUNTIME DESTINATION ".")
    # The runtime looks for the updater at <exe dir>/updater and copies that whole
    # folder, so the helper travels with the libraries it needs.
    if (TARGET OrcaSlicerUpdater)
        install(TARGETS OrcaSlicerUpdater RUNTIME DESTINATION "updater")
    endif ()
    if (MSVC)
        install(TARGETS OrcaSlicer_app_gui RUNTIME DESTINATION ".")
    endif ()
    install(FILES ${output_dlls_${build_type}} DESTINATION ".")
    install(DIRECTORY "${CMAKE_PREFIX_PATH}/libpython/" DESTINATION "python")
else ()
    if (APPLE)
    else()
        install(FILES ${output_sos_${build_type}} DESTINATION "${CMAKE_INSTALL_PREFIX}")
    endif()
    install(TARGETS OrcaSlicer RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}" BUNDLE DESTINATION ${CMAKE_INSTALL_BINDIR})
endif ()
