cmake_minimum_required(VERSION 3.22)
project(QuestWarp VERSION 0.2.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT ANDROID)
  message(FATAL_ERROR "Use scripts/build.py; the PC tests are 'cargo test' in core/")
endif()
# scripts/build.py builds the core with cargo beforehand.
if(NOT EXISTS "${QW_CORE_LIBRARY}")
  message(FATAL_ERROR "libwarp_core.a is missing: use scripts/build.py")
endif()

file(TO_CMAKE_PATH "${QW_DEPENDENCY_ROOT}" QW_DEPENDENCY_ROOT)
set(COMPILE_ID quest-warp)
set(EXTERN_DIR "${QW_DEPENDENCY_ROOT}/extern")
set(SHARED_DIR "${QW_DEPENDENCY_ROOT}/shared")
function(recurse_files output)
  file(GLOB_RECURSE found CONFIGURE_DEPENDS ${ARGN})
  list(FILTER found EXCLUDE REGEX "[.]debug[.]so$")
  set(${output} ${found} PARENT_SCOPE)
endfunction()

# The network part. It goes with the libraries, which the loader opens before any mod.
add_library(quest-warp-core SHARED src/core.cpp)
set_property(TARGET quest-warp-core PROPERTY CXX_STANDARD ${QW_CPP_STANDARD})
target_include_directories(quest-warp-core PRIVATE include)
target_compile_options(quest-warp-core PRIVATE -fvisibility=hidden)
target_link_libraries(quest-warp-core PRIVATE "${QW_CORE_LIBRARY}" log dl m)
target_link_options(quest-warp-core PRIVATE -Wl,--as-needed -Wl,--no-undefined
  "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/core.exports"
  -Wl,-z,max-page-size=16384 -Wl,-z,relro,-z,now)
# Nothing inside this library calls these: the linker would not take them from the Rust archive on its own.
foreach(name qw_set_enabled qw_set_fallback qw_set_kill_switch qw_register qw_test qw_status)
  target_link_options(quest-warp-core PRIVATE "-Wl,-u,${name}")
endforeach()

# The menu.
add_library(${COMPILE_ID} SHARED src/mod.cpp vendor/bsquest-common/update_notice.cpp)
set_property(TARGET ${COMPILE_ID} PROPERTY CXX_STANDARD ${QW_CPP_STANDARD})
target_include_directories(${COMPILE_ID} PRIVATE include)
target_compile_definitions(${COMPILE_ID} PRIVATE QW_VERSION="${PROJECT_VERSION}"
  QW_GAME_GENERATION=${QW_GAME_GENERATION} QW_GAME_VERSION="${QW_GAME_VERSION}")
target_compile_options(${COMPILE_ID} PRIVATE -fdeclspec -fvisibility=hidden)
target_link_libraries(${COMPILE_ID} PRIVATE quest-warp-core log)
target_link_options(${COMPILE_ID} PRIVATE -Wl,--as-needed -Wl,--no-undefined -Wl,--exclude-libs,ALL
  -Wl,-z,max-page-size=16384 -Wl,-z,relro,-z,now)
include("${QW_DEPENDENCY_ROOT}/extern.cmake")
