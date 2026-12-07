cmake_minimum_required(VERSION 3.20)

project(PS2Runtime VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(PS2X_ENABLE_RUNNER_UNITY_BUILD "Build ps2EntryRunner with CMake unity build" ON)
set(PS2X_RUNNER_UNITY_BUILD_BATCH_SIZE 32 CACHE STRING "Unity build batch size for ps2EntryRunner")
option(PS2X_ENABLE_RUNNER_PCH "Precompile the heavy runtime headers for ps2EntryRunner" ON)
option(PS2X_ENABLE_SCCACHE "Use sccache as compiler launcher when available" ON)

option(PS2X_ENABLE_RUNTIME_LOGS "Enable PS2 runtime logs" ON)
option(PS2X_ENABLE_AGRESSIVE_LOGS "Enable very verbose/agressive PS2 runtime logs" ON)
option(PS2X_ENABLE_IOP_RPC_TRACE "Log unhandled IOP/SIF RPC trace suggestions" ON)
option(PS2X_STRICT_RETURN_DIAGNOSTICS "Route generated JR $ra returns through runtime branch diagnostics" OFF)
option(PS2X_SHOW_WINDOWS_CONSOLE "Show a console window for ps2EntryRunner on Windows release builds" ON)
option(PS2X_ENABLE_DEBUG_UI "Build the desktop runtime debug UI" ON)

if(PS2X_ENABLE_SCCACHE)
    find_program(PS2X_SCCACHE_PROGRAM sccache)

    if(PS2X_SCCACHE_PROGRAM)
        if(CMAKE_C_COMPILER)
            set(CMAKE_C_COMPILER_LAUNCHER "${PS2X_SCCACHE_PROGRAM}")
        endif()

        set(CMAKE_CXX_COMPILER_LAUNCHER "${PS2X_SCCACHE_PROGRAM}")
        message(STATUS "Using sccache: ${PS2X_SCCACHE_PROGRAM}")
    else()
        message(STATUS "sccache not found; continuing without compiler launcher")
    endif()
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/ReleaseMode.cmake")

set(PS2X_IS_VITA OFF)

if((CMAKE_C_COMPILER MATCHES "arm-vita-eabi") OR
    (CMAKE_CXX_COMPILER MATCHES "arm-vita-eabi"))
    set(PS2X_IS_VITA ON)
endif()

set(PS2X_IS_ANDROID OFF)

if(ANDROID)
    set(PS2X_IS_ANDROID ON)
endif()

option(PS2X_VITA_CREATE_PACKAGE "Create Vita eboot/vpk targets" ON)
set(PS2X_VITA_APP_NAME "PS2 Retro X" CACHE STRING "Display name for the Vita bubble")
set(PS2X_VITA_TITLEID "RANJ00001" CACHE STRING "9-character Vita title id")
set(PS2X_VITA_VERSION "01.00" CACHE STRING "Vita app version")
set(PS2X_DEFAULT_BOOT_ELF "" CACHE STRING "Guest ELF path passed directly to main() when argv is unavailable")

if(PS2X_IS_VITA)
    if(NOT DEFINED ENV{VITASDK})
        message(FATAL_ERROR "VITASDK is not defined. Configure inside the VitaSDK environment or pass the Vita toolchain file.")
    endif()

    set(PS2X_VITASDK "$ENV{VITASDK}")

    if(NOT EXISTS "${PS2X_VITASDK}/share/vita.cmake")
        message(FATAL_ERROR "Could not find vita.cmake under ${PS2X_VITASDK}/share.")
    endif()

    include("${PS2X_VITASDK}/share/vita.cmake" REQUIRED)
else()
    include(FetchContent)
    set(FETCHCONTENT_QUIET FALSE)
    set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(BUILD_GAMES OFF CACHE BOOL "" FORCE)

    if(PS2X_IS_ANDROID)
        set(PLATFORM "Android" CACHE STRING "" FORCE)
    endif()

    FetchContent_Declare(
        raylib
        GIT_REPOSITORY "https://github.com/raysan5/raylib.git"
        GIT_TAG "5.5" # we will migrate to 4.2.0 later, trust me it will be better
        GIT_PROGRESS TRUE
    )
    FetchContent_MakeAvailable(raylib)

    # Vulkan beside OpenGL (display.api, ps2_video.h), where the window it
    # presents into can be made: Windows so far. Its headers and volk, which
    # loads its functions when the program runs, are fetched as sources: a
    # build needs no Vulkan SDK, and the program starts where there is no
    # Vulkan.
    if(WIN32)
        option(PS2X_ENABLE_VULKAN "Vulkan as a graphics API of the runtime (display.api = vulkan)" ON)
    else()
        set(PS2X_ENABLE_VULKAN OFF)
    endif()
    if(PS2X_ENABLE_VULKAN)
        FetchContent_Declare(
            vulkan_headers
            GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git
            GIT_TAG "vulkan-sdk-1.4.341.0"
            GIT_SHALLOW TRUE
        )
        FetchContent_GetProperties(vulkan_headers)
        if(NOT vulkan_headers_POPULATED)
            FetchContent_Populate(vulkan_headers)
        endif()
        FetchContent_Declare(
            volk
            GIT_REPOSITORY https://github.com/zeux/volk.git
            GIT_TAG "vulkan-sdk-1.4.341.0"
            GIT_SHALLOW TRUE
        )
        FetchContent_GetProperties(volk)
        if(NOT volk_POPULATED)
            FetchContent_Populate(volk)
        endif()
        set(PS2X_VULKAN_INCLUDE_DIRS "${vulkan_headers_SOURCE_DIR}/include" "${volk_SOURCE_DIR}")
        set(PS2X_VOLK_SOURCE "${volk_SOURCE_DIR}/volk.c")
    endif()

    if(PS2X_ENABLE_DEBUG_UI AND NOT PS2X_IS_ANDROID)
        FetchContent_Declare(
            imgui
            GIT_REPOSITORY https://github.com/ocornut/imgui.git
            GIT_TAG "v1.92.7-docking"
            GIT_SHALLOW TRUE
        )
        FetchContent_GetProperties(imgui)

        if(NOT imgui_POPULATED)
            FetchContent_Populate(imgui)
        endif()

        set(PS2X_IMGUI_SOURCE_DIR "${imgui_SOURCE_DIR}")

        add_library(imgui STATIC
            "${PS2X_IMGUI_SOURCE_DIR}/imgui.cpp"
            "${PS2X_IMGUI_SOURCE_DIR}/imgui_draw.cpp"
            "${PS2X_IMGUI_SOURCE_DIR}/imgui_tables.cpp"
            "${PS2X_IMGUI_SOURCE_DIR}/imgui_widgets.cpp"
            "${PS2X_IMGUI_SOURCE_DIR}/imgui_demo.cpp"
        )
        target_include_directories(imgui PUBLIC "${PS2X_IMGUI_SOURCE_DIR}")

        FetchContent_Declare(
            rlImGui
            GIT_REPOSITORY https://github.com/raylib-extras/rlImGui.git
            GIT_TAG "Raylib_5_5"
            GIT_SHALLOW TRUE
        )
        FetchContent_GetProperties(rlImGui)

        if(NOT rlimgui_POPULATED)
            FetchContent_Populate(rlImGui)
        endif()

        set(PS2X_RLIMGUI_SOURCE_DIR "${rlimgui_SOURCE_DIR}")

        add_library(rlImGui STATIC
            "${PS2X_RLIMGUI_SOURCE_DIR}/rlImGui.cpp"
        )
        target_include_directories(rlImGui PUBLIC "${PS2X_RLIMGUI_SOURCE_DIR}")
        target_link_libraries(rlImGui PUBLIC raylib imgui)

        # Dear ImGui drawn by whichever API shows the game (ps2_video.h):
        # its own renderers for Direct3D 12 and Vulkan beside rlImGui's.
        # Whatever links rlImGui gets it.
        add_library(ps2_video_ui STATIC
            "${CMAKE_CURRENT_SOURCE_DIR}/src/lib/video/ps2_video_ui.cpp"
        )
        if(WIN32)
            target_sources(ps2_video_ui PRIVATE "${PS2X_IMGUI_SOURCE_DIR}/backends/imgui_impl_dx12.cpp")
        endif()
        if(PS2X_ENABLE_VULKAN)
            target_sources(ps2_video_ui PRIVATE "${PS2X_IMGUI_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp")
            target_include_directories(ps2_video_ui PRIVATE ${PS2X_VULKAN_INCLUDE_DIRS})
            # volk has the functions: Dear ImGui's renderer is given them.
            target_compile_definitions(ps2_video_ui PRIVATE PS2X_VIDEO_VULKAN=1 IMGUI_IMPL_VULKAN_NO_PROTOTYPES)
        endif()
        target_include_directories(ps2_video_ui PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/include"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/lib/video"
        )
        target_compile_features(ps2_video_ui PRIVATE cxx_std_20)
        target_link_libraries(ps2_video_ui PUBLIC raylib imgui)
        target_link_libraries(rlImGui INTERFACE ps2_video_ui)
    endif()
endif()

add_library(ps2_host_backend INTERFACE)

set(PS2X_DEFAULT_BOOT_ELF_DEFINE "")

if(PS2X_DEFAULT_BOOT_ELF)
    set(PS2X_DEFAULT_BOOT_ELF_DEFINE "${PS2X_DEFAULT_BOOT_ELF}")
    string(REPLACE "\\" "\\\\" PS2X_DEFAULT_BOOT_ELF_DEFINE "${PS2X_DEFAULT_BOOT_ELF_DEFINE}")
    string(REPLACE "\"" "\\\"" PS2X_DEFAULT_BOOT_ELF_DEFINE "${PS2X_DEFAULT_BOOT_ELF_DEFINE}")
endif()

if(PS2X_IS_VITA)
    set(PS2X_VITA_PREFIX "${PS2X_VITASDK}/arm-vita-eabi")
    set(PS2X_VITA_EXTRA_INCLUDE_DIRS "" CACHE STRING "Extra include directories for Vita host dependencies")
    set(PS2X_VITA_LIBRARY_DIR "${PS2X_VITA_PREFIX}/lib")
    set(PS2X_VITA_REQUIRED_LIBRARY_NAMES
        raylib
        SDL2
        OpenSLES
        taihen_stub
        SceAppMgr_stub
        SceCtrl_stub
        SceGxm_stub
        SceCommonDialog_stub
        SceLibKernel_stub
        SceAudio_stub
        SceTouch_stub
        SceHid_stub
        SceMotion_stub
        SceSysmodule_stub
        SceIofilemgr_stub
        SceNetCtl_stub
        SceNet_stub
        SceDisplay_stub
        SceAppUtil_stub
        SceAudioIn_stub
        ScePower_stub
        SceProcessmgr_stub
        SceIme_stub
        libIMGEGL_stub_weak
        libgpu_es4_ext_stub_weak
        libGLESv2_stub_weak
        libGL_stub_weak
        libGLESv1_CM_stub_weak
    )

    set(PS2X_VITA_INCLUDE_DIRS
        "${PS2X_VITA_PREFIX}/include"
    )

    foreach(PS2X_VITA_OPTIONAL_INCLUDE_DIR IN ITEMS
        "${PS2X_VITA_PREFIX}/include/raylib"
        "${PS2X_VITA_PREFIX}/include/SDL2")
        if(EXISTS "${PS2X_VITA_OPTIONAL_INCLUDE_DIR}")
            list(APPEND PS2X_VITA_INCLUDE_DIRS "${PS2X_VITA_OPTIONAL_INCLUDE_DIR}")
        endif()
    endforeach()

    if(PS2X_VITA_EXTRA_INCLUDE_DIRS)
        list(APPEND PS2X_VITA_INCLUDE_DIRS ${PS2X_VITA_EXTRA_INCLUDE_DIRS})
    endif()

    if(NOT EXISTS "${PS2X_VITA_PREFIX}/include/SDL2/SDL.h")
        message(FATAL_ERROR
            "Missing SDL2 headers under ${PS2X_VITA_PREFIX}/include/SDL2. "
            "Quenom/raylib-5.5-vita requires SDL2 with PVR support installed into VitaSDK.")
    endif()

    if(NOT EXISTS "${PS2X_VITA_LIBRARY_DIR}")
        message(FATAL_ERROR "Missing Vita library directory: ${PS2X_VITA_LIBRARY_DIR}")
    endif()

    function(ps2x_find_vita_library out_var library_name)
        string(MAKE_C_IDENTIFIER "${library_name}" library_id)
        set(cache_var "PS2X_VITA_LIB_${library_id}")

        find_library(${cache_var}
            NAMES "${library_name}" "${library_name}.a" "lib${library_name}.a"
            PATHS "${PS2X_VITA_LIBRARY_DIR}"
            NO_DEFAULT_PATH
        )

        if(NOT ${cache_var})
            message(FATAL_ERROR
                "Could not find Vita library '${library_name}' under ${PS2X_VITA_LIBRARY_DIR}. "
                "Install Quenom/raylib-5.5-vita and its SDL2/PVR dependencies into VitaSDK first.")
        endif()

        set(${out_var} "${${cache_var}}" PARENT_SCOPE)
    endfunction()

    set(PS2X_VITA_RESOLVED_LIBRARIES "")

    foreach(PS2X_VITA_LIBRARY_NAME IN LISTS PS2X_VITA_REQUIRED_LIBRARY_NAMES)
        ps2x_find_vita_library(PS2X_VITA_LIBRARY_PATH "${PS2X_VITA_LIBRARY_NAME}")
        list(APPEND PS2X_VITA_RESOLVED_LIBRARIES "${PS2X_VITA_LIBRARY_PATH}")
    endforeach()

    target_compile_definitions(ps2_host_backend INTERFACE PLATFORM_VITA)
    target_include_directories(ps2_host_backend INTERFACE ${PS2X_VITA_INCLUDE_DIRS})
    target_link_libraries(ps2_host_backend INTERFACE
        ${PS2X_VITA_RESOLVED_LIBRARIES}
        m
        c
        pthread
    )
else()
    target_link_libraries(ps2_host_backend INTERFACE raylib)

    if(PS2X_IS_ANDROID)
        target_link_libraries(ps2_host_backend INTERFACE log android)
    endif()
endif()

if(PS2X_IS_ANDROID)
    set(PS2X_ENABLE_FFMPEG_DEFAULT OFF)
else()
    set(PS2X_ENABLE_FFMPEG_DEFAULT ON)
endif()

option(PS2X_ENABLE_FFMPEG "Enable FFmpeg-backed MPEG video decoding" ${PS2X_ENABLE_FFMPEG_DEFAULT})

if(NOT PS2X_ENABLE_FFMPEG)
    message(STATUS "FFmpeg disabled; MPEG video decode falls back to stub frames")
    add_library(ffmpeg INTERFACE)
elseif(WIN32)
    include(ExternalProject)

    set(FFMPEG_PREBUILT_TAG "n7.1-241205")
    set(FFMPEG_PREBUILT_URL
        "https://github.com/System233/ffmpeg-msvc-prebuilt/releases/download/${FFMPEG_PREBUILT_TAG}/ffmpeg-${FFMPEG_PREBUILT_TAG}-lgpl-amd64-shared.zip")

    set(FFMPEG_PREFIX_DIR "${CMAKE_BINARY_DIR}/ThirdParty/ffmpeg-prefix")
    set(FFMPEG_SOURCE_DIR "${FFMPEG_PREFIX_DIR}/src/ffmpeg_external")
    set(FFMPEG_INCLUDE_DIR "${FFMPEG_SOURCE_DIR}/include")
    set(FFMPEG_LIB_DIR "${FFMPEG_SOURCE_DIR}/bin")
    set(FFMPEG_BIN_DIR "${FFMPEG_SOURCE_DIR}/bin")

    ExternalProject_Add(ffmpeg_external
        URL "${FFMPEG_PREBUILT_URL}"
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        PREFIX "${FFMPEG_PREFIX_DIR}"
        CONFIGURE_COMMAND ""
        BUILD_COMMAND ""
        INSTALL_COMMAND ""
        BUILD_BYPRODUCTS
        "${FFMPEG_LIB_DIR}/avcodec.lib"
        "${FFMPEG_LIB_DIR}/avformat.lib"
        "${FFMPEG_LIB_DIR}/avutil.lib"
        "${FFMPEG_LIB_DIR}/swresample.lib"
        "${FFMPEG_LIB_DIR}/swscale.lib"
    )

    # Link against the import libraries shipped with the Windows DLLs.
    add_library(ffmpeg_avcodec STATIC IMPORTED GLOBAL)
    set_target_properties(ffmpeg_avcodec PROPERTIES
        IMPORTED_LOCATION "${FFMPEG_LIB_DIR}/avcodec.lib"
        INTERFACE_INCLUDE_DIRECTORIES "${FFMPEG_INCLUDE_DIR}"
    )
    add_dependencies(ffmpeg_avcodec ffmpeg_external)

    add_library(ffmpeg_avformat STATIC IMPORTED GLOBAL)
    set_target_properties(ffmpeg_avformat PROPERTIES
        IMPORTED_LOCATION "${FFMPEG_LIB_DIR}/avformat.lib"
        INTERFACE_INCLUDE_DIRECTORIES "${FFMPEG_INCLUDE_DIR}"
    )
    add_dependencies(ffmpeg_avformat ffmpeg_external)

    add_library(ffmpeg_avutil STATIC IMPORTED GLOBAL)
    set_target_properties(ffmpeg_avutil PROPERTIES
        IMPORTED_LOCATION "${FFMPEG_LIB_DIR}/avutil.lib"
        INTERFACE_INCLUDE_DIRECTORIES "${FFMPEG_INCLUDE_DIR}"
    )
    add_dependencies(ffmpeg_avutil ffmpeg_external)

    add_library(ffmpeg_swresample STATIC IMPORTED GLOBAL)
    set_target_properties(ffmpeg_swresample PROPERTIES
        IMPORTED_LOCATION "${FFMPEG_LIB_DIR}/swresample.lib"
        INTERFACE_INCLUDE_DIRECTORIES "${FFMPEG_INCLUDE_DIR}"
    )
    add_dependencies(ffmpeg_swresample ffmpeg_external)

    add_library(ffmpeg_swscale STATIC IMPORTED GLOBAL)
    set_target_properties(ffmpeg_swscale PROPERTIES
        IMPORTED_LOCATION "${FFMPEG_LIB_DIR}/swscale.lib"
        INTERFACE_INCLUDE_DIRECTORIES "${FFMPEG_INCLUDE_DIR}"
    )
    add_dependencies(ffmpeg_swscale ffmpeg_external)

    add_library(ffmpeg INTERFACE)
    target_link_libraries(ffmpeg INTERFACE
        ffmpeg_avcodec
        ffmpeg_avformat
        ffmpeg_avutil
        ffmpeg_swresample
        ffmpeg_swscale
        bcrypt
        secur32
        ws2_32
        user32
        advapi32
        ole32
        shell32
    )

    set(PS2X_FFMPEG_BIN_DIR "${FFMPEG_BIN_DIR}" CACHE INTERNAL "Directory containing FFmpeg runtime DLLs")
    set(PS2X_COPY_FFMPEG_DLLS_SCRIPT
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CopyFfmpegDlls.cmake"
        CACHE INTERNAL
        "Script used to stage FFmpeg runtime DLLs beside executables")
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET GLOBAL
        libavcodec
        libavformat
        libavutil
        libswresample
        libswscale
    )

    add_library(ffmpeg INTERFACE)
    target_link_libraries(ffmpeg INTERFACE PkgConfig::FFMPEG)
