# Milkdrop2 Renewed -- standalone Windows music visualizer
#
# Builds vis_milk2 (the original 2013 Nullsoft engine) plus the standalone/ host
# into a single x86 executable.  32-bit is required: ns-eel2's JIT is hand-
# assembled x86 machine code (ns-eel2/asm-nseel-x86-msvc.c) with no x64 backend.

cmake_minimum_required(VERSION 3.20)
project(milkdrop2 LANGUAGES C CXX)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR
        "milkdrop2 must be configured for 32-bit x86 (ns-eel2 has no x64 JIT).\n"
        "Configure with:  cmake -S . -B build -A Win32")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ---------------------------------------------------------------------------
# Sources
# ---------------------------------------------------------------------------

set(MILK_ENGINE_SOURCES
    vis_milk2/config.cpp
    vis_milk2/config2.cpp
    vis_milk2/desktop_mode.cpp
    vis_milk2/dxcontext.cpp
    vis_milk2/fft.cpp
    vis_milk2/menu.cpp
    vis_milk2/milkdropfs.cpp
    vis_milk2/plugin.cpp
    vis_milk2/pluginshell.cpp
    vis_milk2/state.cpp
    vis_milk2/support.cpp
    vis_milk2/texmgr.cpp
    vis_milk2/textmgr.cpp
    vis_milk2/utility.cpp
    vis_milk2/vis.cpp
)

# nseel-cfunc.c #includes asm-nseel-x86-msvc.c, so that file is not listed.
set(MILK_EEL_SOURCES
    ns-eel2/nseel-caltab.c
    ns-eel2/nseel-cfunc.c
    ns-eel2/nseel-compiler.c
    ns-eel2/nseel-eval.c
    ns-eel2/nseel-lextab.c
    ns-eel2/nseel-ram.c
    ns-eel2/nseel-yylex.c
)

set(MILK_HOST_SOURCES
    standalone/compat/wasabi_shim.cpp
    standalone/compat/d3dx9_math_impl.cpp
    standalone/compat/d3dx9_tex_impl.cpp
    standalone/compat/d3dx9_font_impl.cpp
    standalone/compat/d3dx9_ctab_impl.cpp
    standalone/compat/d3dx9_compile_impl.cpp
    standalone/compat/image_dds_tga.cpp
    standalone/compat/vms_desktop_stub.cpp
    standalone/audio_wasapi.cpp
    standalone/host_bridge.cpp
    standalone/soak.cpp
    standalone/preset_scan.cpp
    standalone/preset_index.cpp
    standalone/preset_library.cpp
    standalone/beat_tracker.cpp
    standalone/beat_selftest.cpp
    standalone/preset_browser.cpp
    standalone/library_selftest.cpp
    standalone/winamp_shim.cpp
    standalone/main.cpp
)

add_executable(milkdrop2 WIN32
    ${MILK_ENGINE_SOURCES}
    ${MILK_EEL_SOURCES}
    ${MILK_HOST_SOURCES}
    vis_milk2/plugin.rc
)

target_include_directories(milkdrop2 PRIVATE
    standalone/compat      # our minimal d3dx9.h et al, ahead of anything else
    vis_milk2
    Wasabi                 # nu/Vector.h still wants bfc/platform/types.h
    .
)

target_compile_definitions(milkdrop2 PRIVATE
    WIN32
    _WINDOWS
    USE_VIS_HDR_HWND
    STRSAFE_NO_DEPRECATE
    NSEEL_REENTRANT_EXECUTION
    _CRT_SECURE_NO_WARNINGS
    _CRT_NON_CONFORMING_SWPRINTFS
)

target_link_libraries(milkdrop2 PRIVATE
    d3d9
    shlwapi
    winmm
    avrt
    ole32
    oleaut32
    comctl32
    gdi32
    user32
    advapi32
    shell32
    version
)

if(MSVC)
    target_compile_options(milkdrop2 PRIVATE
        # The engine takes the address of temporaries in a few places, e.g.
        # &D3DXVECTOR4(...) in milkdropfs.cpp.  That is an MSVC extension, so the
        # conforming-mode switch has to stay off.
        /permissive
        # VS2005-era code: loop variables are used after their for statement in
        # dxcontext.cpp, textmgr.cpp and plugin.cpp.
        /Zc:forScope-
        /wd4238   # nonstandard extension: class rvalue used as lvalue
        /wd4996   # deprecated CRT calls
        /wd4244 /wd4267 /wd4305 /wd4018 /wd4805 /wd4700
    )
    # ns-eel2 JITs into PAGE_EXECUTE_READWRITE pages and calls them through
    # function pointers, which Control Flow Guard would reject at runtime.
    target_compile_options(milkdrop2 PRIVATE /guard:cf-)
    target_link_options(milkdrop2 PRIVATE /GUARD:NO)

    # DPI awareness, visual styles, and long-path support.  Long paths matter:
    # preset names can be long enough to push the full path past 260 chars.
    target_link_options(milkdrop2 PRIVATE
        "/MANIFEST:EMBED"
        "/MANIFESTINPUT:${CMAKE_CURRENT_SOURCE_DIR}/standalone/milkdrop2.manifest")
endif()

# ---------------------------------------------------------------------------
# Runnable layout
# ---------------------------------------------------------------------------
# dist/ holds the exe next to Milkdrop2/{data,presets,textures}, which is the
# directory shape the engine expects (it appends "Milkdrop2\" to the directory
# containing the executable).  Presets and textures are the user's own, so those
# two folders are only created, never filled.
set(MILK_DIST ${CMAKE_CURRENT_SOURCE_DIR}/dist)
add_custom_command(TARGET milkdrop2 POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory
            ${MILK_DIST}/Milkdrop2/data
            ${MILK_DIST}/Milkdrop2/presets
            ${MILK_DIST}/Milkdrop2/textures
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:milkdrop2> ${MILK_DIST}/
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_CURRENT_SOURCE_DIR}/assets/data ${MILK_DIST}/Milkdrop2/data
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_CURRENT_SOURCE_DIR}/LICENSE.txt ${MILK_DIST}/
    COMMENT "Staging a runnable copy into dist/")
