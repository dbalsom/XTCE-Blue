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
    FloppyDrop.cpp
    FloppyDrop.h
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

# Embed the GUI artwork so it also works outside the source tree.
function(png_array png symbol output)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${png}")
    file(READ "${png}" hex HEX)
    string(REGEX REPLACE "(..)" "0x\\1,\n" bytes "${hex}")
    set(${output} "static constexpr unsigned char ${symbol}[] = {\n${bytes}};\n" PARENT_SCOPE)
endfunction()

png_array("${PROJECT_SOURCE_DIR}/resources/XTCE-Blue_logo_400.png" xtce_logo_png about_logo)
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/AboutLogo.inc" CONTENT "${about_logo}")

set(floppy_art "")
foreach(icon IN ITEMS 5_25_dd 5_25_hd 3_5_dd 3_5_hd)
    png_array("${PROJECT_SOURCE_DIR}/images/floppy/${icon}_floppy.png" "floppy_${icon}" data)
    string(APPEND floppy_art "${data}")
endforeach()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/FloppyArt.inc" CONTENT "${floppy_art}")
target_include_directories(${EXECUTABLE_NAME} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