endif()

function(ps2x_stage_ffmpeg_runtime_dlls target_name)
    if(NOT WIN32)
        return()
    endif()

    if(NOT PS2X_FFMPEG_BIN_DIR OR NOT PS2X_COPY_FFMPEG_DLLS_SCRIPT)
        return()
    endif()

    if(TARGET ffmpeg_external)
        add_dependencies(${target_name} ffmpeg_external)
    endif()

    add_custom_command(
        TARGET ${target_name} POST_BUILD
        COMMAND "${CMAKE_COMMAND}"
        "-Dsource_dir=${PS2X_FFMPEG_BIN_DIR}"
        "-Ddest_dir=$<TARGET_FILE_DIR:${target_name}>"
        -P "${PS2X_COPY_FFMPEG_DLLS_SCRIPT}"
        VERBATIM
    )
endfunction()

add_library(ps2_runtime STATIC
    src/lib/game_overrides.cpp
    src/lib/ps2_host_cpu.cpp
    src/lib/ps2_crash_report.cpp
    src/lib/ps2_native.cpp
    src/lib/gs/ps2_gif_arbiter.cpp
    src/lib/ps2_audio.cpp
    src/lib/ps2_audio_output.cpp
    src/lib/ps2_audio_vag.cpp
    src/lib/gs/ps2_gs_memory.cpp
    src/lib/gs/gs_frontend.cpp
    src/lib/gs/gs_cpu_backend.cpp
    src/lib/gs/gs_cpu_raster.cpp
    src/lib/gs/gs_gpu_renderer.cpp
    src/lib/gs/gs_gpu_shaders.cpp
    src/lib/gs/gs_gpu_gl.cpp
    src/lib/gs/gs_gpu_d3d12.cpp
    src/lib/gs/gs_gpu_vulkan.cpp
    src/lib/video/video.cpp
    src/lib/video/video_window_win32.cpp
    src/lib/video/video_d3d12.cpp
    src/lib/video/d3d12_core.cpp
    src/lib/gs/gs_worker.cpp
    src/lib/vu/vu1_worker.cpp
    src/lib/ps2_iop_host.cpp
    src/lib/ps2_lang.cpp
    src/lib/ps2_memory.cpp
    src/lib/ps2_pad.cpp
    src/lib/ps2_achievements.cpp
    src/lib/ps2_achievements_rcheevos.c
    src/lib/ps2_xz_embedded.c
    src/lib/ps2_settings_menu.cpp
    src/lib/ps2_settings_store.cpp
    src/lib/ps2_rom_device.cpp
    src/lib/ps2_vfs.cpp
    src/lib/ps2_disc_overlay.cpp
    src/lib/ps2_runtime.cpp
    src/lib/ps2_vif1_interpreter.cpp
    src/lib/vu/ps2_vu1_core.cpp
    src/lib/vu/ps2_vu1_upper.cpp
    src/lib/vu/ps2_vu1_lower.cpp
    src/lib/vu/ps2_vu1_pipeline.cpp
    src/lib/vu/ps2_vu1_capture.cpp
    src/lib/vu/ps2_vu1_cache.cpp
    src/lib/vu/ps2_vu1_program.cpp
    src/lib/games_database.cpp
)

