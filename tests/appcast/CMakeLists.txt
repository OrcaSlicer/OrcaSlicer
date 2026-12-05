# The appcast generator writes the one file Sparkle reads, and a release whose
# feed is wrong is a release nobody is offered. macOS only: the script mounts its
# images with hdiutil and reads plists with plutil.

add_test(NAME appcast_contract
         COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/test_sparkle_appcast.sh")

set_tests_properties(appcast_contract PROPERTIES
    LABELS            "Appcast"
    SKIP_RETURN_CODE  77
    TIMEOUT           900)
