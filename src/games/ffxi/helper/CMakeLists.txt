# Standalone 64-bit project. The ffxi addon is 32-bit only, so the root build cannot contain this target.
cmake_minimum_required(VERSION 3.27)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

project(renodx-ffxi-helper LANGUAGES CXX)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "The FFXI helper must be built with the x64 toolchain.")
endif()

add_executable(renodx-ffxi-helper WIN32 main.cpp)
target_compile_definitions(renodx-ffxi-helper PRIVATE NOMINMAX UNICODE _UNICODE)
target_compile_options(renodx-ffxi-helper PRIVATE /W3 /utf-8 /EHsc)
set(DLSS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../external/DLSS")
target_include_directories(renodx-ffxi-helper SYSTEM PRIVATE "${DLSS_DIR}/include")
target_include_directories(renodx-ffxi-helper SYSTEM PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/ffx/api/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/ffx/upscalers/include"
)
target_link_libraries(renodx-ffxi-helper PRIVATE
  d3d12
  d3dcompiler
  dxgi
  shell32
  "${DLSS_DIR}/lib/Windows_x86_64/x64/nvsdk_ngx_s$<$<CONFIG:Debug>:_dbg>.lib"
)
# The game folder holds a 32-bit dxgi.dll (ReShade), so load imported DLLs from System32 only.
target_link_options(renodx-ffxi-helper PRIVATE /DEPENDENTLOADFLAG:0x800)
