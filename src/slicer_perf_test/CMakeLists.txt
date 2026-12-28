project(slicer_perf_test LANGUAGES CXX)

add_executable(slicer_perf_test
    main.cpp
    Workflow.cpp
    Workflow.hpp
    PlateMembership.cpp
    PlateMembership.hpp
    U1Config.cpp
    U1Config.hpp
    NanosvgRasterizer.cpp
)
set_target_properties(slicer_perf_test PROPERTIES WIN32_EXECUTABLE FALSE MACOSX_BUNDLE FALSE)
target_compile_features(slicer_perf_test PRIVATE cxx_std_17)
target_include_directories(slicer_perf_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/.."
    "${CMAKE_CURRENT_BINARY_DIR}/.."
)
target_compile_definitions(slicer_perf_test PRIVATE
    SLIC3R_RESOURCES_DIR="${SLIC3R_RESOURCES_DIR}"
    BOOST_ALL_NO_LIB
    BOOST_USE_WINAPI_VERSION=0x602
    BOOST_SYSTEM_USE_UTF8
)
target_link_libraries(slicer_perf_test PRIVATE libslic3r boost_headeronly Boost::log TBB::tbb)

if (WIN32)
    # CGAL's Windows import libraries are not exported by its static wrapper.
    find_library(SLICER_PERF_GMP_LIBRARY NAMES libgmp-10 gmp-10)
    find_library(SLICER_PERF_MPFR_LIBRARY NAMES libmpfr-4 mpfr-4)
    if (NOT SLICER_PERF_GMP_LIBRARY OR NOT SLICER_PERF_MPFR_LIBRARY)
        message(FATAL_ERROR "slicer_perf_test requires the GMP/MPFR import libraries from the Orca dependency prefix")
    endif ()
    target_link_libraries(slicer_perf_test PRIVATE
        "${SLICER_PERF_GMP_LIBRARY}" "${SLICER_PERF_MPFR_LIBRARY}" psapi bcrypt
    )
    # Reuse the application's dependency packaging without depending on the GUI.
    if (CMAKE_CONFIGURATION_TYPES)
        foreach (config IN LISTS CMAKE_CONFIGURATION_TYPES)
            Snapmaker_Orca_copy_dlls(slicer_perf_test "${config}" "" unused_perf_dlls)
        endforeach ()
    else ()
        Snapmaker_Orca_copy_dlls(slicer_perf_test "${CMAKE_BUILD_TYPE}" "" unused_perf_dlls)
    endif ()
endif ()

add_dependencies(slicer_perf_test sync_snapmaker_profiles)
encoding_check(slicer_perf_test)

if (BUILD_TESTS)
    find_package(Python3 QUIET COMPONENTS Interpreter)
    if (Python3_Interpreter_FOUND)
        if (NOT TARGET tests)
            add_custom_target(tests)
        endif ()
        add_dependencies(tests slicer_perf_test)
        add_test(NAME slicer_perf_test_plate_membership
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/plate_membership.py"
                    "$<TARGET_FILE:slicer_perf_test>" "${SLIC3R_RESOURCES_DIR}")
    endif ()
endif ()
