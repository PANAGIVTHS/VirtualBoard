cmake_minimum_required(VERSION 3.16)
project(vboard VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

option(VBOARD_BUILD_TESTS "Build unit tests" ON)

find_package(SDL2 REQUIRED CONFIG)
find_package(Threads REQUIRED)

# Install layout: bin/vboard, lib/libvboard_rt.so, share/vboard/{boards,primitives,include}
include(GNUInstallDirs)
set(CMAKE_INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
if(APPLE)
  set(CMAKE_INSTALL_RPATH "@loader_path/../${CMAKE_INSTALL_LIBDIR}")
endif()
set(CMAKE_INSTALL_RPATH_USE_LINK_PATH ON)

set(VBOARD_RT_LIB_NAME "${CMAKE_SHARED_LIBRARY_PREFIX}vboard_rt${CMAKE_SHARED_LIBRARY_SUFFIX}")
configure_file(src/vboard_config.h.in ${CMAKE_CURRENT_BINARY_DIR}/generated/vboard_config.h @ONLY)

set(WARN $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wno-unused-parameter>)

# ---------------------------------------------------------------- core (wiring, project, build)
add_library(vboard_core STATIC
  src/common/util.cpp
  src/common/toml_impl.cpp
  src/wiring/wiring.cpp
  src/wiring/xdc.cpp
  src/wiring/board.cpp
  src/wiring/resolve.cpp
  src/gen/verilog_scan.cpp
  src/gen/project.cpp
  src/gen/build.cpp
  src/gen/build_cxxrtl.cpp)
target_include_directories(vboard_core PUBLIC src third_party/tomlplusplus ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_compile_options(vboard_core PRIVATE ${WARN})

# ---------------------------------------------------------------- runtime (linked into every simulator)
add_library(imgui STATIC
  third_party/imgui/imgui.cpp
  third_party/imgui/imgui_draw.cpp
  third_party/imgui/imgui_tables.cpp
  third_party/imgui/imgui_widgets.cpp
  third_party/imgui/backends/imgui_impl_sdl2.cpp
  third_party/imgui/backends/imgui_impl_sdlrenderer2.cpp)
target_include_directories(imgui PUBLIC third_party/imgui third_party/imgui/backends)
target_link_libraries(imgui PUBLIC SDL2::SDL2)

add_library(vboard_rt SHARED
  src/runtime/pins.cpp
  src/runtime/clockgen.cpp
  src/runtime/sim.cpp
  src/runtime/sim_main.cpp
  src/periph/vga.cpp
  src/periph/io.cpp
  src/ui/ui.cpp
  src/ui/png.cpp)
target_include_directories(vboard_rt PRIVATE src third_party/stb)
target_link_libraries(vboard_rt PRIVATE vboard_core imgui SDL2::SDL2 Threads::Threads)
target_compile_options(vboard_rt PRIVATE ${WARN})

# ---------------------------------------------------------------- CLI
add_executable(vboard src/cli/main.cpp)
target_link_libraries(vboard PRIVATE vboard_core)
target_compile_options(vboard PRIVATE ${WARN})
add_dependencies(vboard vboard_rt)

install(TARGETS vboard RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(TARGETS vboard_rt LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY boards/ DESTINATION ${CMAKE_INSTALL_DATADIR}/vboard/boards)
install(DIRECTORY primitives/ DESTINATION ${CMAKE_INSTALL_DATADIR}/vboard/primitives)
install(FILES src/runtime/model.h src/runtime/glue_support.h DESTINATION ${CMAKE_INSTALL_DATADIR}/vboard/include/runtime)

# ---------------------------------------------------------------- tests
if(VBOARD_BUILD_TESTS)
  enable_testing()
  add_executable(vboard_unit_tests tests/unit_tests.cpp src/periph/vga.cpp src/runtime/pins.cpp)
  target_include_directories(vboard_unit_tests PRIVATE src)
  target_link_libraries(vboard_unit_tests PRIVATE vboard_core)
  add_test(NAME unit COMMAND vboard_unit_tests)
  add_test(NAME golden
    COMMAND ${CMAKE_COMMAND} -E env VBOARD_CACHE=${CMAKE_CURRENT_BINARY_DIR}/test-cache
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/golden.sh $<TARGET_FILE:vboard> ${CMAKE_CURRENT_SOURCE_DIR})
  set_tests_properties(golden PROPERTIES TIMEOUT 900)
endif()
