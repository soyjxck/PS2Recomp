# ps2_launcher: a recompiled game as a player gets it (include/ps2x_launcher.h,
# Readme.md): the setup that installs it from the player's own disc, the
# launcher it opens on, and the program around the runtime. A game's own
# main() describes the game and calls ps2x::launcher::run.
#
# A game takes it with
#   set(PS2X_BUILD_LAUNCHER ON CACHE BOOL "" FORCE)   # before add_subdirectory(PS2Recomp)
#   target_link_libraries(<game> PRIVATE ps2_runtime ps2_launcher)
#   set_property(SOURCE <its main.cpp> APPEND PROPERTY INCLUDE_DIRECTORIES "${PS2X_LAUNCHER_INCLUDE_DIR}")
# and compiles the runtime's src/main.cpp with PS2X_RUNTIME_MAIN=<a name>, the
# function its description hands over.
#
# The header's directory is given to the one source that includes it, and is
# not a usage requirement of the library: that would put it on the command
# line of every unit of the game, tens of thousands of them, and rebuild them
# all.
set(PS2X_LAUNCHER_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/include" CACHE INTERNAL
    "Where ps2x_launcher.h is, for the source of a game that includes it")

add_library(ps2_launcher STATIC
    src/app.cpp
    src/art/movie_frame.cpp
    src/install/install.cpp
    src/install/iso.cpp
    src/install/sha1.cpp
    src/install/variant.cpp
    src/install/vcdiff.cpp
    src/saves/cli.cpp
    src/saves/lzari.cpp
    src/saves/saves.cpp
    src/ui/pick_posix.cpp
    src/ui/pick_win.cpp
)
target_compile_features(ps2_launcher PRIVATE cxx_std_20)
target_include_directories(ps2_launcher PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(ps2_launcher PUBLIC ps2_runtime)
# The decoder of patches reads xdelta3's compressed sections with XZ Embedded,
# which the runtime compiles (its third_party/xz-embedded). vcdiff.cpp takes its
# xz.h in by its place in the tree, with no include directory: that folder has a
# file named VERSION, which a file system that ignores case (macOS's) gives the
# standard library's own #include <version>.
# A frame of a movie for the picture behind the windows (src/art), with the
# runtime's movie decoder where the build has it.
target_compile_definitions(ps2_launcher PRIVATE PS2X_HAS_FFMPEG=$<BOOL:${PS2X_ENABLE_FFMPEG}>)
target_link_libraries(ps2_launcher PRIVATE ffmpeg)

# The two windows are drawn with the libraries of the runtime's debug windows.
# Without them the program installs from the command line and starts the game
# at once.
if(PS2X_ENABLE_DEBUG_UI AND TARGET rlImGui)
    target_sources(ps2_launcher PRIVATE
        src/ui/achievements_panel.cpp
        src/ui/frontend.cpp
        src/ui/language.cpp
        src/ui/launcher.cpp
        src/ui/look.cpp
        src/ui/setup.cpp
        src/ui/window.cpp
    )
    target_link_libraries(ps2_launcher PRIVATE rlImGui imgui)

    # The typeface, Inter 4.1 (SIL Open Font License 1.1, fonts/inter), as
    # arrays in gen/launcher_fonts.h.
    set(PS2X_LAUNCHER_FONTS "/* Generated from ps2xLauncher/fonts/inter by its CMakeLists.txt. */\n")
    foreach(FONT Inter-Regular Inter-Medium Inter-SemiBold InterDisplay-Bold)
        set(TTF "${CMAKE_CURRENT_SOURCE_DIR}/fonts/inter/${FONT}.ttf")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${TTF}")
        file(READ "${TTF}" HEX_BYTES HEX)
        string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," BYTES "${HEX_BYTES}")
        string(MAKE_C_IDENTIFIER "${FONT}" NAME)
        string(APPEND PS2X_LAUNCHER_FONTS "static const unsigned char kFont_${NAME}[] = {${BYTES}};\n")
    endforeach()
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/gen/launcher_fonts.h" CONTENT "${PS2X_LAUNCHER_FONTS}" @ONLY)
    target_include_directories(ps2_launcher PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/gen")
else()
    target_sources(ps2_launcher PRIVATE src/ui/no_windows.cpp)
endif()

# Updates from the port's GitHub releases (src/update), where they are there
# to build.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/update/update.cpp")
    target_sources(ps2_launcher PRIVATE
        src/update/inflate.cpp
        src/update/sha256.cpp
        src/update/update.cpp
        src/update/zip.cpp
    )
    target_compile_definitions(ps2_launcher PRIVATE PS2X_LAUNCHER_UPDATES=1)
    if(WIN32)
        target_link_libraries(ps2_launcher PRIVATE winhttp)
    endif()
endif()

if(WIN32)
    target_link_libraries(ps2_launcher PRIVATE ole32 shell32 uuid) # the file pickers
endif()
if(MSVC)
    # getenv and fopen as the rest of the code base uses them.
    target_compile_definitions(ps2_launcher PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
