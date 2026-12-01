add_library(pit_driver driver.cpp sema.cpp emit.cpp dump.cpp)
add_library(pit::driver ALIAS pit_driver)

target_sources(pit_driver PUBLIC
  FILE_SET HEADERS
  BASE_DIRS ${PROJECT_SOURCE_DIR}/src
  FILES
    driver.hpp
    options.hpp
    result.hpp
)

target_link_libraries(pit_driver
  PUBLIC common::io pit::lex pit::parse pit::sema pit::codegen
  PRIVATE cherry::options
)
