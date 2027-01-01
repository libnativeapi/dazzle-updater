cmake_minimum_required(VERSION 3.10)

project(dazzle_updater_tests LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# The state machine, its content and its wording are part of the library either way, so
# their tests run in both builds. The Markdown renderer is compiled only with the windows
# (see ../src/CMakeLists.txt), so its test goes with it.
set(DAZZLE_TEST_SOURCES
  test_support.cpp
  version_test.cpp
  release_index_parse_test.cpp
  updater_ui_test.cpp
  ../examples/updater_ui_example/preview.cpp
  updater_ui_content_test.cpp
)
if(NOT DAZZLE_STORE_ONLY)
  list(APPEND DAZZLE_TEST_SOURCES ed25519_test.cpp updater_test.cpp)
endif()
if(DAZZLE_WITH_UPDATER_UI)
  list(APPEND DAZZLE_TEST_SOURCES markdown_test.cpp)
endif()
if(NOT DAZZLE_STORE_ONLY AND (APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32))
  list(APPEND DAZZLE_TEST_SOURCES update_cache_multiprocess_test.cpp)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND DAZZLE_WITH_UPDATER_UI)
  enable_language(OBJCXX)
  list(APPEND DAZZLE_TEST_SOURCES updater_ui_preferences_macos_test.mm)
endif()
if(WIN32 AND DAZZLE_WITH_UPDATER_UI)
  list(APPEND DAZZLE_TEST_SOURCES updater_ui_preferences_windows_test.cpp)
endif()

add_executable(dazzle_updater_tests ${DAZZLE_TEST_SOURCES})

target_link_libraries(dazzle_updater_tests PRIVATE dazzle_updater)

if(NOT DAZZLE_STORE_ONLY AND (APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32))
  add_executable(update_cache_lock_helper update_cache_lock_helper.cpp)
  target_link_libraries(update_cache_lock_helper PRIVATE dazzle_updater)
  add_dependencies(dazzle_updater_tests update_cache_lock_helper)
  target_compile_definitions(dazzle_updater_tests PRIVATE
    DAZZLE_CACHE_LOCK_HELPER_PATH="$<TARGET_FILE:update_cache_lock_helper>")
endif()

if(WIN32 AND DAZZLE_WITH_UPDATER_UI)
  # Separate helper binary copied under unique temporary executable names by the Windows
  # preferences test to verify cross-process persistence and per-application isolation.
  add_executable(updater_ui_preferences_windows_helper updater_ui_preferences_windows_helper.cpp)
  target_link_libraries(updater_ui_preferences_windows_helper PRIVATE dazzle_updater)
  add_dependencies(dazzle_updater_tests updater_ui_preferences_windows_helper)
  target_compile_definitions(dazzle_updater_tests PRIVATE
    DAZZLE_WIN_PREFS_HELPER_PATH="$<TARGET_FILE:updater_ui_preferences_windows_helper>")
endif()

# An independent Swift process per store, with only the signing evidence substituted
# at link time. The standalone core checkout need not include the Swift workspace.
set(APPLE_STORE_SWIFT_TEST "${CMAKE_CURRENT_SOURCE_DIR}/../../bindings/swift/Tests/AppleStore/test.sh")
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND NOT DAZZLE_BUILD_SHARED AND EXISTS "${APPLE_STORE_SWIFT_TEST}")
  add_test(NAME dazzle_updater_apple_store_swift
    COMMAND sh "${APPLE_STORE_SWIFT_TEST}" "$<TARGET_FILE:dazzle_updater>")
endif()

if(DAZZLE_STORE_ONLY)
  target_compile_definitions(dazzle_updater_tests PRIVATE DAZZLE_STORE_ONLY=1)
  add_test(NAME dazzle_updater_store_binary
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/check_store_binary.sh" "$<TARGET_FILE:dazzle_updater>")
  add_test(NAME dazzle_updater_tests
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/macos_store_server.py" "$<TARGET_FILE:dazzle_updater_tests>")
  set_tests_properties(dazzle_updater_tests PROPERTIES TIMEOUT 60)
  return() # No signer or install tests in this configuration.
endif()

add_test(NAME dazzle_updater_tests COMMAND dazzle_updater_tests)

if(TARGET dazzle_updater_cli)
  find_package(Python3 COMPONENTS Interpreter QUIET)
  if(Python3_EXECUTABLE)
    set(DAZZLE_CLI_TEST_PYTHON "${Python3_EXECUTABLE}")
  else()
    set(DAZZLE_CLI_TEST_PYTHON "python3")
  endif()
  add_test(NAME dazzle_updater_cli_tests
    COMMAND "${DAZZLE_CLI_TEST_PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/cli_test.py"
            "$<TARGET_FILE:dazzle_updater_cli>"
            "$<$<TARGET_EXISTS:updater_example>:$<TARGET_FILE:updater_example>>")
  set_tests_properties(dazzle_updater_cli_tests PROPERTIES TIMEOUT 120)
endif()

# A stand-in for the `dazzle_updater sign` command specs/updater.md plans: it signs a package the
# way a release would, with the same Monocypher build the library verifies with. Both
# end-to-end install tests need it.
if(APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_executable(fixture_signer fixture_signer.cpp)
  target_link_libraries(fixture_signer PRIVATE dazzle_updater)
endif()

if(APPLE)
  # The end-to-end install test builds, replaces and relaunches application bundles, so
  # it is opt-in: ctest -R dazzle_updater_macos_install_e2e
  add_test(NAME dazzle_updater_macos_install_e2e
    COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/macos_install_e2e.sh"
            "$<TARGET_FILE:updater_example>" "$<TARGET_FILE:fixture_signer>")
  set_tests_properties(dazzle_updater_macos_install_e2e PROPERTIES LABELS "e2e" TIMEOUT 180)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # The Linux one replaces an application directory in place and starts it again; also
  # opt-in: ctest -R dazzle_updater_linux_install_e2e
  add_test(NAME dazzle_updater_linux_install_e2e
    COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/linux_install_e2e.sh"
            "$<$<TARGET_EXISTS:updater_example>:$<TARGET_FILE:updater_example>>"
            "$<TARGET_FILE:fixture_signer>")
  set_tests_properties(dazzle_updater_linux_install_e2e PROPERTIES LABELS "e2e" TIMEOUT 180)
endif()
