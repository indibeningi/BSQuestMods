# include some defines automatically made by qpm
include(qpm_defines.cmake)
# Experimental compatible fork of upstream v1.1.26 (whose metadata still said 1.1.12).
set(MOD_VERSION "1.1.41")
include(${EXTERN_DIR}/includes/kaleb/shared/cmake/assets.cmake)

# override mod id
set(MOD_ID "SongCore")

# Enable link time optimization
# In my experience, this can be highly unstable but it nets a huge size optimization and likely performance
# However, the instability was seen using Android.mk/ndk-build builds. With Ninja + CMake, this problem seems to have been solved.
# As always, test thoroughly
# - Fern
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION TRUE)

cmake_minimum_required(VERSION 3.21)
project(${COMPILE_ID})

# export compile commands for significantly better intellisense
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# c++ standard
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED 20)

# define that stores the actual source directory
set(SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src)
set(INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/include)

# compile options used
add_compile_options(-frtti -fexceptions -fdeclspec -Wunknown-warning-option -fvisibility=hidden)
add_compile_options(-O3)
option(FAST_VERBOSE_LOGS "Enable per-map and per-cover diagnostic logs" OFF)
add_compile_definitions(FAST_VERBOSE_LOGS=$<BOOL:${FAST_VERBOSE_LOGS}>)
# compile definitions used
add_compile_definitions(VERSION=\"${MOD_VERSION}\")
add_compile_definitions(MOD_ID=\"${MOD_ID}\")

string(LENGTH "${CMAKE_CURRENT_LIST_DIR}/" FOLDER_LENGTH)
add_compile_definitions("PAPER_ROOT_FOLDER_LENGTH=${FOLDER_LENGTH}")

# recursively get all src files
RECURSE_FILES(cpp_file_list ${SOURCE_DIR}/*.cpp)
RECURSE_FILES(c_file_list ${SOURCE_DIR}/*.c)

RECURSE_FILES(inline_hook_c ${EXTERN_DIR}/includes/beatsaber-hook/shared/inline-hook/*.c)
RECURSE_FILES(inline_hook_cpp ${EXTERN_DIR}/includes/beatsaber-hook/shared/inline-hook/*.cpp)
# Preserve existing branch-stub pointer data when chaining hooks. QPM restore
# must never overwrite this tested, project-owned compatibility implementation.
list(FILTER inline_hook_cpp EXCLUDE REGEX "/And64InlineHook[.]cpp$")
list(APPEND inline_hook_cpp "${CMAKE_CURRENT_SOURCE_DIR}/vendor/bsquest-common/And64InlineHook.cpp")
list(APPEND cpp_file_list "${CMAKE_CURRENT_SOURCE_DIR}/vendor/bsquest-common/update_notice.cpp")

# add all src files to compile
add_library(
        ${COMPILE_ID}
        SHARED
        ${cpp_file_list}
        ${c_file_list}
        ${inline_hook_c}
        ${inline_hook_cpp}
)

# SHA-1 uses the ARMv8 crypto instructions present on every Quest.
set_source_files_properties(${SOURCE_DIR}/Utils/Sha1Neon.cpp PROPERTIES COMPILE_OPTIONS -march=armv8-a+crypto)

# Add any assets
add_assets(assets_${COMPILE_ID} STATIC ${CMAKE_CURRENT_LIST_DIR}/assets ${INCLUDE_DIR}/assets.hpp)

target_include_directories(${COMPILE_ID} PRIVATE .)

# add src dir as include dir
target_include_directories(${COMPILE_ID} PRIVATE ${SOURCE_DIR})
# add include dir as include dir
target_include_directories(${COMPILE_ID} PRIVATE ${INCLUDE_DIR} ${EXTERN_DIR}/includes/beatsaber-hook/shared/rapidjson/include)
# add shared dir as include dir
target_include_directories(${COMPILE_ID} PUBLIC ${SHARED_DIR})
# codegen includes
target_include_directories(${COMPILE_ID} PRIVATE ${EXTERN_DIR}/includes/${CODEGEN_ID}/include)


target_link_libraries(${COMPILE_ID} PRIVATE -llog)
target_link_libraries(${COMPILE_ID} PRIVATE assets_${COMPILE_ID})
# add extern stuff like libs and other includes
include(extern.cmake)

add_custom_command(TARGET ${COMPILE_ID} POST_BUILD
        COMMAND ${CMAKE_STRIP} -d --strip-all
        "lib${COMPILE_ID}.so" -o "stripped_lib${COMPILE_ID}.so"
        COMMENT "Strip debug symbols done on final binary.")

add_custom_command(TARGET ${COMPILE_ID} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory debug
        COMMENT "Make directory for debug symbols"
        )

add_custom_command(TARGET ${COMPILE_ID} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E rename lib${COMPILE_ID}.so debug/lib${COMPILE_ID}.so
        COMMENT "Rename the lib to debug_ since it has debug symbols"
        )

# strip debug symbols from the .so and all dependencies
add_custom_command(TARGET ${COMPILE_ID} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E rename stripped_lib${COMPILE_ID}.so lib${COMPILE_ID}.so
        COMMENT "Rename the stripped lib to regular"
        )
        foreach(so_file ${so_list})
        cmake_path(GET so_file FILENAME file)

        add_custom_command(TARGET ${COMPILE_ID} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy ${so_file} debug/${file}
                COMMENT "Copy so files for ndk stack"
        )

        add_custom_command(TARGET ${COMPILE_ID} POST_BUILD
                COMMAND ${CMAKE_STRIP} -g -S -d --strip-all ${so_file} -o ${file}
                COMMENT "Strip debug symbols from the dependencies")
        endforeach()

        foreach(a_file ${a_list})
        cmake_path(GET a_file FILENAME file)

        add_custom_command(TARGET ${COMPILE_ID} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy ${a_file} debug/${file}
        COMMENT "Copy a files for ndk stack")
        endforeach()

add_compile_definitions(SUPPORTED_GAME_VERSION="1.40.8")
target_link_options(${COMPILE_ID} PRIVATE -Wl,-z,relro,-z,now,-z,noexecstack -Wl,--build-id=sha1)

# Other mods load symbols from this library; see required-exports.txt.
add_custom_command(TARGET ${COMPILE_ID} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -DNM=${CMAKE_NM} -DLIBRARY=${CMAKE_CURRENT_BINARY_DIR}/lib${COMPILE_ID}.so
        -DREQUIRED=${CMAKE_CURRENT_SOURCE_DIR}/required-exports.txt -DALSO=SongCoreFast_ReadsCompressedMaps
        -P ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_exports.cmake
    VERBATIM)
