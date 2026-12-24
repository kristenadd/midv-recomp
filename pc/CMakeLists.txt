cmake_minimum_required(VERSION 3.20)
project(cruisn_pc LANGUAGES C CXX)
# Windows builds the whole package (the launcher, the game programs, the recompiled modules); every other platform
# (macOS, Linux, Android) builds the machines and the headless tools so far - the portable front end comes later.
if(WIN32)
  enable_language(RC)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(MSVC)
  add_compile_options(/utf-8 /permissive- /W3 /wd4244 /wd4267 /wd4146 /wd4018)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
  # symbols for the development profiler (no runtime cost); whole-program optimisation was measured and gave nothing
  add_compile_options($<$<CONFIG:Release>:/Oi> $<$<CONFIG:Release>:/Zi>)
  # several compilers of one target write its program database at once (MSBuild's parallel build): serialised writes
  add_compile_options(/FS)
  # the files of one target compiled side by side (the recompiled program is many big files)
  add_compile_options(/MP)
  add_link_options($<$<CONFIG:Release>:/DEBUG> $<$<CONFIG:Release>:/OPT:REF> $<$<CONFIG:Release>:/OPT:ICF>)
endif()

if(NOT MSVC)
  # The same floating point results on every processor: no a * b + c fused into one instruction (ARM64 compilers do it
  # by default, x86-64 MSVC never). The emulated CPUs' floating point and the renderers are compared bit for bit -
  # with MAME and between the platforms.
  add_compile_options(-ffp-contract=off)
  # (the printf-like wrappers - vc_log, the recompilers' put - take a format that is not a literal: the NDK makes that
  #  an error by default)
  add_compile_options(-Wno-format-security)
endif()

option(C3X_PROFILE "count executed opcodes (development)" OFF)
if(C3X_PROFILE)
  add_compile_definitions(C3X_PROFILE)
endif()

# the operating system's side (src/platform/os.h): clocks, threads, libraries
add_library(platform_os STATIC src/platform/os.cpp)
target_include_directories(platform_os PUBLIC src)
if(WIN32)
  target_link_libraries(platform_os PUBLIC winmm)
else()
  target_link_libraries(platform_os PUBLIC ${CMAKE_DL_LIBS})
  find_package(Threads REQUIRED)
  target_link_libraries(platform_os PUBLIC Threads::Threads)
endif()

add_library(cpu_c3x STATIC src/cpu/tms320c3x/tms320c3x.cpp src/cpu/tms320c3x/tms320c3x_jit.cpp src/cpu/tms320c3x/tms320c3x_recomp.cpp src/compat/cruisn_rc_host.cpp)
target_link_libraries(cpu_c3x PUBLIC platform_os)
target_include_directories(cpu_c3x PUBLIC src)

add_library(miniz STATIC third_party/miniz/miniz.c)
target_include_directories(miniz PUBLIC third_party/miniz)
add_library(machine STATIC src/machine/midvunit.cpp src/machine/cmos.cpp src/machine/nvram_manager.cpp src/machine/rom_patches.cpp src/machine/dcs_worker.cpp src/machine/recomp_module.cpp src/machine/telemetry.cpp src/machine/vunit_comm.cpp src/machine/vunit_interp.cpp src/machine/raster_worker.cpp src/net/room.cpp src/net/waitroom.cpp src/video/png_io.cpp src/video/texrepl.cpp src/audio/dcs.cpp src/audio/dcs2.cpp src/emu/mame_sched.cpp)
if(WIN32)
  target_link_libraries(machine PUBLIC ws2_32 winhttp iphlpapi)   # (the link between cabinets: src/machine/vunit_comm.cpp)
