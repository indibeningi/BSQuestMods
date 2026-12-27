# include some defines automatically made by qpm
include(qpm_defines.cmake)
set(MOD_VERSION "1.6.3")

cmake_minimum_required(VERSION 3.21)
project(${COMPILE_ID})

# c++ standard
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED 20)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# define that stores the actual source directory
set(SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src)
set(INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/include)

# compile options used
add_compile_options(-frtti -fexceptions)
add_compile_options(-O3)
option(FAST_VERBOSE_LOGS "Enable per-map and per-cover diagnostic logs" OFF)
add_compile_definitions(FAST_VERBOSE_LOGS=$<BOOL:${FAST_VERBOSE_LOGS}>)

# compile definitions used
add_compile_definitions(VERSION=\"${MOD_VERSION}\")
add_compile_definitions(MOD_ID=\"${MOD_ID}\")

string(LENGTH "${CMAKE_CURRENT_LIST_DIR}/" FOLDER_LENGTH)
add_compile_definitions("PAPER_ROOT_FOLDER_LENGTH=${FOLDER_LENGTH}")

# recursively get all src files
recurse_files(cpp_file_list ${SOURCE_DIR}/*.cpp)
recurse_files(c_file_list ${SOURCE_DIR}/*.c)

recurse_files(inline_hook_c ${EXTERN_DIR}/includes/beatsaber-hook/shared/inline-hook/*.c)
recurse_files(inline_hook_cpp ${EXTERN_DIR}/includes/beatsaber-hook/shared/inline-hook/*.cpp)
list(FILTER inline_hook_cpp EXCLUDE REGEX "/And64InlineHook[.]cpp$")
list(APPEND inline_hook_cpp "${CMAKE_CURRENT_SOURCE_DIR}/vendor/bsquest-common/And64InlineHook.cpp")
list(APPEND cpp_file_list "${CMAKE_CURRENT_SOURCE_DIR}/vendor/bsquest-common/update_notice.cpp")

# add all src files to compile
add_library(
    ${COMPILE_ID} SHARED ${cpp_file_list} ${c_file_list} ${inline_hook_c} ${inline_hook_cpp}
)

# add include dir as include dir
target_include_directories(${COMPILE_ID} PRIVATE ${INCLUDE_DIR})

# add shared dir as include dir
target_include_directories(${COMPILE_ID} PUBLIC ${SHARED_DIR})

target_link_libraries(${COMPILE_ID} PRIVATE -llog)

# add extern stuff like libs and other includes
include(extern.cmake)

# include assets
include(extern/includes/metacore/shared/assets.cmake)

add_custom_command(
    TARGET ${COMPILE_ID}
    POST_BUILD
    COMMAND ${CMAKE_STRIP} -d --strip-all "lib${COMPILE_ID}.so" -o "stripped_lib${COMPILE_ID}.so"
    COMMENT "Strip debug symbols done on final binary."
)

add_custom_command(
    TARGET ${COMPILE_ID}
    POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory debug
    COMMENT "Rename the lib to debug_ since it has debug symbols"
)

add_custom_command(
    TARGET ${COMPILE_ID}
    POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E rename lib${COMPILE_ID}.so debug/lib${COMPILE_ID}.so
    COMMENT "Rename the lib to debug_ since it has debug symbols"
)

add_custom_command(
    TARGET ${COMPILE_ID}
    POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E rename stripped_lib${COMPILE_ID}.so lib${COMPILE_ID}.so
    COMMENT "Rename the stripped lib to regular"
)

add_compile_definitions(SUPPORTED_GAME_VERSION="1.40.8")
target_link_options(${COMPILE_ID} PRIVATE -Wl,-z,relro,-z,now,-z,noexecstack -Wl,--build-id=sha1)

# Work around the capitalized BSML include in upstream MetaCore on Linux.
if(NOT WIN32)
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/compat/BSML/shared/Helpers")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/compat/BSML/shared/Helpers/utilities.hpp" "#include <bsml/shared/Helpers/utilities.hpp>\n")
    target_include_directories(${COMPILE_ID} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/compat")
endif()
