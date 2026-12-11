add_library(common_io import_paths.cpp source_manager.cpp)
add_library(common::io ALIAS common_io)

target_sources(common_io PUBLIC
  FILE_SET HEADERS
  BASE_DIRS ${PROJECT_SOURCE_DIR}/src
  FILES
    import_paths.hpp
    read_source_file.hpp
    source_manager.hpp
)

target_link_libraries(common_io PRIVATE cherry::options)

add_subdirectory(debug)
