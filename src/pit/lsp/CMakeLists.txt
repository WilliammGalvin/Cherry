add_library(pit_lsp
  json.cpp
  lsp.cpp
)
add_library(pit::lsp ALIAS pit_lsp)

target_sources(pit_lsp PUBLIC
  FILE_SET HEADERS
  BASE_DIRS ${PROJECT_SOURCE_DIR}/src
  FILES
    json.hpp
    lsp.hpp
)

target_link_libraries(pit_lsp
  PUBLIC common::io pit::lex pit::parse pit::sema
  PRIVATE cherry::options
)
