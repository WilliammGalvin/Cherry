option(CHERRY_WARNINGS_AS_ERRORS
  "Treat compiler warnings as errors for Cherry targets" OFF)

add_library(cherry_options INTERFACE)
add_library(cherry::options ALIAS cherry_options)

target_compile_options(cherry_options INTERFACE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Wconversion>
    $<$<CXX_COMPILER_ID:MSVC>:/W4>)

if(CHERRY_WARNINGS_AS_ERRORS)
  target_compile_options(cherry_options INTERFACE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Werror>
    $<$<CXX_COMPILER_ID:MSVC>:/WX>)
endif()
