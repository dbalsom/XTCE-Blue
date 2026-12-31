target_sources(${EXECUTABLE_NAME} PRIVATE
    CpuStatusWindow.cpp
    CpuStatusWindow.h
    CycleLogWindow.cpp
    CycleLogWindow.h
    DebuggerManager.cpp
    DebuggerManager.h
    DebuggerWindow.h
    DisassemblyWindow.cpp
    DisassemblyWindow.h
    DisplayDebugWindow.cpp
    DisplayDebugWindow.h
    DmacStatusWindow.cpp
    DmacStatusWindow.h
    imgui_memory_editor.h
    InstructionHistoryWindow.cpp
    InstructionHistoryWindow.h
    MemoryViewerWindow.cpp
    MemoryViewerWindow.h
    PicStatusWindow.cpp
    PicStatusWindow.h
    StackViewerWindow.cpp
    StackViewerWindow.h
    VideoCardStatusWindow.cpp
    VideoCardStatusWindow.h
)

# Embed the About logo so the executable can run without the source tree.
set(about_logo "${PROJECT_SOURCE_DIR}/resources/XTCE-Blue_logo_400.png")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${about_logo}")
file(READ "${about_logo}" logo_hex HEX)
string(REGEX REPLACE "(..)" "0x\\1,\n" logo_bytes "${logo_hex}")
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/AboutLogo.inc"
    CONTENT "static constexpr unsigned char xtce_logo_png[] = {\n${logo_bytes}};\n")
target_include_directories(${EXECUTABLE_NAME} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
