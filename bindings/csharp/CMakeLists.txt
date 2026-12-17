cmake_minimum_required(VERSION 3.10)
project(dazzle_updater_csharp LANGUAGES C CXX)

set(DAZZLE_BUILD_SHARED ON CACHE BOOL "Build the C# binding's native library" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "Build core tests" FORCE)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../core" core)

# Give MSBuild one output directory for single- and multi-config generators.
set_target_properties(dazzle_updater PROPERTIES
    OUTPUT_NAME "DazzleUpdater.Native"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib/$<0:>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib/$<0:>"
)
if(WIN32)
    set_target_properties(dazzle_updater PROPERTIES PREFIX "")
endif()
