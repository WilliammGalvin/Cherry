cmake_minimum_required(VERSION 3.28)

project(cherry
    VERSION 0.1.0
    DESCRIPTION "Cherry monorepo"
    LANGUAGES C CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(CTest)

include(cmake/options.cmake)

# dot.orchard (external): canonical .orchard parser/validator.
# Prefers the local checkout at ../dependencies/dotorchard so this branch
# builds offline; falls back to FetchContent from GitHub otherwise. A local
# checkout must match the pinned version (dotorchard v1.0.1); otherwise the
# build would silently use a different API than the FetchContent pin.
set(ORCHARD_DOT_BUILD_TESTS OFF CACHE BOOL "Build orchard-dot tests" FORCE)
set(ORCHARD_DOT_BUILD_TOOLS OFF CACHE BOOL "Build orchard-dot tools" FORCE)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../dependencies/dotorchard/CMakeLists.txt")
  file(STRINGS
    "${CMAKE_CURRENT_SOURCE_DIR}/../dependencies/dotorchard/include/orchard/dot/version.hpp"
    _dot_major_line REGEX "ORCHARD_DOT_VERSION_MAJOR[ \t]+[0-9]+")
  file(STRINGS
    "${CMAKE_CURRENT_SOURCE_DIR}/../dependencies/dotorchard/include/orchard/dot/version.hpp"
    _dot_minor_line REGEX "ORCHARD_DOT_VERSION_MINOR[ \t]+[0-9]+")
  file(STRINGS
    "${CMAKE_CURRENT_SOURCE_DIR}/../dependencies/dotorchard/include/orchard/dot/version.hpp"
    _dot_string_line REGEX "ORCHARD_DOT_VERSION_STRING[ \t]+\"[^\"]+\"")
  string(REGEX REPLACE ".*ORCHARD_DOT_VERSION_MAJOR[ \t]+" "" _dot_major "${_dot_major_line}")
  string(REGEX REPLACE ".*ORCHARD_DOT_VERSION_MINOR[ \t]+" "" _dot_minor "${_dot_minor_line}")
  string(REGEX REPLACE ".*ORCHARD_DOT_VERSION_STRING[ \t]+\"([^\"]+)\"" "\\1" _dot_version "${_dot_string_line}")
  if(NOT _dot_major EQUAL 1 OR NOT _dot_minor EQUAL 0 OR NOT _dot_version STREQUAL "1.0.1")
    message(FATAL_ERROR
      "Local ../dependencies/dotorchard is version ${_dot_version}, "
      "but cherry pins dotorchard v1.0.1. Update ../dependencies/dotorchard "
      "to v1.0.1 or delete ../dependencies to use the FetchContent pin.")
  endif()
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../dependencies/dotorchard"
                   "${CMAKE_BINARY_DIR}/_deps/dotorchard")
else()
  include(FetchContent)
  FetchContent_Declare(
    dotorchard
    GIT_REPOSITORY https://github.com/WilliammGalvin/dotorchard.git
    GIT_TAG e03e50ee830be0e885f19312fa815d2de405f17f # v1.0.1
  )
  FetchContent_MakeAvailable(dotorchard)
endif()

# petal (external): CLI framework for the orchard driver. Same local-checkout
# policy as dotorchard: ../dependencies/petal must be petal v2.0.0.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../dependencies/petal/CMakeLists.txt")
  file(STRINGS
    "${CMAKE_CURRENT_SOURCE_DIR}/../dependencies/petal/CMakeLists.txt"
    _petal_version_lines REGEX "^[ \t]*VERSION[ \t]+[0-9]+\\.[0-9]+\\.[0-9]+")
  if(NOT _petal_version_lines)
    message(FATAL_ERROR
      "Cannot read petal version from ../dependencies/petal/CMakeLists.txt; "
      "cherry pins petal v2.0.0. Delete ../dependencies to use the FetchContent pin.")
  endif()
  list(GET _petal_version_lines 0 _petal_version_line)
  string(REGEX REPLACE "^[ \t]*VERSION[ \t]+" "" _petal_version "${_petal_version_line}")
  string(STRIP "${_petal_version}" _petal_version)
  if(NOT _petal_version STREQUAL "2.0.0")
    message(FATAL_ERROR
      "Local ../dependencies/petal is version ${_petal_version}, "
      "but cherry pins petal v2.0.0. Update ../dependencies/petal "
      "to v2.0.0 or delete ../dependencies to use the FetchContent pin.")
  endif()
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../dependencies/petal"
                   "${CMAKE_BINARY_DIR}/_deps/petal")
else()
  include(FetchContent)
  FetchContent_Declare(
    petal
    GIT_REPOSITORY https://github.com/WilliammGalvin/petal.git
    GIT_TAG a8fd61ba233335d911df9996e2515838a685ba34 # v2.0.0
  )
  FetchContent_MakeAvailable(petal)
endif()

add_subdirectory(src)
add_subdirectory(tools)
add_subdirectory(tests)