# Achievements (runtime/ps2_achievements.h): the rules are checked by rcheevos,
# the runtime part of it, kept in third_party/rcheevos (MIT; its LICENSE is
# there and goes into a game's package). It is C, compiled as the one source
# ps2_achievements_rcheevos.c, which takes its files in by their place in the
# tree; rcheevos' own headers are found in its include folder, given to that
# file alone.
enable_language(C)
set_source_files_properties(src/lib/ps2_achievements_rcheevos.c PROPERTIES
    INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/third_party/rcheevos/include")

# .xz streams, for the launcher's decoder of patches (xdelta3 compresses their
# sections with LZMA): XZ Embedded, kept in third_party/xz-embedded (0BSD; its
# COPYING is there and goes into a game's package), compiled as the one source
# ps2_xz_embedded.c, which takes its files in by their place in the tree. Its
# files are side by side and find each other; the launcher's decoder takes its
# xz.h in by its path, as no include directory may name that folder (its
# VERSION file would stand for <version> where case is ignored).

# Another launcher's achievements, RecompLauncher's Recomp Achievements: with
# the folder of that library here (the one that holds its sdk folder), an
# unlock is also told to the launcher that started the game
# (ps2_achievements_recomplauncher.cpp). Empty, the default, builds none of
# it: the library's licence is its own (free in a game, not in a launcher)
# and is not this project's, so a build has it only where whoever builds has
# read that licence and wants it. Its rules are checked by the rcheevos above,
# the revision that library carries itself.
set(PS2X_RL_ACHIEVEMENTS_SDK "" CACHE PATH
    "The folder of the Recomp Achievements library (it holds sdk/), to tell RecompLauncher of unlocks; empty for none")
if(PS2X_RL_ACHIEVEMENTS_SDK)
    if(NOT EXISTS "${PS2X_RL_ACHIEVEMENTS_SDK}/sdk/include/rl_achievements.h")
        message(FATAL_ERROR "PS2X_RL_ACHIEVEMENTS_SDK: no sdk/include/rl_achievements.h in ${PS2X_RL_ACHIEVEMENTS_SDK}")
    endif()
    target_sources(ps2_runtime PRIVATE
        src/lib/ps2_achievements_recomplauncher.cpp
        "${PS2X_RL_ACHIEVEMENTS_SDK}/sdk/src/rl_achievements.c"
        "${PS2X_RL_ACHIEVEMENTS_SDK}/sdk/third_party/cjson/cJSON.c")
    set_source_files_properties(src/lib/ps2_achievements_recomplauncher.cpp PROPERTIES
        INCLUDE_DIRECTORIES "${PS2X_RL_ACHIEVEMENTS_SDK}/sdk/include"
        COMPILE_DEFINITIONS PS2X_RL_ACHIEVEMENTS=1)
    set_source_files_properties("${PS2X_RL_ACHIEVEMENTS_SDK}/sdk/src/rl_achievements.c" PROPERTIES
        INCLUDE_DIRECTORIES "${PS2X_RL_ACHIEVEMENTS_SDK}/sdk/include;${PS2X_RL_ACHIEVEMENTS_SDK}/sdk/third_party/cjson;${CMAKE_CURRENT_SOURCE_DIR}/third_party/rcheevos/include"
        COMPILE_DEFINITIONS "_CRT_SECURE_NO_WARNINGS")
    set_property(SOURCE src/lib/ps2_achievements.cpp APPEND PROPERTY COMPILE_DEFINITIONS PS2X_RL_ACHIEVEMENTS=1)
    if(WIN32)
        target_link_libraries(ps2_runtime PUBLIC ws2_32) # its channel to the launcher
    endif()
endif()

# What the start-up check tells a player whose processor has no AVX2 to do
# (ps2_host_cpu.cpp), in place of the advice to rebuild, which is for someone
# who builds. A port that ships a build for such processors
# (-DPS2X_X86_AVX2=OFF) names it here, before add_subdirectory: a sentence
# that follows "this build needs a CPU with AVX2 and FMA (...); ", such as
# where that download is. Plain text: no double quote, no semicolon. Told to
# the one file that says it.
set(PS2X_NO_AVX2_BUILD "" CACHE STRING
    "What to do on a CPU without AVX2, as the start-up check says it: a port's build for older processors")
if(PS2X_NO_AVX2_BUILD)
    set_property(SOURCE src/lib/ps2_host_cpu.cpp APPEND PROPERTY
        COMPILE_DEFINITIONS "PS2X_NO_AVX2_BUILD=\"${PS2X_NO_AVX2_BUILD}\"")
endif()

# Keep the VU execution loop and its arithmetic helpers visible to the optimizer.
set_target_properties(ps2_runtime PROPERTIES UNITY_BUILD ON UNITY_BUILD_MODE GROUP)
set_source_files_properties(
    src/lib/vu/ps2_vu1_core.cpp
    src/lib/vu/ps2_vu1_upper.cpp
    src/lib/vu/ps2_vu1_lower.cpp
    PROPERTIES UNITY_GROUP vu1)

# With MSVC the generated VU sources are compiled by clang-cl where it is
# installed (Visual Studio's "C++ Clang tools", or LLVM's own installer). Its
# objects link with MSVC's, and it does with these files what MSVC cannot:
# see where the function is used. Only in a release build made with Ninja;
# PS2X_CLANG_CL_USABLE says whether it applies here.
set(PS2X_CLANG_CL_USABLE OFF)
if(MSVC AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND CMAKE_GENERATOR MATCHES "Ninja"
   AND NOT PS2X_IS_ARM_TARGET AND NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
    find_program(PS2X_CLANG_CL clang-cl
        HINTS "$ENV{VCINSTALLDIR}/Tools/Llvm/x64/bin" "$ENV{ProgramFiles}/LLVM/bin"
        DOC "clang-cl, for the generated VU sources of an MSVC build")
    if(PS2X_CLANG_CL)
        set(PS2X_CLANG_CL_USABLE ON)
        # What the runtime's own sources get in a release build
        # (cmake/ReleaseMode.cmake), less what only MSVC has, and with the
        # C runtime the project links (the DLL one unless it says otherwise).
        # -ffp-contract=off: under /fp:precise clang makes one fused
        # operation of a product and a sum written as two (x*x + y*y), and
        # cl does not. The VU's product sums ask for fusing themselves
        # (std::fma, the intrinsics) and keep it; what would change is the
        # arithmetic written plainly, ESADD, ELENG and their like and the
        # polynomials of EATAN, ESIN and EEXP. Compiled code has to round
        # as the interpreter in the same program does, and where both
        # compilers emit one inline function the linker keeps either.
        set(PS2X_VU_CLANG_CRT /MD)
        if(CMAKE_MSVC_RUNTIME_LIBRARY AND NOT CMAKE_MSVC_RUNTIME_LIBRARY MATCHES "DLL")
            set(PS2X_VU_CLANG_CRT /MT)
        endif()
        set(PS2X_VU_CLANG_FLAGS /nologo /c /TP /std:c++20 /EHsc ${PS2X_VU_CLANG_CRT} /O2 /Ob2 /Oi /Gy /GF
            /Zc:inline /fp:precise /clang:-ffp-contract=off /GS- /DNDEBUG -Wno-everything)
        if(PS2X_X86_AVX2)
            list(APPEND PS2X_VU_CLANG_FLAGS /arch:AVX2 -mfma)
        endif()
    endif()
endif()

# ps2x_vu_objects_by_clang_cl(<variable> "<files every object depends on>" <source>...)
# gives each source a command that compiles it with clang-cl, with the runtime
# target's include directories and definitions, in the VU job pool, and puts
# the objects in <variable>: they are the library's sources in its place.
function(ps2x_vu_objects_by_clang_cl OUT DEPENDENCIES)
    set(OBJECTS)
    foreach(SOURCE ${ARGN})
        get_filename_component(NAME "${SOURCE}" NAME_WE)
        set(OBJECT "${CMAKE_CURRENT_BINARY_DIR}/generated/${NAME}.clang.obj")
        add_custom_command(
            OUTPUT "${OBJECT}"
            COMMAND "${PS2X_CLANG_CL}" ${PS2X_VU_CLANG_FLAGS}
                    "-I${CMAKE_CURRENT_SOURCE_DIR}/src/lib/vu"
                    "-I$<JOIN:$<REMOVE_DUPLICATES:$<TARGET_PROPERTY:ps2_runtime,INCLUDE_DIRECTORIES>>,;-I>"
                    "-D$<JOIN:$<TARGET_PROPERTY:ps2_runtime,COMPILE_DEFINITIONS>,;-D>"
                    "/clang:-MD" "/clang:-MF${OBJECT}.d"
                    "/Fo${OBJECT}" "${SOURCE}"
            DEPENDS "${SOURCE}" ${DEPENDENCIES}
            DEPFILE "${OBJECT}.d"
            JOB_POOL ps2_vu_aot_compile
            COMMENT "Building CXX object generated/${NAME}.clang.obj (clang-cl)"
            COMMAND_EXPAND_LISTS VERBATIM)
        list(APPEND OBJECTS "${OBJECT}")
    endforeach()
    set_source_files_properties(${OBJECTS} PROPERTIES EXTERNAL_OBJECT ON GENERATED ON)
    set(${OUT} ${OBJECTS} PARENT_SCOPE)
endfunction()

set(PS2X_VU_AOT_IMAGES "" CACHE STRING "Local VU code images or block profiles to compile; never distributed")
set(PS2X_VU_AOT_PAIR_IMAGES "" CACHE STRING "Additional local VU inputs to compile as reusable individual pairs")
set(PS2X_VU_AOT_LOOP_IMAGES "" CACHE STRING "Local VU code images to scan for bounded conditional loops")
option(PS2X_VU_AOT_DEBUG_INFO "Include expanded VU AOT debug scopes (slow to compile)" OFF)
set(PS2X_VU_AOT_SHARDS "32" CACHE STRING "Number of independent VU AOT compilation units")
set(PS2X_VU_AOT_COMPILE_JOBS "2" CACHE STRING "Maximum concurrent runtime compilations with VU AOT (Ninja)")
if(PS2X_VU_AOT_IMAGES OR PS2X_VU_AOT_PAIR_IMAGES OR PS2X_VU_AOT_LOOP_IMAGES)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    if(NOT PS2X_VU_AOT_SHARDS MATCHES "^[1-9][0-9]*$")
        message(FATAL_ERROR "PS2X_VU_AOT_SHARDS must be a positive integer")
    endif()
    if(NOT PS2X_VU_AOT_COMPILE_JOBS MATCHES "^[1-9][0-9]*$")
        message(FATAL_ERROR "PS2X_VU_AOT_COMPILE_JOBS must be a positive integer")
    endif()
    # Static data-flow specializations otherwise exhaust memory in parallel builds.
    if(CMAKE_GENERATOR MATCHES "Ninja")
        set_property(GLOBAL APPEND PROPERTY JOB_POOLS ps2_vu_aot_compile=${PS2X_VU_AOT_COMPILE_JOBS})
        set_property(TARGET ps2_runtime PROPERTY JOB_POOL_COMPILE ps2_vu_aot_compile)
    endif()
    set(PS2X_VU_AOT_INCLUDE "${CMAKE_CURRENT_BINARY_DIR}/generated/vu_aot_blocks.inc")
    set(PS2X_VU_AOT_EXTERN_INCLUDE "${CMAKE_CURRENT_BINARY_DIR}/generated/vu_aot_blocks_extern.inc")
    set(PS2X_VU_AOT_SOURCES)
    math(EXPR PS2X_VU_AOT_LAST_SHARD "${PS2X_VU_AOT_SHARDS} - 1")
    foreach(SHARD RANGE ${PS2X_VU_AOT_LAST_SHARD})
        list(APPEND PS2X_VU_AOT_SOURCES "${CMAKE_CURRENT_BINARY_DIR}/generated/vu_aot_blocks_${SHARD}.cpp")
    endforeach()
    add_custom_command(
        OUTPUT "${PS2X_VU_AOT_INCLUDE}" "${PS2X_VU_AOT_EXTERN_INCLUDE}" ${PS2X_VU_AOT_SOURCES}
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../tools/compile_vu_blocks.py"
                --output "${PS2X_VU_AOT_INCLUDE}" --shards ${PS2X_VU_AOT_SHARDS}
                --pair-images ${PS2X_VU_AOT_PAIR_IMAGES}
                --loop-images ${PS2X_VU_AOT_LOOP_IMAGES}
                -- ${PS2X_VU_AOT_IMAGES}
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../tools/compile_vu_blocks.py"
                ${PS2X_VU_AOT_IMAGES} ${PS2X_VU_AOT_PAIR_IMAGES} ${PS2X_VU_AOT_LOOP_IMAGES}
        VERBATIM)
    add_custom_target(ps2_vu_aot DEPENDS "${PS2X_VU_AOT_INCLUDE}" "${PS2X_VU_AOT_EXTERN_INCLUDE}" ${PS2X_VU_AOT_SOURCES})
    add_dependencies(ps2_runtime ps2_vu_aot)
    target_compile_definitions(ps2_runtime PRIVATE
        PS2X_VU_AOT_INCLUDE="${PS2X_VU_AOT_INCLUDE}"
        PS2X_VU_AOT_EXTERN_INCLUDE="${PS2X_VU_AOT_EXTERN_INCLUDE}")

    # With MSVC these are compiled by clang-cl where it is installed. It
    # does what MSVC cannot be told to do without running out of memory:
    # inline a pair's executors and fold the pair's words into them
    # (ps2_vu1_detail.h), as clang and GCC do elsewhere. A game that skins
    # its characters with VU0 spends most of a fight in these blocks: in
    # Drakengard 2's first one the game thread takes 35% less CPU, and the
    # frames are the same to the pixel as MSVC's.
    # -DPS2X_VU_AOT_CLANG_CL=OFF leaves the blocks to MSVC.
    option(PS2X_VU_AOT_CLANG_CL "With MSVC and Ninja: compile the VU AOT sources with clang-cl when it is found" ON)
    if(PS2X_CLANG_CL_USABLE AND PS2X_VU_AOT_CLANG_CL)
        message(STATUS "VU AOT sources: compiled with ${PS2X_CLANG_CL}")
        ps2x_vu_objects_by_clang_cl(PS2X_VU_AOT_OBJECTS "${PS2X_VU_AOT_INCLUDE};${PS2X_VU_AOT_EXTERN_INCLUDE}" ${PS2X_VU_AOT_SOURCES})
        target_sources(ps2_runtime PRIVATE ${PS2X_VU_AOT_OBJECTS})
    else()
        if(MSVC AND PS2X_VU_AOT_CLANG_CL AND NOT PS2X_CLANG_CL_USABLE AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            message(STATUS "VU AOT sources: compiled with MSVC (slower in play; clang-cl with Ninja in a release build would compile them)")
        endif()
        target_sources(ps2_runtime PRIVATE ${PS2X_VU_AOT_SOURCES})
    endif()
    set_source_files_properties(${PS2X_VU_AOT_SOURCES} PROPERTIES
        SKIP_UNITY_BUILD_INCLUSION ON
        INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/src/lib/vu")
    # MSVC: machine code for these where they stand. Left to the link's
    # whole-program step, all of it is generated again, by one process,
    # each time anything else in the runtime changes.
    if(MSVC AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set_source_files_properties(${PS2X_VU_AOT_SOURCES} PROPERTIES COMPILE_OPTIONS "/GL-")
    endif()
    # Thousands of specialized inline scopes otherwise dominate compile time.
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU" AND NOT PS2X_VU_AOT_DEBUG_INFO)
        set_source_files_properties(
            "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/ps2_runtime.dir/Unity/unity_vu1_cxx.cxx"
            ${PS2X_VU_AOT_SOURCES}
            PROPERTIES COMPILE_OPTIONS "-g0")
    endif()
endif()

# Whole VU1 routines, compiled from PS2_VU_PROGRAM_PROFILE recordings.
set(PS2X_VU_PROGRAM_PROFILES "" CACHE STRING "Local VU1 program profile directories to compile; never distributed")
set(PS2X_VU_PROGRAM_SHARDS "8" CACHE STRING "Number of compilation units for compiled VU1 routines")
set(PS2X_VU_PROGRAM_MAX_PAIRS "256" CACHE STRING
    "Pairs of a compiled VU1 routine built as one function; longer routines are split, as optimizers slow down sharply on long functions")
if(PS2X_VU_PROGRAM_PROFILES)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    if(NOT PS2X_VU_PROGRAM_SHARDS MATCHES "^[1-9][0-9]*$")
        message(FATAL_ERROR "PS2X_VU_PROGRAM_SHARDS must be a positive integer")
    endif()
    if(NOT PS2X_VU_PROGRAM_MAX_PAIRS MATCHES "^[0-9]+$" OR PS2X_VU_PROGRAM_MAX_PAIRS LESS 128)
        message(FATAL_ERROR "PS2X_VU_PROGRAM_MAX_PAIRS must be at least 128, the longest block")
    endif()
    set(PS2X_VU_PROGRAM_INCLUDE "${CMAKE_CURRENT_BINARY_DIR}/generated/vu_programs.inc")
    set(PS2X_VU_PROGRAM_EXTERN_INCLUDE "${CMAKE_CURRENT_BINARY_DIR}/generated/vu_programs_extern.inc")
    set(PS2X_VU_PROGRAM_SOURCES)
    math(EXPR PS2X_VU_PROGRAM_LAST_SHARD "${PS2X_VU_PROGRAM_SHARDS} - 1")
    foreach(SHARD RANGE ${PS2X_VU_PROGRAM_LAST_SHARD})
        list(APPEND PS2X_VU_PROGRAM_SOURCES "${CMAKE_CURRENT_BINARY_DIR}/generated/vu_programs_${SHARD}.cpp")
    endforeach()
    set(PS2X_VU_PROGRAM_LISTS)
    foreach(PROFILE ${PS2X_VU_PROGRAM_PROFILES})
        list(APPEND PS2X_VU_PROGRAM_LISTS "${PROFILE}/entries.txt")
    endforeach()
    add_custom_command(
        OUTPUT "${PS2X_VU_PROGRAM_INCLUDE}" "${PS2X_VU_PROGRAM_EXTERN_INCLUDE}" ${PS2X_VU_PROGRAM_SOURCES}
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../tools/compile_vu_programs.py"
                --output "${PS2X_VU_PROGRAM_INCLUDE}" --shards ${PS2X_VU_PROGRAM_SHARDS}
                --max-routine-pairs ${PS2X_VU_PROGRAM_MAX_PAIRS}
                ${PS2X_VU_PROGRAM_PROFILES}
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../tools/compile_vu_programs.py" ${PS2X_VU_PROGRAM_LISTS}
        VERBATIM)
    add_custom_target(ps2_vu_programs DEPENDS "${PS2X_VU_PROGRAM_INCLUDE}"
                      "${PS2X_VU_PROGRAM_EXTERN_INCLUDE}" ${PS2X_VU_PROGRAM_SOURCES})
    add_dependencies(ps2_runtime ps2_vu_programs)

    # By clang-cl too, with MSVC. A routine is a few hundred pairs, each a
    # template that only takes its place in the routine if every helper
    # under it is inlined; MSVC's code keeps the routine's state in memory
    # between them. Xenosaga's VU1 thread takes a tenth less CPU in its
    # close-ups, and a file compiles in 5 s where cl took 40.
    # -DPS2X_VU_PROGRAM_CLANG_CL=OFF leaves the routines to MSVC.
    option(PS2X_VU_PROGRAM_CLANG_CL "With MSVC and Ninja: compile the VU1 routines with clang-cl when it is found" ON)
    if(PS2X_CLANG_CL_USABLE AND PS2X_VU_PROGRAM_CLANG_CL)
        message(STATUS "VU1 routines: compiled with ${PS2X_CLANG_CL}")
        # The pool the VU AOT sources are compiled in, if they have not made it.
        get_property(PS2X_JOB_POOLS GLOBAL PROPERTY JOB_POOLS)
        if(NOT PS2X_JOB_POOLS MATCHES "ps2_vu_aot_compile")
            set_property(GLOBAL APPEND PROPERTY JOB_POOLS ps2_vu_aot_compile=${PS2X_VU_AOT_COMPILE_JOBS})
        endif()
        ps2x_vu_objects_by_clang_cl(PS2X_VU_PROGRAM_OBJECTS "${PS2X_VU_PROGRAM_INCLUDE};${PS2X_VU_PROGRAM_EXTERN_INCLUDE}"
                                    ${PS2X_VU_PROGRAM_SOURCES})
        target_sources(ps2_runtime PRIVATE ${PS2X_VU_PROGRAM_OBJECTS})
    else()
        target_sources(ps2_runtime PRIVATE ${PS2X_VU_PROGRAM_SOURCES})
    endif()
    set_source_files_properties(src/lib/vu/ps2_vu1_program.cpp PROPERTIES COMPILE_DEFINITIONS
        "PS2X_VU_PROGRAM_INCLUDE=\"${PS2X_VU_PROGRAM_INCLUDE}\";PS2X_VU_PROGRAM_EXTERN_INCLUDE=\"${PS2X_VU_PROGRAM_EXTERN_INCLUDE}\"")
    set_source_files_properties(${PS2X_VU_PROGRAM_SOURCES} PROPERTIES
        SKIP_UNITY_BUILD_INCLUSION ON
        INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/src/lib/vu")
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        set_source_files_properties(${PS2X_VU_PROGRAM_SOURCES} PROPERTIES COMPILE_OPTIONS "-g0")
    elseif(MSVC)
        # As for the blocks above.
        set_source_files_properties(${PS2X_VU_PROGRAM_SOURCES} PROPERTIES COMPILE_OPTIONS "/GL-")
    endif()
endif()

if(PS2X_ENABLE_RUNTIME_LOGS)
    target_compile_definitions(ps2_runtime PUBLIC
        PS2_RUNTIME_LOGS=1
    )
endif()

if(PS2X_ENABLE_AGRESSIVE_LOGS)
    target_compile_definitions(ps2_runtime PUBLIC
        AGRESSIVE_LOGS=1
        PS2_FUNCTION_LOG_TRACKER=1
    )
endif()

if(PS2X_ENABLE_IOP_RPC_TRACE)
    target_compile_definitions(ps2_runtime PUBLIC
        PS2X_ENABLE_IOP_RPC_TRACE=1
    )
else()
    target_compile_definitions(ps2_runtime PUBLIC
        PS2X_ENABLE_IOP_RPC_TRACE=0
    )
endif()

if(PS2X_STRICT_RETURN_DIAGNOSTICS)
    target_compile_definitions(ps2_runtime PUBLIC
        PS2X_STRICT_RETURN_DIAGNOSTICS=1
    )
endif()

target_compile_definitions(ps2_runtime PRIVATE
    PS2X_HAS_FFMPEG=$<BOOL:${PS2X_ENABLE_FFMPEG}>
)

file(GLOB_RECURSE KERNEL_SRC_FILES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/lib/Kernel/*.cpp"
)

target_sources(ps2_runtime PRIVATE
    ${KERNEL_SRC_FILES}
)

file(GLOB RUNNER_SRC_FILES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/runner/*.cpp"
)

set(RUNNER_MAIN_CPP "${CMAKE_CURRENT_SOURCE_DIR}/src/runner/main.cpp")
set(ROOT_MAIN_CPP "${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp")

if(EXISTS "${RUNNER_MAIN_CPP}")
    list(APPEND RUNNER_SRC_FILES "${RUNNER_MAIN_CPP}")
elseif(EXISTS "${ROOT_MAIN_CPP}")
    list(APPEND RUNNER_SRC_FILES "${ROOT_MAIN_CPP}")
endif()

if(PS2X_IS_ANDROID)
    add_library(ps2EntryRunner SHARED
        ${RUNNER_SRC_FILES}
    )

    target_link_options(ps2EntryRunner PRIVATE "-Wl,--undefined=ANativeActivity_onCreate")
else()
    add_executable(ps2EntryRunner
        ${RUNNER_SRC_FILES}
    )
endif()

if(PS2X_ENABLE_RUNNER_UNITY_BUILD)
    set_target_properties(ps2EntryRunner PROPERTIES
        UNITY_BUILD ON
        UNITY_BUILD_BATCH_SIZE "${PS2X_RUNNER_UNITY_BUILD_BATCH_SIZE}"
    )
endif()

if(PS2X_ENABLE_RUNNER_PCH)
    set(PS2X_RUNNER_PCH_HEADERS
        "${CMAKE_CURRENT_SOURCE_DIR}/include/ps2_runtime_macros.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/ps2_runtime.h"
    )

    foreach(PS2X_RUNNER_GENERATED_HEADER IN ITEMS
        "${CMAKE_CURRENT_SOURCE_DIR}/include/ps2_recompiled_functions.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/ps2_recompiled_stubs.h")
        if(EXISTS "${PS2X_RUNNER_GENERATED_HEADER}")
            list(APPEND PS2X_RUNNER_PCH_HEADERS "${PS2X_RUNNER_GENERATED_HEADER}")
        endif()
    endforeach()

    list(APPEND PS2X_RUNNER_PCH_HEADERS
        "${CMAKE_CURRENT_SOURCE_DIR}/include/ps2_syscalls.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/ps2_stubs.h"
    )

    target_precompile_headers(ps2EntryRunner PRIVATE ${PS2X_RUNNER_PCH_HEADERS})
endif()

if(PS2X_DEFAULT_BOOT_ELF_DEFINE)
    target_compile_definitions(ps2EntryRunner PRIVATE
        PS2X_DEFAULT_BOOT_ELF="${PS2X_DEFAULT_BOOT_ELF_DEFINE}"
    )
endif()

if(MSVC)
    target_compile_options(ps2EntryRunner PRIVATE /FS)
endif()

target_include_directories(ps2_runtime PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src/lib/Kernel
)

target_link_libraries(ps2_runtime PUBLIC ps2_host_backend ffmpeg ps2_iop)
# The crash report asks the dynamic linker which module an address is in
# (dladdr, ps2_crash_report.cpp): a library of its own on some systems.
if(CMAKE_DL_LIBS AND NOT WIN32)
    target_link_libraries(ps2_runtime PUBLIC ${CMAKE_DL_LIBS})
endif()
# The language of the launcher, the setup and the settings menu
# (ps2_lang.cpp) follows the system's, which a Mac tells through Core
# Foundation.
if(APPLE)
    target_link_libraries(ps2_runtime PUBLIC "-framework CoreFoundation")
endif()

# Direct3D 12 and Vulkan beside OpenGL (display.api, ps2_video.h).
if(WIN32)
    target_link_libraries(ps2_runtime PUBLIC d3d12 dxgi d3dcompiler dxguid)
    # Loaded when Direct3D 12 is first asked for, not when the program
    # starts: where one of them is missing (before Windows 10) the program
    # still runs, with OpenGL.
    if(MSVC)
        target_link_libraries(ps2_runtime PUBLIC delayimp)
        target_link_options(ps2_runtime PUBLIC /DELAYLOAD:d3d12.dll /DELAYLOAD:d3dcompiler_47.dll /DELAYLOAD:dxgi.dll)
    endif()
endif()
if(PS2X_ENABLE_VULKAN)
    target_sources(ps2_runtime PRIVATE
        src/lib/video/vulkan_core.cpp
        src/lib/video/video_vulkan.cpp
        "${PS2X_VOLK_SOURCE}"
    )
    # Told to the files that are Vulkan's alone: said to the whole library,
    # every file of it would be compiled again.
    set_source_files_properties(
        src/lib/video/video.cpp
        src/lib/video/vulkan_core.cpp
        src/lib/video/video_vulkan.cpp
        src/lib/gs/gs_gpu_vulkan.cpp
        PROPERTIES
        COMPILE_DEFINITIONS "PS2X_VIDEO_VULKAN=1"
        INCLUDE_DIRECTORIES "${PS2X_VULKAN_INCLUDE_DIRS}"
    )
    set_source_files_properties("${PS2X_VOLK_SOURCE}" PROPERTIES INCLUDE_DIRECTORIES "${PS2X_VULKAN_INCLUDE_DIRS}")
    if(WIN32)
        set_source_files_properties("${PS2X_VOLK_SOURCE}" PROPERTIES COMPILE_DEFINITIONS "VK_USE_PLATFORM_WIN32_KHR;WIN32_LEAN_AND_MEAN;NOMINMAX")
    endif()
endif()
target_link_libraries(ps2EntryRunner
    PRIVATE
    ps2_runtime
)

if(PS2X_ENABLE_DEBUG_UI AND NOT PS2X_IS_VITA AND NOT PS2X_IS_ANDROID)
    target_sources(ps2EntryRunner PRIVATE
        src/lib/ps2_debug_panel.cpp
        src/lib/ps2_settings_menu_ui.cpp
    )
    # Its names are its own: not in a unity batch with the panel's.
    set_source_files_properties(src/lib/ps2_settings_menu_ui.cpp PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON)
    target_link_libraries(ps2EntryRunner PRIVATE rlImGui imgui)
    target_compile_definitions(ps2EntryRunner PRIVATE PS2X_ENABLE_DEBUG_UI=1)
endif()

ps2x_stage_ffmpeg_runtime_dlls(ps2EntryRunner)

if(PS2X_IS_VITA)
    set(VITA_MKSFOEX_FLAGS "${VITA_MKSFOEX_FLAGS} -d PARENTAL_LEVEL=1") 
    set(VITA_MKSFOEX_FLAGS "${VITA_MKSFOEX_FLAGS} -d ATTRIBUTE2=12")

    if(PS2X_VITA_CREATE_PACKAGE)
        set(PS2X_VITA_VPK_FILES "")

        foreach(PS2X_VITA_MODULE IN ITEMS
            libgpu_es4_ext.suprx
            libIMGEGL.suprx
            libGLESv2.suprx
            libpvrPSP2_WSEGL.suprx
            libGL.suprx)
            set(PS2X_VITA_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/vita/module/${PS2X_VITA_MODULE}")

            if(EXISTS "${PS2X_VITA_MODULE_PATH}")
                list(APPEND PS2X_VITA_VPK_FILES FILE "${PS2X_VITA_MODULE_PATH}" "module/${PS2X_VITA_MODULE}")
            else()
                message(WARNING
                    "Missing ${PS2X_VITA_MODULE_PATH}; the vpk will rely on ur0:data/external/ for it")
            endif()
        endforeach()

        vita_create_self(eboot.bin ps2EntryRunner UNSAFE)
        vita_create_vpk(ps2EntryRunner.vpk ${PS2X_VITA_TITLEID} eboot.bin
            VERSION ${PS2X_VITA_VERSION}
            NAME ${PS2X_VITA_APP_NAME}
            ${PS2X_VITA_VPK_FILES}
        )
    endif()
endif()

# A product and a sum written as two operations stay two. Clang and GCC make
# one fused multiply-add of `a * b + c` where the processor has one, as every
# Apple Silicon Mac does, and it rounds once where the console and an MSVC
# build round twice: the software renderer's set-up and the VU's plainly
# written arithmetic (ESADD, ELENG and their like) then differ from a Windows
# build's in a last bit, and a few hundred pixels of a frame with them. With
# this the two draw the same pixels (Drakengard's software frames from arm64
# macOS and from x64 MSVC are identical). What asks for fusing itself keeps
# it: the VU's product sums are std::fma on every compiler.
# PUBLIC, so that a game's own sources and its recompiled code are built the
# same way. (A whole build by clang-cl would want /clang:-ffp-contract=off
# likewise, as the VU AOT sources above have; nobody builds that yet.)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU" AND NOT MSVC)
    target_compile_options(ps2_runtime PUBLIC -ffp-contract=off)
endif()

if(CMAKE_BUILD_TYPE STREQUAL "Release" OR CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo")
    EnableFastReleaseMode(ps2_runtime)
    EnableFastReleaseMode(ps2EntryRunner)

    if(WIN32 AND NOT PS2X_SHOW_WINDOWS_CONSOLE)
        if(MSVC)
            target_link_options(ps2EntryRunner PRIVATE
                $<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>>:/SUBSYSTEM:WINDOWS>
                $<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>>:/ENTRY:mainCRTStartup>
            )
        elseif(MINGW)
            target_link_options(ps2EntryRunner PRIVATE
                $<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>>:-mwindows>
            )
        endif()
    endif()
endif()

# Work around WinAPI vs raylib symbol clash for CloseWindow on x64
if(MSVC)
    target_link_options(ps2EntryRunner PRIVATE "/FORCE:MULTIPLE")
endif()

# Vita: Work around for GCC 10's LTO plugin
if(PS2X_IS_VITA)
    target_link_options(ps2EntryRunner PRIVATE "-Wl,--allow-multiple-definition")
    target_sources(ps2EntryRunner PRIVATE src/lib/ps2_vita_runtime.cpp)
    set_source_files_properties(src/lib/ps2_vita_runtime.cpp PROPERTIES
        SKIP_UNITY_BUILD_INCLUSION TRUE
        COMPILE_OPTIONS "-fno-lto"
    )
endif()

if(PS2X_IS_ANDROID)
    target_sources(ps2EntryRunner PRIVATE src/lib/ps2_android_runtime.cpp)
endif()

install(TARGETS ps2_runtime ps2EntryRunner
    RUNTIME DESTINATION bin
    LIBRARY DESTINATION lib
    ARCHIVE DESTINATION lib
)

if(WIN32 AND PS2X_ENABLE_FFMPEG)
    install(DIRECTORY "${FFMPEG_BIN_DIR}/"
        DESTINATION bin
        FILES_MATCHING
        PATTERN "*.dll"
    )
endif()

install(DIRECTORY include/
    DESTINATION include
)
