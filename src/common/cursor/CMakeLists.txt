add_library(common_cursor INTERFACE)
add_library(common::cursor ALIAS common_cursor)

target_sources(common_cursor INTERFACE
  FILE_SET HEADERS
  BASE_DIRS ${PROJECT_SOURCE_DIR}/src
  FILES
    cursor.hpp
    predicates.hpp
)
