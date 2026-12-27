# Sparkle ships as a prebuilt framework in the deps prefix, under
# <prefix>/Library/Frameworks. The executable, the GUI library and the tests all
# need to find it, so the lookup lives here once.

# Sets ORCA_SPARKLE_FRAMEWORK_DIRS (every candidate directory, for find_library and
# -F flags) and ORCA_SPARKLE_FRAMEWORK (the framework, or empty) in the caller's scope.
function(orca_find_sparkle_framework)
    set(_dirs "")
    foreach (_prefix IN LISTS CMAKE_PREFIX_PATH)
        list(APPEND _dirs "${_prefix}/Library/Frameworks")
    endforeach ()
    set(_framework "")
    foreach (_dir IN LISTS _dirs)
        if (EXISTS "${_dir}/Sparkle.framework")
            set(_framework "${_dir}/Sparkle.framework")
            break()
        endif ()
    endforeach ()
    set(ORCA_SPARKLE_FRAMEWORK_DIRS "${_dirs}" PARENT_SCOPE)
    set(ORCA_SPARKLE_FRAMEWORK "${_framework}" PARENT_SCOPE)
endfunction()
