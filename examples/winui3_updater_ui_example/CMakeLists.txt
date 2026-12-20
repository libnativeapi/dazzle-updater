cmake_minimum_required(VERSION 3.10)
project(winui3_updater_example LANGUAGES C CXX)

# Only the example's private build of the binding includes the preview bridge.
add_subdirectory("../../bindings/csharp" binding)
target_sources(dazzle_updater PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/preview_bridge.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../core/examples/updater_ui_example/preview.cpp")
