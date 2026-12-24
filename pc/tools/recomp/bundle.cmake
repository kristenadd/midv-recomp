# Puts what belongs beside the programs into a release folder (cmake -P, from CMakeLists.txt):
#   DST/modules/<version>.dll           the recompiled modules (MODULE_LIST: the files, "|" between them; the games' programs, made from the ROMs)
#   DST/compiler/...                    only with COMPILER set: what a game program needs to make a module itself -
#                                       the headless machine (HEADLESS), the processor cores' sources (SRC) and Zig (ZIG,
#                                       without what other systems need; copied only when it is not there yet)
# A folder DST/compiler that an earlier build put there is left alone when COMPILER is not set.
string(REPLACE "|" ";" MODULES "${MODULE_LIST}")
# FRESH: the folder holds the package and nothing else. What is not part of it is removed - other programs, logs,
# screenshots, modules of versions no longer made - except what a player's use writes: midvunit.ini (cruisn.ini before), nvram, textures -
# and what the player has put there: the roms folder (never removed) and an archive of the package.
if(FRESH AND IS_DIRECTORY "${DST}")
  set(keep "MidV Recomp Launcher.exe" "Cruis'n USA.exe" "Cruis'n World.exe" "Off Road Challenge.exe" "Cruis'n Exotica.exe" "SDL3.dll" "README.txt" "LICENSES.txt" "recomplauncher.json"
           "modules" "midvunit.ini" "midvunit.ini.bak" "cruisn.ini" "cruisn.ini.bak" "nvram" "textures" "roms" "RELEASE.7z")
  if(COMPILER)
    list(APPEND keep "compiler" "recomp")
  endif()
  file(GLOB entries RELATIVE "${DST}" "${DST}/*")
  foreach(e IN LISTS entries)
    if(NOT e IN_LIST keep AND NOT e MATCHES "\\.(7z|zip|rar)$")   # (archives are the player's own: never removed)
      message(STATUS "RELEASE: removing ${e}")
      file(REMOVE_RECURSE "${DST}/${e}")
    endif()
  endforeach()
  set(wanted "")
  foreach(m IN LISTS MODULES)
    get_filename_component(name "${m}" NAME)
    list(APPEND wanted "${name}")
  endforeach()
  file(GLOB have RELATIVE "${DST}/modules" "${DST}/modules/*")
  foreach(e IN LISTS have)
    if(wanted AND NOT e IN_LIST wanted)
      file(REMOVE_RECURSE "${DST}/modules/${e}")
    endif()
  endforeach()
endif()
if(MODULES)
  file(MAKE_DIRECTORY "${DST}/modules")
  foreach(m IN LISTS MODULES)
    if(EXISTS "${m}")
      get_filename_component(name "${m}" NAME)
      file(COPY_FILE "${m}" "${DST}/modules/${name}" ONLY_IF_DIFFERENT)
    endif()
  endforeach()
endif()
if(COMPILER)
  file(MAKE_DIRECTORY "${DST}/compiler")
  file(COPY_FILE "${HEADLESS}" "${DST}/compiler/cruisn_recompile.exe" ONLY_IF_DIFFERENT)
  foreach(f compat/emu_compat.h compat/cruisn_rc_host.h compat/cruisn_rc_module.cpp
            cpu/tms320c3x/tms320c3x.h cpu/tms320c3x/tms320c3x.cpp cpu/tms320c3x/320c3x_ops.ipp cpu/tms320c3x/c3x_fastfp.h cpu/tms320c3x/c3x_recomp_registry.h
            cpu/adsp2100/adsp2100.h cpu/adsp2100/adsp2100.cpp cpu/adsp2100/2100ops.hxx cpu/adsp2100/adsp2100_jit.hxx cpu/adsp2100/adsp_recomp_registry.h
            cpu/mips3/mips3.h cpu/mips3/mips3_ops.h cpu/mips3/mips3_recomp_registry.h cpu/mips3/mips3_rc_bridge.h emu/mame_sched.h)
    get_filename_component(d "${DST}/compiler/src/${f}" DIRECTORY)
    file(MAKE_DIRECTORY "${d}")
    file(COPY_FILE "${SRC}/${f}" "${DST}/compiler/src/${f}" ONLY_IF_DIFFERENT)
  endforeach()
  if(EXISTS "${ZIG}/zig.exe" AND NOT EXISTS "${DST}/compiler/zig/zig.exe")
    message(STATUS "Copying the compiler to ${DST}/compiler/zig")
    file(COPY "${ZIG}/" DESTINATION "${DST}/compiler/zig"
         PATTERN "doc" EXCLUDE
         PATTERN "lib/libtsan" EXCLUDE
         REGEX "lib/libc/(darwin|freebsd|glibc|musl|netbsd|openbsd|wasi)$" EXCLUDE
         REGEX "lib/libc/include/[^/]+$" EXCLUDE)
    # (the one header folder of the libc that Windows needs, which the rule above left out)
    file(COPY "${ZIG}/lib/libc/include/any-windows-any" DESTINATION "${DST}/compiler/zig/lib/libc/include")
  endif()
endif()