endif()
target_link_libraries(machine PUBLIC platform_os)
target_include_directories(machine PUBLIC src)
target_link_libraries(machine PUBLIC cpu_c3x cpu_adsp miniz)
add_executable(cruisn_headless src/main_headless.cpp src/input/ffb_modern.cpp)
target_link_libraries(cruisn_headless PRIVATE machine)
# the Zeus 2 board (Cruis'n Exotica): its own machine beside the V-Unit's, and a headless runner for it
add_library(machine_zeus2 STATIC src/machine/midzeus2.cpp src/machine/zeus2_telemetry.cpp src/video/zeus2.cpp src/video/zeus2_gpu.cpp src/video/zeus2_texrepl.cpp)
target_include_directories(machine_zeus2 PUBLIC src)
target_link_libraries(machine_zeus2 PUBLIC machine cpu_c3x cpu_adsp miniz)   # (DCS2 and the MAME scheduler: in machine)
if(ANDROID)
  target_sources(machine_zeus2 PRIVATE src/video/zeus2_gles.cpp)   # (the cabinet's GPU: OpenGL ES 3.2)
  target_link_libraries(machine_zeus2 PUBLIC EGL GLESv3 log)
endif()
add_executable(exotica_headless src/main_zeus2_headless.cpp src/video/png_io.cpp src/machine/recomp_module.cpp src/input/ffb_modern.cpp)
target_link_libraries(exotica_headless PRIVATE machine_zeus2)

# the Seattle board (California Speed) and what it needs: the CHD reader, the Voodoo 1
include(cmake/chd.cmake)
include(cmake/voodoo.cmake)
include(cmake/seattle.cmake)

if(WIN32)
add_library(volk STATIC third_party/volk/volk.c)
target_include_directories(volk PUBLIC third_party/volk third_party/vulkan/include)
target_compile_definitions(volk PUBLIC VK_USE_PLATFORM_WIN32_KHR VK_NO_PROTOTYPES)

add_library(imgui STATIC
  third_party/imgui/imgui.cpp third_party/imgui/imgui_draw.cpp third_party/imgui/imgui_tables.cpp third_party/imgui/imgui_widgets.cpp
  third_party/imgui/imgui_impl_win32.cpp third_party/imgui/imgui_impl_opengl3.cpp)
target_include_directories(imgui PUBLIC third_party/imgui)
# (IMGUI_DISABLE_WIN32_DEFAULT_CLIPBOARD_FUNCTIONS must not be defined at all - "=0" switches the clipboard off too)
target_compile_definitions(imgui PRIVATE IMGUI_IMPL_WIN32_DISABLE_GAMEPAD)

set(CRUISN_GUI_SOURCES
  src/main_win.cpp src/main_zeus2_win.cpp src/main_seattle_win.cpp
  src/platform/audio_wasapi.cpp src/platform/splash.cpp src/platform/recomp_build.cpp src/platform/recomp_make.cpp src/platform/stall_watch.cpp src/platform/vblank_clock.cpp src/platform/monitors.cpp
  src/video/gl_backend.cpp src/video/vk_backend.cpp src/video/bezel.cpp
  src/config/settings.cpp
  src/input/devices.cpp src/input/controls.cpp src/input/ffb_modern.cpp src/input/sdl_pads.cpp
  src/outputs/outputs.cpp
  src/launcher/launcher.cpp)
