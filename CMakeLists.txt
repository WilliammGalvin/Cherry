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
# builds offline; falls back to FetchContent from GitHub otherwise.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../dependencies/dotorchard/CMakeLists.txt")
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../dependencies/dotorchard"
                   "${CMAKE_BINARY_DIR}/_deps/dotorchard")
else()
  include(FetchContent)
  FetchContent_Declare(
    dotorchard
    GIT_REPOSITORY https://github.com/WilliammGalvin/dotorchard.git
    GIT_TAG v1.0.0
  )
  FetchContent_MakeAvailable(dotorchard)
endif()

# petal (external): CLI framework for the orchard driver.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../dependencies/petal/CMakeLists.txt")
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../dependencies/petal"
                   "${CMAKE_BINARY_DIR}/_deps/petal")
else()
  include(FetchContent)
  FetchContent_Declare(
    petal
    GIT_REPOSITORY https://github.com/WilliammGalvin/petal.git
    GIT_TAG v0.3.0
  )
  FetchContent_MakeAvailable(petal)
endif()

add_subdirectory(src)
add_subdirectory(tools)
add_subdirectory(tests)

