# California Speed's Voodoo 1 on the GPU (src/video/voodoo_gpu.*): the triangles the Voodoo draws handed to the video
# backend (OpenGL / Vulkan, src/video/*_backend.cpp) at the internal resolution, and the texture export / replacement
# (src/video/voodoo_texrepl.*). The backends themselves are compiled into the program that shows the picture.
add_library(voodoo_gpu STATIC src/video/voodoo_gpu.cpp src/video/voodoo_texrepl.cpp)
target_include_directories(voodoo_gpu PUBLIC src)
target_link_libraries(voodoo_gpu PUBLIC voodoo1 machine)   # (png_io: in machine)
target_compile_features(voodoo_gpu PUBLIC cxx_std_20)

# calspeed_headless --gpu (src/seattle_gpu_headless.*) draws with the backends in a window that is never shown, and the
# game program uses the class: both targets are made after this file (cmake/seattle.cmake, CMakeLists.txt), so they get
# it at the end of the configuration
function(voodoo_gpu_link_targets)
  if(TARGET calspeed_headless AND WIN32)
    target_sources(calspeed_headless PRIVATE src/seattle_gpu_headless.cpp src/video/gl_backend.cpp src/video/vk_backend.cpp
                src/video/bezel.cpp src/config/settings.cpp)
    target_link_libraries(calspeed_headless PRIVATE voodoo_gpu volk)
  elseif(TARGET calspeed_headless)
    # (no GPU backend off Windows yet: --gpu says so; the software picture is the Voodoo's own)
    target_sources(calspeed_headless PRIVATE src/seattle_gpu_headless_none.cpp)
    target_link_libraries(calspeed_headless PRIVATE voodoo_gpu)
  endif()
  if(TARGET cruisn_launcher)
    target_link_libraries(cruisn_launcher PRIVATE voodoo_gpu)
  endif()
endfunction()
cmake_language(DEFER DIRECTORY ${CMAKE_SOURCE_DIR} CALL voodoo_gpu_link_targets)