# The recompilation (tools/recomp/README.md): with CRUISN_ROMS set to the folder that holds crusnusa.zip and crusnwld.zip
# (and Zig in third_party/zig), the build makes the modules that come with the programs - the games' programs recompiled
# from the ROMs - and puts them beside the programs. A program without its module translates the code when the ROMs are
# loaded.
# ONE program holds the games, the launcher and the pictures (MidV Recomp Launcher.exe). Cruis'n USA.exe, Cruis'n World.exe,
# Off Road Challenge.exe, Cruis'n Exotica.exe and California Speed.exe are small starters with the game's name and icon: each starts it with --app <game>
# (src/platform/game_starter.cpp). Until 12 December 2026 there were four whole programs, each with all the pictures.
add_executable(cruisn_launcher WIN32 ${CRUISN_GUI_SOURCES} assets/cruisn_launcher.rc)
target_include_directories(cruisn_launcher PRIVATE assets)
# SDL3 (third_party/SDL3, release 3.4.10, zlib licence): only its headers here - SDL3.dll is loaded at run time
# (src/input/sdl_pads.cpp), and the program runs without it. It goes beside the program in the build and the package.
target_include_directories(cruisn_launcher PRIVATE third_party/SDL3/include)
add_custom_command(TARGET cruisn_launcher POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/third_party/SDL3/bin/SDL3.dll" "$<TARGET_FILE_DIR:cruisn_launcher>/" VERBATIM)
target_link_libraries(cruisn_launcher PRIVATE machine machine_zeus2 machine_seattle volk imgui)
foreach(game IN ITEMS usa world offroad exotica calspeed)
  add_executable(cruisn_${game} WIN32 src/platform/game_starter.cpp assets/cruisn_${game}.rc)
  target_compile_definitions(cruisn_${game} PRIVATE UNICODE _UNICODE CRUISN_STARTER_${game})
  # (no symbols for the starter: a few lines)
  if(MSVC)
    target_link_options(cruisn_${game} PRIVATE /DEBUG:NONE)
  endif()
endforeach()
set_target_properties(cruisn_launcher PROPERTIES OUTPUT_NAME "MidV Recomp Launcher")
set_target_properties(cruisn_usa PROPERTIES OUTPUT_NAME "Cruis'n USA")
set_target_properties(cruisn_world PROPERTIES OUTPUT_NAME "Cruis'n World")
set_target_properties(cruisn_offroad PROPERTIES OUTPUT_NAME "Off Road Challenge")
set_target_properties(cruisn_exotica PROPERTIES OUTPUT_NAME "Cruis'n Exotica")
set_target_properties(cruisn_calspeed PROPERTIES OUTPUT_NAME "California Speed")

# Every build puts the package into ONE folder, always the same one: RELEASE in the main folder of the repository (the
# main checkout, also when the build runs in a worktree). It holds what is handed out - the program and the four starters, SDL3.dll, the recompiled
# modules, the two documents and recomplauncher.json - and nothing else: whatever an earlier build or a test left there is removed
# (bundle.cmake), except what a player's own use of it writes (midvunit.ini, nvram/, textures/) and the player's own roms/ folder, which is never touched.
# bin/<config>/ in the build tree keeps the development tools, symbols and test output. The profiling build is not copied.
execute_process(COMMAND git rev-parse --path-format=absolute --git-common-dir WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                OUTPUT_VARIABLE cruisn_git_dir OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(cruisn_git_dir)
  get_filename_component(cruisn_main_dir "${cruisn_git_dir}" DIRECTORY)
else()
  get_filename_component(cruisn_main_dir "${CMAKE_SOURCE_DIR}" DIRECTORY)
endif()
# (not a cache setting: a worktree build once kept its own RELEASE from an old cache, and the user wants the package
# in the main folder's RELEASE always, 12 December 2026)
unset(CRUISN_RELEASE_DIR CACHE)
set(CRUISN_RELEASE_DIR "${cruisn_main_dir}/RELEASE")
set(CRUISN_RELEASE_DIRS "${CRUISN_RELEASE_DIR}")
# CRUISN_BUNDLE_COMPILER: also what a game program needs to make a module itself (the headless machine, the cores'
# sources, Zig: about 320 MB). Not needed with the modules beside the programs.
option(CRUISN_BUNDLE_COMPILER "put the recompiler and Zig beside the programs (a program then makes a missing module itself)" OFF)
if(NOT C3X_PROFILE)
  string(REPLACE ";" "|" module_list "${CRUISN_MODULE_FILES}")
  foreach(dir IN LISTS CRUISN_RELEASE_DIRS)
    list(APPEND bundle_cmds COMMAND ${CMAKE_COMMAND} -DDST=${dir} -DFRESH=ON -DSRC=${CMAKE_SOURCE_DIR}/src "-DMODULE_LIST=${module_list}"
         -DCOMPILER=${CRUISN_BUNDLE_COMPILER} -DZIG=${CMAKE_SOURCE_DIR}/third_party/zig -DHEADLESS=$<TARGET_FILE:cruisn_headless>
         -P ${CMAKE_SOURCE_DIR}/tools/recomp/bundle.cmake)
  endforeach()
  add_custom_target(cruisn_bundle ALL ${bundle_cmds} DEPENDS cruisn_headless ${CRUISN_MODULE_FILES} VERBATIM)
  if(TARGET cruisn_modules)
    add_dependencies(cruisn_bundle cruisn_modules)
  endif()
endif()
if(NOT C3X_PROFILE)
  foreach(dir IN LISTS CRUISN_RELEASE_DIRS)
    foreach(game IN ITEMS launcher usa world offroad exotica calspeed)
      add_custom_command(TARGET cruisn_${game} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${dir}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:cruisn_${game}>" "${dir}/"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/third_party/SDL3/bin/SDL3.dll" "${dir}/"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/docs/release/README.txt" "${CMAKE_SOURCE_DIR}/docs/release/LICENSES.txt" "${dir}/"
        # (RecompLauncher's description of the package, at its top beside the programs: ../recomplauncher.json)
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/../recomplauncher.json" "${dir}/"
        VERBATIM)
    endforeach()
  endforeach()
endif()

endif()   # (WIN32: the package)

# The Android game program (src/main_android.cpp; ports/android/build.sh makes the APK): a NativeActivity's library
if(ANDROID)
  set(glue ${ANDROID_NDK}/sources/android/native_app_glue)
  add_library(midv_android SHARED src/main_android.cpp ${glue}/android_native_app_glue.c)
  set_target_properties(midv_android PROPERTIES OUTPUT_NAME midv)
  target_include_directories(midv_android PRIVATE ${glue})
  target_link_libraries(midv_android PRIVATE machine machine_zeus2 android log EGL GLESv3 aaudio)
  target_link_options(midv_android PRIVATE -u ANativeActivity_onCreate)
endif()

# The game program everywhere but Windows (src/main_sdl.cpp): SDL3 for the window, sound and controls. SDL3 is the
# system's (Homebrew's on macOS; the Android build brings its own).
if(NOT WIN32 AND NOT ANDROID)
  find_package(SDL3 CONFIG)
  if(SDL3_FOUND)
    add_executable(midv src/main_sdl.cpp)
    target_link_libraries(midv PRIVATE machine machine_zeus2 machine_seattle SDL3::SDL3)
  else()
    message(STATUS "SDL3 not found: no game program (midv), only the headless tools")
  endif()
endif()

# the recompiled modules (tools/recomp/recompile.cmake): on Windows Zig makes DLLs, elsewhere the system's compiler
# shared libraries
include(tools/recomp/recompile.cmake)

add_library(cpu_adsp STATIC src/cpu/adsp2100/adsp2100.cpp src/cpu/adsp2100/adsp2100_recomp.cpp)
target_include_directories(cpu_adsp PUBLIC src)
target_link_libraries(cpu_adsp PUBLIC platform_os)

# development tool: the replay's pictures against MAME's (tools/mamecmp/compare.sh; exact.py without Python packages)
add_executable(mamecmp_exact tools/mamecmp/exact.cpp)
target_link_libraries(mamecmp_exact PRIVATE machine)   # (png_io)

# development tool: disassembles the game ROM to find patch sites
add_executable(romdis tools/romdis/romdis.cpp src/cpu/tms320c3x/tms320c3x_dasm.cpp)
target_include_directories(romdis PRIVATE tools/romdis/stub)
target_link_libraries(romdis PRIVATE miniz)
