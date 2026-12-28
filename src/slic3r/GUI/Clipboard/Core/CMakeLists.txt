# The GUI and headless tests share the same protocol implementation.
add_library(orca_clipboard_core STATIC
    ClipboardProtocol.cpp
    ClipboardProtocol.hpp
    ClipboardSession.hpp
    ClipboardTransfer.cpp
    ClipboardTransfer.hpp
    SelectionClipboard.hpp
    SelectionClipboardApply.cpp
    SelectionClipboardApply.hpp
    SelectionClipboardCodec.cpp
    SelectionClipboardCodec.hpp
    SelectionClipboardFilaments.cpp
    SelectionClipboardFilaments.hpp
)
target_link_libraries(orca_clipboard_core PUBLIC libslic3r PRIVATE boost_headeronly nlohmann_json)
target_include_directories(orca_clipboard_core PRIVATE ${CMAKE_SOURCE_DIR}/src)
