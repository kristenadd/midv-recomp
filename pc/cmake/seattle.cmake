# The Atari / Midway Seattle board (California Speed): MIPS R5000, GT64010, IDE disk, Voodoo 1, DCS2, I/O ASIC.
add_library(cpu_mips3 STATIC src/cpu/mips3/mips3.cpp src/cpu/mips3/mips3_dasm.cpp src/cpu/mips3/mips3_recomp.cpp src/cpu/mips3/mips3_recomp_lean.cpp)
target_include_directories(cpu_mips3 PUBLIC src)
target_link_libraries(cpu_mips3 PUBLIC machine)   # (mame_sched)

add_library(machine_seattle STATIC src/machine/seattle.cpp src/machine/seattle_telemetry.cpp)
target_include_directories(machine_seattle PUBLIC src)
target_link_libraries(machine_seattle PUBLIC machine cpu_mips3 voodoo1 pci_ide chd miniz)

# headless runner: pictures as PNG, no window
add_executable(calspeed_headless src/main_seattle_headless.cpp src/input/ffb_modern.cpp src/machine/seattle_telemetry.cpp)
target_link_libraries(calspeed_headless PRIVATE machine_seattle)
