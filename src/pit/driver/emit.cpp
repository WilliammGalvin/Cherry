// IR emission + link helpers for pit::driver.
#include <pit/driver/driver.hpp>

#include <cstdio>
#include <filesystem>
#include <string>

#include <llvm/IR/Module.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/raw_ostream.h>

namespace pit::driver {

namespace {

std::string quote(const std::filesystem::path &p) {
  std::string s = p.string();
  std::string out = "'";
  for (char ch : s) {
    if (ch == '\'')
      out += "'\\''";
    else
      out += ch;
  }
  out += "'";
  return out;
}

int run_command(const std::string &cmd) { return std::system(cmd.c_str()); }

} // namespace

bool write_ir_to_file(const llvm::Module &mod, const std::filesystem::path &ll,
                      std::string &error) {
  std::error_code ec;
  llvm::raw_fd_ostream out(ll.string(), ec, llvm::sys::fs::OF_None);
  if (ec) {
    error = "cannot open '" + ll.string() + "': " + ec.message();
    return false;
  }
  mod.print(out, nullptr);
  out.flush();
  if (out.has_error()) {
    error = "failed writing IR to '" + ll.string() + "'";
    return false;
  }
  return true;
}

bool link_native(const std::filesystem::path &ll,
                 const std::filesystem::path &output, bool compile_only,
                 std::string &error) {
  std::string cmd = "clang -x ir ";
  if (compile_only)
    cmd += "-c ";
  cmd += quote(ll) + " -o " + quote(output);
  if (run_command(cmd) != 0) {
    error = "clang failed for '" + ll.string() + "'";
    return false;
  }
  return true;
}

bool link_wasm(const std::filesystem::path &ll,
               const std::filesystem::path &output, bool compile_only,
               std::string &error) {
  std::string cmd = "clang --target=wasm32-unknown-unknown -x ir ";
  if (compile_only) {
    cmd += "-c ";
  } else {
    cmd += "-nostdlib -Wl,--no-entry -Wl,--export-all -Wl,--allow-undefined ";
  }
  cmd += quote(ll) + " -o " + quote(output);
  if (run_command(cmd) != 0) {
    error = "clang wasm link failed for '" + ll.string() + "'";
    return false;
  }
  return true;
}

} // namespace pit::driver
