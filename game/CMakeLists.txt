# What is written by hand around the recompiled game: hooks, settings, overlays and saves. It is linked into one
# relocatable object; the app links it with the game code it generates from the player's disc.
cmake_minimum_required(VERSION 3.25)
project(game VERSION 1.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(ENGINE "${CMAKE_CURRENT_SOURCE_DIR}/../engine")
set(REXGLUE_ENABLE_TRACY OFF CACHE BOOL "" FORCE)
set(REX_OUTPUT_DIR "${CMAKE_BINARY_DIR}/out")
add_subdirectory("${ENGINE}" engine)

rexglue_cpu_flags(CPU_FLAGS)
add_compile_options(${CPU_FLAGS})
add_library(game_settings INTERFACE)
target_include_directories(game_settings INTERFACE src)
target_link_libraries(game_settings INTERFACE rex::sdk tomlplusplus)
target_compile_definitions(game_settings INTERFACE CRACKDOWN_PORT_VERSION="${PROJECT_VERSION}"
    CRACKDOWN_BUILD_CONFIG="$<CONFIG>" CRACKDOWN_RUNTIME_FINGERPRINT="unknown")

file(GLOB_RECURSE GAME_SOURCES CONFIGURE_DEPENDS src/*.cpp)
list(REMOVE_ITEM GAME_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/android_installer.cpp")
add_library(game OBJECT ${GAME_SOURCES})
target_link_libraries(game PRIVATE game_settings SDL3::SDL3-shared)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/out/game.o"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/out"
    COMMAND "${CMAKE_LINKER}" -m aarch64linux -r -o "${CMAKE_BINARY_DIR}/out/game.o" $<TARGET_OBJECTS:game>
    DEPENDS $<TARGET_OBJECTS:game> COMMAND_EXPAND_LISTS VERBATIM)
add_custom_target(game_object DEPENDS "${CMAKE_BINARY_DIR}/out/game.o")

# The menu's installer: checks and copies the game's files and prepares its shaders.
set(INSTALLER_SOURCES)
foreach(name android_installer content_fs content_install content_state dlc game_files install_ownership save_compat
        shader_package stfs title_update xdvdfs)
    list(APPEND INSTALLER_SOURCES src/${name}.cpp)
endforeach()
add_library(installer SHARED ${INSTALLER_SOURCES})
set_target_properties(installer PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/out")
target_link_libraries(installer PRIVATE game_settings log)
