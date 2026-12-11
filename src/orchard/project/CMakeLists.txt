add_library(orchard_project project.cpp)
add_library(orchard::project ALIAS orchard_project)

# Embed the canonical manifest schema (build.schema.orchard) so the
# `@orchard` directive resolver carries it at runtime; no installed or
# sibling schema file is needed next to user projects.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/build.schema.orchard"
     ORCHARD_BUILD_SCHEMA_TEXT)
configure_file(
  build_schema_embedded.hpp.in
  "${CMAKE_CURRENT_BINARY_DIR}/generated/build_schema_embedded.hpp"
  @ONLY
)

target_sources(orchard_project PUBLIC
  FILE_SET HEADERS
  BASE_DIRS ${PROJECT_SOURCE_DIR}/src
  FILES
    project.hpp
    manifest.hpp
    module.hpp
    source_file.hpp
)

target_include_directories(orchard_project PRIVATE
  "${CMAKE_CURRENT_BINARY_DIR}/generated"
)

target_link_libraries(orchard_project
  PUBLIC orchard::dot
  PRIVATE cherry::options
)
