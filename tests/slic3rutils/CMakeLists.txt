get_filename_component(_TEST_NAME ${CMAKE_CURRENT_LIST_DIR} NAME)
add_executable(${_TEST_NAME}_tests
    ${_TEST_NAME}_tests_main.cpp
    mcp_test_utils.hpp
    test_bambu_filament_ids.cpp
    test_bbl_cert_dir.cpp
    test_bed_exclusion_fields.cpp
    test_cloud_delete_queue.cpp
    test_config_value_formatter.cpp
    test_creality_cfs_match.cpp
    test_creality_print.cpp
    test_dev_mapping.cpp
    test_dev_extruder_system.cpp
    test_dev_agent_order.cpp
    test_dev_sync_compat.cpp
    test_dev_sync_switch.cpp
    test_dev_extder_system.cpp
    test_tool_display_order.cpp
    test_calib_utils.cpp
    test_auto_flow_cali_rule.cpp
    test_ext_spool_listing.cpp
    test_device_access.cpp
    test_moonraker_opcp.cpp
    test_moonraker_printer_agent.cpp
    test_moonraker_filament_sources.cpp
    test_snapmaker_filament_match.cpp
    test_network_discovery.cpp
    test_filament_bitmap_utils.cpp
    test_colour_picker_field.cpp
    test_field_number_text.cpp
    test_filament_color_picker.cpp
    test_ams_materials_setting.cpp
    test_gcode_preview_colors.cpp
    test_gcode_text_view.cpp
    # The stops and colours of libvgcode's colour ranges, and the Overhang view's colours.
    test_libvgcode_color_range.cpp
    # The reduced toolpath set's end bands, from libvgcode's layer table.
    test_libvgcode_layers.cpp
    # The vertex that stands for a role when the solid model takes the toolpaths' colours.
    test_libvgcode_sampling.cpp
    test_device_progress.cpp
    test_ams_item.cpp
    test_device_manager_integration.cpp
    test_send_to_printer.cpp
    test_print_job.cpp
    test_device_answers.cpp
    bambu_reports.hpp
    moonraker_agent_access.hpp
    test_bbl_printer_transport.cpp
    test_bbl_printer_file_session.cpp
    test_printer_file_system.cpp
    test_stored_print_workflow.cpp
    test_web_media_controller.cpp
    test_media_ctrl3.cpp
    test_part_plate.cpp
    test_scene_raycaster.cpp
    test_scene_benchmark.cpp
    test_preview_frame_rate_monitor.cpp
    test_job_worker.cpp
    test_lazy.cpp
    test_labeled_static_box.cpp
    test_mcp_activity_log.cpp
    test_mcp_config.cpp
    test_mcp_core.cpp
    test_operations.cpp
    test_mcp_protocol.cpp
    test_mcp_recording.cpp
    test_mcp_scene.cpp
    test_mcp_tools.cpp
    test_mcp_ui.cpp
    test_mcp_web.cpp
    test_mcp_results.cpp
    test_prebuild_queue.cpp
    test_staged_build.cpp
    test_network_versions.cpp
    test_opcp_errors.cpp
    test_error_lookup.cpp
    test_orca_cloud_agent.cpp
    test_orca_cloud_signaling.cpp
    test_cloud_printer_connection.cpp
    test_action_source.cpp
    test_command_catalog.cpp
    test_option_state_registry.cpp
    test_calibration_registry.cpp
    test_plugin_host_api.cpp
    # Exercise seam enums and predicates through the embedded Python host API.
    test_precise_seam_plugin.cpp
    test_plugin_capability_config.cpp
    test_plugin_config.cpp
    test_plugin_capabilities_in_use.cpp
    test_plugin_status.cpp
    test_orca_mqtt_connection.cpp
    test_printer_agent.cpp
    test_printer_sequence_ids.cpp
    test_orca_printer_agent.cpp
    test_qidi_printer_agent.cpp
    test_plugin_install.cpp
    test_plugin_update.cpp
    test_plugin_lifecycle.cpp
    test_plugin_wheel_install.cpp
    test_plugin_resource_texture.cpp
    test_plugin_printer_asset.cpp
    test_plugin_printer_agent.cpp
    test_post_processor.cpp
    test_printhost.cpp
    test_slicing_pipeline_bindings.cpp
    test_slicing_pipeline_config.cpp
    test_plugin_sort.cpp
    test_plugin_cloud_metadata.cpp
    test_plugin_audit.cpp
    test_python_script_runner.cpp
    test_plugin_operations.cpp
    test_plugin_json_depth.cpp
    test_plugin_permission_validation.cpp
    test_shortcuts.cpp
    test_speed_dial_dismiss.cpp
    test_speed_dial_position.cpp
    test_texture_color_palette.cpp
    test_texture_island_view.cpp
    test_timelapse_codecs.cpp
    test_toolbar_layout.cpp
    test_file_url.cpp
    test_small_area_infill_flow_compensation.cpp
    test_hint_notification.cpp
    test_gcode_viewer.cpp
    test_imgui_wrapper.cpp
    test_user_manager.cpp
    test_sequential_clearance.cpp
    test_object_list.cpp
    test_geometry_import.cpp
    test_multi_nozzle_sync.cpp
    test_wipe_tower_dialog.cpp
    test_connection_lines.cpp
    test_lane_feeds_model.cpp
    ../fff_print/test_helpers.cpp
    )

