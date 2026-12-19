set(_wx_toolkit "")
set(_wx_debug_postfix "")
set(_wx_shared -DwxBUILD_SHARED=OFF)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(_gtk_ver 2)

    if (DEP_WX_GTK3)
        set(_gtk_ver 3)
    endif ()

    set(_wx_toolkit "-DwxBUILD_TOOLKIT=gtk${_gtk_ver}")
    if (FLATPAK)
        set(_wx_debug_postfix "d")
        set(_wx_shared -DwxBUILD_SHARED=ON -DBUILD_SHARED_LIBS:BOOL=ON)
    endif ()
endif()

if (MSVC)
    set(_wx_edge "-DwxUSE_WEBVIEW_EDGE=ON")
else ()
    set(_wx_edge "-DwxUSE_WEBVIEW_EDGE=OFF")
endif ()

# wxUSE_EXPAT=sys makes wxxml compile against the expat installed in the deps
# prefix. That library is static, and upstream expat headers declare its API
# __declspec(dllimport) unless XML_STATIC is defined, which wx never does.
if (WIN32)
    set(_wx_expat_static
        "-DCMAKE_C_FLAGS:STRING=${CMAKE_C_FLAGS} -DXML_STATIC"
        "-DCMAKE_CXX_FLAGS:STRING=${CMAKE_CXX_FLAGS} -DXML_STATIC"
    )
else ()
    set(_wx_expat_static "")
endif ()

# With a precompiled header, clang-cl can omit an exception type's copy constructor from its throw info,
# so copies of the exception share and double-free their data: https://github.com/llvm/llvm-project/issues/53486
if (MSVC AND CMAKE_C_COMPILER_ID STREQUAL "Clang")
    set(_wx_precomp OFF)
else ()
    set(_wx_precomp ON)
endif ()

# Windows only: the patch adds wxMSWAdjustDPI(), which moves the DPI every window, display and Direct2D
# target reports by the steps of the UI scale preference (wxMSWSetDPIAdjustment()), or fixes it where
# ORCASLICER_UI_SCALE is set (orca-slicer.exe --ui-scale, see src/OrcaSlicer_app_msvc.cpp).
# The git update step runs on every deps build and the patch step after it, so the patched files are
# restored first and the patch applies again cleanly.
if (WIN32)
    set(_wx_patch_cmd
        git checkout -f -- include/wx/msw/nonownedwnd.h include/wx/msw/private.h src/msw/display.cpp
                           src/msw/graphicsd2d.cpp src/msw/nonownedwnd.cpp src/msw/window.cpp
        COMMAND git apply --verbose --ignore-space-change --whitespace=fix
                ${CMAKE_CURRENT_LIST_DIR}/0001-wxmsw-ui-scale-override.patch)
else ()
    set(_wx_patch_cmd "")
endif ()

orcaslicer_add_cmake_project(
    wxWidgets
    GIT_REPOSITORY "https://github.com/OrcaSlicer/Orca-deps-wxWidgets"
    GIT_TAG 89844cb1f80b17a5916d5274cd88317cac3e2a3c
    # A shallow clone fetches only the branch head, so checking out a pinned commit fails once the
    # branch moves past it.
    GIT_SHALLOW OFF
    GIT_SUBMODULES 3rdparty/catch 3rdparty/pcre 3rdparty/libwebp
    PATCH_COMMAND ${_wx_patch_cmd}
    DEPENDS ${PNG_PKG} ${ZLIB_PKG} ${EXPAT_PKG} ${JPEG_PKG}
    CMAKE_ARGS
        -DwxBUILD_PRECOMP=${_wx_precomp}
        ${_wx_toolkit}
        "-DCMAKE_DEBUG_POSTFIX:STRING=${_wx_debug_postfix}"
        -DwxBUILD_DEBUG_LEVEL=0
        -DwxBUILD_SAMPLES=OFF
        ${_wx_shared}
        -DwxUSE_MEDIACTRL=ON
        -DwxUSE_DETECT_SM=OFF
        -DwxUSE_PRIVATE_FONTS=ON
        -DwxUSE_OPENGL=ON
        -DwxUSE_GLCANVAS_EGL=ON
        -DwxUSE_WEBREQUEST=ON
        -DwxUSE_WEBVIEW=ON
        ${_wx_edge}
        -DwxUSE_WEBVIEW_IE=OFF
        -DwxUSE_REGEX=builtin
        -DwxUSE_LIBSDL=OFF
        -DwxUSE_XTEST=OFF
        -DwxUSE_STC=OFF
        -DwxUSE_AUI=ON
        -DwxUSE_LIBPNG=sys
        -DwxUSE_ZLIB=sys
        -DwxUSE_LIBJPEG=sys
        -DwxUSE_LIBTIFF=OFF
        -DwxUSE_LIBWEBP=builtin
        -DwxUSE_EXPAT=sys
        ${_wx_expat_static}
        -DwxUSE_NANOSVG=OFF
)

# wxWidgets 3.3 cmake install doesn't include private headers.
# OrcaSlicer uses some of the private headers (for accessibility support).
# Copy the private headers directory after install.
if(MSVC)
    set(_wx_inc_dest ${DESTDIR}/include/wx)
else()
    set(_wx_inc_dest ${DESTDIR}/include/wx-3.3/wx)
endif()
ExternalProject_Add_Step(dep_wxWidgets copy_private_headers
    DEPENDEES install
    COMMENT "Copying wxWidgets private headers"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        <SOURCE_DIR>/include/wx/private
        ${_wx_inc_dest}/private
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        <SOURCE_DIR>/include/wx/generic/private
        ${_wx_inc_dest}/generic/private
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        <SOURCE_DIR>/include/wx/gtk/private
        ${_wx_inc_dest}/gtk/private
)

if (MSVC)
    add_debug_dep(dep_wxWidgets)
endif ()
