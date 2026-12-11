find_package(LLVM REQUIRED CONFIG)
message(STATUS "Using LLVM ${LLVM_PACKAGE_VERSION} from ${LLVM_DIR}")

# Supported LLVM range is 17...23. It cannot be written as a find_package
# version range: LLVMConfigVersion.cmake only accepts a request whose
# major.minor exactly matches the installed LLVM, so `17...23` would
# reject everything except 17.0. Enforce the same bounds explicitly; the
# upper bound moves only when a newer LLVM passes CI.
if(LLVM_PACKAGE_VERSION VERSION_LESS 17 OR
   LLVM_PACKAGE_VERSION VERSION_GREATER_EQUAL 24)
  message(FATAL_ERROR
    "Cherry supports LLVM 17...23 (found ${LLVM_PACKAGE_VERSION} in "
    "${LLVM_DIR}). Install a supported LLVM or update the bound in "
    "src/pit/codegen/CMakeLists.txt after verifying it in CI.")
endif()

# Link LLVM through its imported targets (LLVMExports.cmake) instead of
# llvm_map_components_to_libnames bare -l names: shared/monolith installs
# (e.g. Fedora LLVM 23) ship only libLLVM.so, so -lLLVMCore etc. do not
# exist there. Preference order:
#   1. TARGET LLVM      - monolithic shared library (libLLVM.so)
#   2. TARGET LLVMCore  - per-component imported targets
#   3. bare -l names from llvm_map_components_to_libnames (last resort)
if(TARGET LLVM)
  set(pit_llvm_libs LLVM)
elseif(TARGET LLVMCore)
  set(pit_llvm_libs LLVMCore)
  foreach(_llvm_tgt LLVMSupport LLVMDemangle LLVMTarget LLVMMC LLVMPasses)
    if(TARGET ${_llvm_tgt})
      list(APPEND pit_llvm_libs ${_llvm_tgt})
    endif()
  endforeach()
else()
  llvm_map_components_to_libnames(pit_llvm_libs
      core
      support
      target
      mc
      native
      nativecodegen
      passes)
endif()
message(STATUS "pit_codegen links LLVM via: ${pit_llvm_libs}")

add_library(pit_codegen codegen.cpp)
add_library(pit::codegen ALIAS pit_codegen)

target_sources(pit_codegen PUBLIC
    FILE_SET HEADERS
    BASE_DIRS ${PROJECT_SOURCE_DIR}/src
    FILES codegen.hpp)

target_link_libraries(pit_codegen
    PUBLIC  pit::ast pit::lex ${pit_llvm_libs}
    PRIVATE cherry::options pit::sema)

target_include_directories(pit_codegen SYSTEM PUBLIC ${LLVM_INCLUDE_DIRS})
target_compile_definitions(pit_codegen PRIVATE ${LLVM_DEFINITIONS})

if(NOT LLVM_ENABLE_RTTI)
  target_compile_options(pit_codegen PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-fno-rtti>)
endif()

add_subdirectory(debug)
