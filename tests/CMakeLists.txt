include(CTest)

function(cherry_add_test name)
  add_executable(${name} ${ARGN})
  target_link_libraries(${name} PRIVATE cherry::options)
  target_include_directories(${name} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/support
  )
  add_test(NAME ${name} COMMAND ${name})
endfunction()

cherry_add_test(test_cursor test_cursor.cpp)
target_link_libraries(test_cursor PRIVATE common::cursor)

cherry_add_test(test_cli test_cli.cpp)
target_link_libraries(test_cli PRIVATE orchard::cli)

cherry_add_test(test_io test_io.cpp)
target_link_libraries(test_io PRIVATE common::io)

cherry_add_test(test_lex test_lex.cpp)
target_link_libraries(test_lex PRIVATE common::io pit::lex)

cherry_add_test(test_ast test_ast.cpp)
target_link_libraries(test_ast PRIVATE pit::ast)

cherry_add_test(test_parse test_parse.cpp)
target_link_libraries(test_parse PRIVATE common::io pit::lex pit::ast pit::parse)

cherry_add_test(test_sema test_sema.cpp)
target_link_libraries(test_sema PRIVATE pit::sema)

cherry_add_test(test_driver test_driver.cpp)
target_link_libraries(test_driver PRIVATE common::io pit::driver)
target_compile_definitions(test_driver PRIVATE CHERRY_STDLIB_SRC="${CMAKE_SOURCE_DIR}/stdlib/pit/std/src")

cherry_add_test(test_codegen test_codegen.cpp)
target_link_libraries(test_codegen PRIVATE common::io pit::lex pit::ast pit::parse pit::codegen)

cherry_add_test(test_project test_project.cpp)
target_link_libraries(test_project PRIVATE orchard::project orchard::dot)

cherry_add_test(test_lsp test_lsp.cpp)
target_link_libraries(test_lsp PRIVATE pit::lsp)

cherry_add_test(test_stdlib test_stdlib.cpp)
target_link_libraries(test_stdlib PRIVATE common::io pit::lex pit::ast
                                             pit::parse)
target_compile_definitions(test_stdlib PRIVATE
  CHERRY_STDLIB_DIR="${CMAKE_SOURCE_DIR}/stdlib/pit/std")
