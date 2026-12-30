# xenon-package turns a prepared game module into a zip or a single program
# for other people to play; xenon-player is the program inside it.
set(_miniz "${XENON_SOURCE_DIR}/launcher-next/native/third_party/miniz")
set(XENON_PACKAGE_MINIZ_SOURCES
  "${_miniz}/miniz.c" "${_miniz}/miniz_tdef.c" "${_miniz}/miniz_tinfl.c" "${_miniz}/miniz_zip.c")
# The project enables C++ only, and miniz is written to compile as either.
set_source_files_properties(${XENON_PACKAGE_MINIZ_SOURCES} PROPERTIES LANGUAGE CXX)
set_source_files_properties(${XENON_PACKAGE_MINIZ_SOURCES} PROPERTIES
  COMPILE_DEFINITIONS MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
if(MSVC)
  set_source_files_properties(${XENON_PACKAGE_MINIZ_SOURCES} PROPERTIES COMPILE_OPTIONS "/TP")
else()
  set_source_files_properties(${XENON_PACKAGE_MINIZ_SOURCES} PROPERTIES COMPILE_OPTIONS "-xc++")
endif()

add_library(xenon_package STATIC
  archive.cpp archive.hpp
  binaries.cpp binaries.hpp
  builder.cpp builder.hpp
  manifest.cpp manifest.hpp
  ${XENON_PACKAGE_MINIZ_SOURCES})
target_include_directories(xenon_package
  PUBLIC "${XENON_SOURCE_DIR}/tools"
  PRIVATE "${XENON_SOURCE_DIR}/launcher-next/native/third_party")
target_link_libraries(xenon_package PUBLIC xenon_recomp ${CMAKE_DL_LIBS})
target_compile_features(xenon_package PUBLIC cxx_std_20)
xenon_enable_warnings(xenon_package)

add_executable(xenon-package main.cpp)
target_link_libraries(xenon-package PRIVATE xenon_package)
xenon_enable_warnings(xenon-package)

# The player is a single file that starts on a PC without the Visual C++
# runtime, so that runtime is linked in. Everything it uses is therefore
# compiled for it: a program cannot mix the two kinds.
set(_player_sources
  archive.cpp
  manifest.cpp
  ../xenon_player/install.cpp
  ../xenon_player/library.cpp
  ../xenon_player/library.hpp
  ../xenon_player/player.cpp
  ../xenon_player/player.hpp
  "${XENON_SOURCE_DIR}/runtime_host/src/content_source.cpp"
  ${XENON_PACKAGE_MINIZ_SOURCES})
foreach(_library IN ITEMS xenon_filesystem xenon_xex)
  get_target_property(_folder ${_library} SOURCE_DIR)
  get_target_property(_files ${_library} SOURCES)
  foreach(_file IN LISTS _files)
    list(APPEND _player_sources "${_folder}/${_file}")
  endforeach()
endforeach()
add_library(xenon_player STATIC ${_player_sources})
target_include_directories(xenon_player
  PUBLIC "${XENON_SOURCE_DIR}/tools" "${XENON_SOURCE_DIR}/include"
  PRIVATE "${XENON_SOURCE_DIR}/src" "${XENON_SOURCE_DIR}/runtime_host/src"
          "${XENON_SOURCE_DIR}/launcher-next/native/third_party")
target_compile_features(xenon_player PUBLIC cxx_std_20)
xenon_enable_warnings(xenon_player)

add_executable(xenon-player ../xenon_player/main.cpp)
target_link_libraries(xenon-player PRIVATE xenon_player)
xenon_enable_warnings(xenon-player)
if(MSVC)
  set_target_properties(xenon_player xenon-player PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  # A window, not a console, when started by double-clicking.
  set_target_properties(xenon-player PROPERTIES WIN32_EXECUTABLE ON)
  target_link_options(xenon-player PRIVATE /ENTRY:mainCRTStartup)
  target_link_libraries(xenon-player PRIVATE shell32 user32)
endif()
