# Reuse tests owned by the core/GUI suites, compiling only their pure production
# sources. Keep the full suites' copies for integration coverage. Do not link
# libslic3r or libslic3r_gui here: either would bring back the expensive rebuild.
add_executable(porca_unit_tests
    ../slic3rutils/test_production_filament_report.cpp
    ../slic3rutils/test_snapmaker_print_task.cpp
    ../../src/slic3r/Utils/SnapmakerPrintTask.cpp
    ../libslic3r/test_project_slice_queue.cpp
    ../libslic3r/test_plate_print_batch.cpp
    ../libslic3r/test_project_backup_state.cpp
    ../slic3rutils/test_model_library.cpp
    ../libslic3r/test_selection_alignment.cpp
    ../libslic3r/test_discovery_policy.cpp
    ../slic3rutils/test_bambu_fleet.cpp
    ../slic3rutils/test_printer_sessions.cpp
    ../slic3rutils/test_plugin_agent_owner.cpp
    ../slic3rutils/test_printer_connection_status.cpp
    ../slic3rutils/test_porca_release.cpp
    ../../src/slic3r/Utils/PrinterConnectionStatus.cpp
    ../slic3rutils/test_prusalink_filament.cpp
    ../../src/slic3r/Utils/PrusaLinkFilament.cpp
    ../libslic3r/test_slice_comparison.cpp
    ../../src/libslic3r/SliceComparison.cpp
    ../libslic3r/test_filament_usage.cpp
    ../libslic3r/test_plate_slice_batch.cpp
    ../libslic3r/test_plate_slice_runner.cpp
    ../libslic3r/test_production_ledger.cpp
    ../libslic3r/test_production_planning.cpp
    ../slic3rutils/test_preview_layout.cpp
    ../slic3rutils/test_gcode_preview_segments.cpp
    ../slic3rutils/test_preview_estimate.cpp
    ../../src/libslic3r/FilamentUsage.cpp
    ../../src/libslic3r/PlatePrintBatch.cpp
    ../../src/libslic3r/PlateSliceBatch.cpp
    ../../src/libslic3r/PlateSliceRunner.cpp
    ../../src/libslic3r/ProductionLedger.cpp
)
target_include_directories(porca_unit_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_include_directories(porca_unit_tests SYSTEM PRIVATE ${CMAKE_SOURCE_DIR}/deps_src)
target_link_libraries(porca_unit_tests PRIVATE porca_model_library test_common boost_headeronly cereal::cereal Catch2::Catch2WithMain)
set_property(TARGET porca_unit_tests PROPERTY FOLDER "tests")

# The same cases remain registered in their original suites. Give this faster
# executable its own CTest names so both versions can be selected reliably.
orcaslicer_discover_tests(porca_unit_tests TEST_PREFIX "porca_unit/")
