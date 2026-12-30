# Packaged games: the packager and the player program (tools/xenon_package,
# tools/xenon_player), which only a full Xenon tree builds.
if(XENON_BUILD_TESTS AND TARGET xenon-package)
  # Named as the packager looks for it, so in a folder of its own.
  add_executable(xenon_fake_runtime_host fake_runtime_host.cpp)
  target_include_directories(xenon_fake_runtime_host PRIVATE
    "${XENON_SOURCE_DIR}/include" "${XENON_SOURCE_DIR}/tools")
  set_target_properties(xenon_fake_runtime_host PROPERTIES
    OUTPUT_NAME xenon_runtime_host
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fake_runtime")
  add_library(xenon_fake_game_module MODULE fake_game_module.cpp)

  add_executable(xenon_package_tests package_tests.cpp)
  target_link_libraries(xenon_package_tests PRIVATE xenon_package)
  target_compile_definitions(xenon_package_tests PRIVATE
    XENON_PACKAGE_PATH="$<TARGET_FILE:xenon-package>"
    XENON_PLAYER_PATH="$<TARGET_FILE:xenon-player>"
    XENON_FAKE_HOST_PATH="$<TARGET_FILE:xenon_fake_runtime_host>"
    XENON_FAKE_MODULE_PATH="$<TARGET_FILE:xenon_fake_game_module>")
  add_dependencies(xenon_package_tests
    xenon-package xenon-player xenon_fake_runtime_host xenon_fake_game_module)
  xenon_enable_test_asserts(xenon_package_tests)
  add_test(NAME xenon_package_tests COMMAND xenon_package_tests)

  add_executable(xenon_player_tests player_tests.cpp)
  target_link_libraries(xenon_player_tests PRIVATE xenon_player)
  if(MSVC)
    # Linked with the player's code, which carries its own C++ runtime.
    set_target_properties(xenon_player_tests PROPERTIES
      MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  endif()
  xenon_enable_test_asserts(xenon_player_tests)
  add_test(NAME xenon_player_tests COMMAND xenon_player_tests)
endif()
