cmake_minimum_required(VERSION 3.10)

project(dazzle_updater_cli LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CORE_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../src")
set(CORE_THIRD_PARTY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party")

# Compile the pure, headless core modules (Ed25519/Monocypher, Version, StoreTarget,
# ReleaseIndex parser) directly so dazzle-updater works cleanly in CI on macOS, Linux,
# and Windows regardless of DAZZLE_BUILD_SHARED or DAZZLE_WITH_UPDATER_UI, with zero UI
# or HTTP framework dependencies.
add_executable(dazzle_updater_cli
  main.cpp
  crypto_cli.cpp
  index_ops.cpp
  "${CORE_SRC_DIR}/ed25519.cpp"
  "${CORE_SRC_DIR}/version.cpp"
  "${CORE_SRC_DIR}/store_target.cpp"
  "${CORE_SRC_DIR}/release_index_parse.cpp"
  "${CORE_SRC_DIR}/foundation/system_default.cpp"
  "${CORE_THIRD_PARTY_DIR}/monocypher/monocypher.c"
  "${CORE_THIRD_PARTY_DIR}/monocypher/monocypher-ed25519.c"
)

set_target_properties(dazzle_updater_cli PROPERTIES OUTPUT_NAME "dazzle-updater")
target_compile_features(dazzle_updater_cli PRIVATE cxx_std_17)
target_include_directories(dazzle_updater_cli PRIVATE
  "${CORE_SRC_DIR}"
  "${CORE_THIRD_PARTY_DIR}"
)

if(WIN32)
  # BCryptGenRandom for CSPRNG key generation on Windows.
  target_link_libraries(dazzle_updater_cli PRIVATE bcrypt)
endif()