if (SLIC3R_CAD)
    target_sources(${_TEST_NAME}_tests PRIVATE test_design_sketch_tool.cpp)
    # The Design tab's commands.
    target_sources(${_TEST_NAME}_tests PRIVATE test_mcp_cad.cpp)
endif ()

if (MSVC)
    target_link_libraries(${_TEST_NAME}_tests Setupapi.lib)
endif ()

target_link_libraries(${_TEST_NAME}_tests test_common libslic3r_gui libslic3r pybind11::embed Catch2::Catch2WithMain)
if (SLIC3R_PCH AND NOT SLIC3R_SYNTAXONLY)
    add_precompiled_header(${_TEST_NAME}_tests ${CMAKE_SOURCE_DIR}/src/slic3r/pchheader.hpp FORCEINCLUDE)
endif ()

set_property(TARGET ${_TEST_NAME}_tests PROPERTY FOLDER "tests")

orcaslicer_copy_test_dlls(${_TEST_NAME}_tests)

if (WIN32)
    add_custom_command(TARGET ${_TEST_NAME}_tests POST_BUILD
        COMMAND ${CMAKE_COMMAND} "-DSOURCE=${CMAKE_PREFIX_PATH}/libpython"
            "-DDESTINATION=$<TARGET_FILE_DIR:${_TEST_NAME}_tests>/python"
            "-DSTAMP=${CMAKE_CURRENT_BINARY_DIR}/python_runtime_$<CONFIG>.stamp"
            -P "${CMAKE_SOURCE_DIR}/cmake/modules/StagePythonRuntime.cmake"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_PREFIX_PATH}/libpython/python${_bundled_python_abi}.dll"
            "${CMAKE_PREFIX_PATH}/libpython/vcruntime140.dll"
            "${CMAKE_PREFIX_PATH}/libpython/vcruntime140_1.dll"
            "$<TARGET_FILE_DIR:${_TEST_NAME}_tests>"
        COMMENT "Copying Python runtime for slic3rutils plugin host API tests"
        VERBATIM
    )
elseif (NOT FLATPAK)
    # The CI unit-test runner only receives the build/tests tree, so both the
    # interpreter and the libpython the test binary links have to travel next to
    # the executable; find_bundled_python_home() picks the copy up from there.
    if (APPLE)
        target_link_options(${_TEST_NAME}_tests PRIVATE
            "LINKER:-rpath,@executable_path/python/lib")
    else ()
        set_property(TARGET ${_TEST_NAME}_tests APPEND PROPERTY BUILD_RPATH "$ORIGIN/python/lib")
    endif ()

    add_custom_command(TARGET ${_TEST_NAME}_tests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E rm -rf
            "$<TARGET_FILE_DIR:${_TEST_NAME}_tests>/python"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_PREFIX_PATH}/libpython"
            "$<TARGET_FILE_DIR:${_TEST_NAME}_tests>/python"
        COMMENT "Copying Python runtime for the plugin host API tests"
        VERBATIM
    )
elseif (FLATPAK)
    # Same <testdir>/python home as WIN32/APPLE; symlink since /app/libpython
    # already ships in the flatpak (the test exe links libpython3.12.so from it).
    add_custom_command(TARGET ${_TEST_NAME}_tests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E rm -rf
            "$<TARGET_FILE_DIR:${_TEST_NAME}_tests>/python"
        COMMAND ${CMAKE_COMMAND} -E create_symlink
            "${CMAKE_PREFIX_PATH}/libpython"
            "$<TARGET_FILE_DIR:${_TEST_NAME}_tests>/python"
        COMMENT "Linking Python runtime for flatpak plugin host API tests"
        VERBATIM
    )
endif()

# scripts/run_unit_tests.sh installs the tests' numpy into that runtime with this uv,
# staged where the app build tree keeps it (<exe dir>/tools/uv, see src/CMakeLists.txt).
if (ORCA_BUNDLED_UV_EXECUTABLE)
    add_custom_command(TARGET ${_TEST_NAME}_tests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${_TEST_NAME}_tests>/tools/uv"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${ORCA_BUNDLED_UV_EXECUTABLE}"
            "$<TARGET_FILE_DIR:${_TEST_NAME}_tests>/tools/uv/${ORCA_BUNDLED_UV_FILENAME}"
        COMMENT "Copying uv for the plugin host API tests"
        VERBATIM
    )
endif()

orcaslicer_discover_tests(${_TEST_NAME}_tests)

# Native curve interaction tests also belong to the normal build and CI test artifact.
add_subdirectory(curve_editor_gui)
