# The modules that come with the programs: the games' programs recompiled from the ROMs (see README.md beside this file).
#
#   CRUISN_ROMS       the folder with crusnusa.zip, crusnwld.zip, offroadc.zip and crusnexo.zip (MAME sets:
#                     merged, non-merged or split), and calspeed.zip with its disk in MAME's layout, calspeed/calspeed.chd
#   CRUISN_MODULES    the versions a module is made for: the ones the game programs offer
#
# With CRUISN_ROMS set and Zig in third_party/zig, every build makes build/modules/<version>.dll (the headless tool runs
# the version from the ROMs and writes its code as C++, Zig compiles it: cruisn_mkmodule) and the package step puts them
# beside the programs (bundle.cmake). A module is made again when the headless tool or the processor cores change: it
# belongs to one build of the program. Without ROMs or without Zig nothing is made, and a program without its module
# translates the code when the ROMs are loaded.
set(CRUISN_ROMS "" CACHE PATH "folder with crusnusa.zip / crusnwld.zip / offroadc.zip / crusnexo.zip / calspeed.zip (+ calspeed/calspeed.chd): the modules that come with the programs are recompiled from them")
set(CRUISN_MODULES "4.5;world-2.4;world-2.5;world-1.3;offroad-1.63;exotica-2.4;calspeed-2.1a" CACHE STRING "versions a recompiled module is made for")
set(CRUISN_ZIG "${CMAKE_SOURCE_DIR}/third_party/zig/zig.exe")
set(CRUISN_MODULE_FILES "")
# (not Windows: the module is made by the compiler this build uses, as a shared library; CRUISN_MODULE_TARGET_FLAGS for a
#  cross build - Android's target and sysroot)
set(CRUISN_MODULE_TARGET_FLAGS "" CACHE STRING "extra flags for compiling and linking a recompiled module (not Windows)")
if(WIN32)
  set(module_ext dll)
  add_executable(cruisn_mkmodule tools/recomp/mkmodule.cpp src/platform/recomp_make.cpp)
  set(have_module_compiler FALSE)
  if(EXISTS "${CRUISN_ZIG}")
    set(have_module_compiler TRUE)
  endif()
  set(module_compiler_args --zig ${CRUISN_ZIG})
else()
  if(APPLE)
    set(module_ext dylib)
  else()
    set(module_ext so)
  endif()
  add_executable(cruisn_mkmodule tools/recomp/mkmodule.cpp src/platform/recomp_make_posix.cpp)
  set(have_module_compiler TRUE)
  set(module_compiler_args --compiler ${CMAKE_CXX_COMPILER})
  if(CRUISN_MODULE_TARGET_FLAGS)
    list(APPEND module_compiler_args --target-flags "${CRUISN_MODULE_TARGET_FLAGS}")
  endif()
endif()
target_include_directories(cruisn_mkmodule PRIVATE src)

if(CRUISN_ROMS AND have_module_compiler)
  set(module_dir ${CMAKE_BINARY_DIR}/modules)
  file(MAKE_DIRECTORY ${module_dir})
  foreach(v IN LISTS CRUISN_MODULES)
    # (Cruis'n Exotica is the Zeus 2 board: its own headless tool runs the program, src/main_zeus2_headless.cpp)
    set(generator cruisn_headless)
    set(generator_sources "")
    # (California Speed is the Seattle board, a MIPS CPU: src/main_seattle_headless.cpp, src/cpu/mips3/mips3_recomp.cpp; the
    #  game's program comes from the disk, calspeed/calspeed.chd beside the zip)
    set(extra_depends "")
    if(v MATCHES "^calspeed")
      set(zip "${CRUISN_ROMS}/calspeed.zip")
      set(generator calspeed_headless)
      set(generator_sources src/machine/seattle.cpp src/machine/seattle.h src/audio/dcs2.cpp src/audio/dcs2.h
                            src/emu/mame_sched.cpp src/emu/mame_sched.h src/machine/pci_ide.cpp src/machine/chd_reader.cpp
                            src/cpu/mips3/mips3.cpp src/cpu/mips3/mips3_recomp.cpp)
      set(extra_depends src/cpu/mips3/mips3.h src/cpu/mips3/mips3_ops.h src/cpu/mips3/mips3_recomp_registry.h src/cpu/mips3/mips3_rc_bridge.h)
    elseif(v MATCHES "^exotica")
      set(zip "${CRUISN_ROMS}/crusnexo.zip")
      set(generator exotica_headless)
      set(generator_sources src/machine/midzeus2.cpp src/machine/midzeus2.h src/video/zeus2.cpp src/video/zeus2.h
                            src/audio/dcs2.cpp src/audio/dcs2.h src/emu/mame_sched.cpp src/emu/mame_sched.h)
    elseif(v MATCHES "^world")
      set(zip "${CRUISN_ROMS}/crusnwld.zip")
    elseif(v MATCHES "^offroad")
      set(zip "${CRUISN_ROMS}/offroadc.zip")
    else()
      set(zip "${CRUISN_ROMS}/crusnusa.zip")
    endif()
    add_custom_command(OUTPUT ${module_dir}/${v}.${module_ext}
      COMMAND cruisn_mkmodule --generator $<TARGET_FILE:${generator}> ${module_compiler_args} --src ${CMAKE_SOURCE_DIR}/src
              --rom ${zip} --ver ${v} --out ${module_dir}/${v}.${module_ext} --work ${module_dir}/work-${v} --cache ${module_dir}/zig-cache
      DEPENDS ${generator} cruisn_mkmodule ${generator_sources} src/compat/cruisn_rc_module.cpp src/compat/cruisn_rc_host.h src/compat/emu_compat.h src/platform/recomp_make_posix.cpp
              src/cpu/tms320c3x/320c3x_ops.ipp src/cpu/tms320c3x/tms320c3x.cpp src/cpu/tms320c3x/tms320c3x.h
              src/cpu/adsp2100/adsp2100.cpp src/cpu/adsp2100/adsp2100.h src/cpu/adsp2100/2100ops.hxx src/cpu/adsp2100/adsp2100_jit.hxx
              ${extra_depends}
      COMMENT "Recompiling the program of version ${v} from ${zip}"
      VERBATIM)
    list(APPEND CRUISN_MODULE_FILES ${module_dir}/${v}.${module_ext})
  endforeach()
  add_custom_target(cruisn_modules ALL DEPENDS ${CRUISN_MODULE_FILES})
  message(STATUS "Recompiled modules: ${CRUISN_MODULES} from ${CRUISN_ROMS}")
elseif(CRUISN_ROMS)
  message(WARNING "CRUISN_ROMS is set, but there is no Zig in third_party/zig: no recompiled modules are made")
endif()
