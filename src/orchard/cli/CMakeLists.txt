add_library(orchard_cli_lib cli.cpp)
add_library(orchard::cli ALIAS orchard_cli_lib)

target_sources(orchard_cli_lib PUBLIC
  FILE_SET HEADERS
  BASE_DIRS ${PROJECT_SOURCE_DIR}/src
  FILES
    cli.hpp
)

target_link_libraries(orchard_cli_lib
  PUBLIC petal::petal orchard::project pit::driver common::io
  PRIVATE cherry::options
)
