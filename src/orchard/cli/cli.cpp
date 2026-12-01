#include <common/io/source_manager.hpp>
#include <orchard/cli/cli.hpp>
#include <orchard/project/project.hpp>
#include <pit/driver/driver.hpp>

#include <filesystem>
#include <optional>
#include <print>
#include <string>
#include <system_error>

#include <cerrno>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace orchard::cli {

namespace {

std::filesystem::path project_dir(const petal::command_context &ctx) {
  const auto args = ctx.positionals();
  if (args.empty())
    return ".";
  return std::filesystem::path(args.front());
}

bool force_rebuild(const petal::command_context &ctx) {
  return ctx.flag("force");
}

std::optional<pit::driver::build_target>
parse_target(const petal::command_context &ctx) {
  const auto value = ctx.value("target");
  if (!value.has_value() || value->empty() || *value == "native")
    return pit::driver::build_target::native;
  if (*value == "wasm32")
    return pit::driver::build_target::wasm32;
  return std::nullopt;
}

bool output_is_fresh(const project &proj,
                     const std::filesystem::path &output) {
  std::error_code ec;
  if (!std::filesystem::exists(output, ec))
    return false;
  const auto out_time = std::filesystem::last_write_time(output, ec);
  if (ec)
    return false;

  const auto newer_than_output =
      [&](const std::filesystem::path &p) -> bool {
    std::error_code pec;
    const auto t = std::filesystem::last_write_time(p, pec);
    return !pec && t > out_time;
  };

  if (newer_than_output(proj.manifest_path()))
    return false;
  for (const auto &mod : proj.modules()) {
    for (const auto &file : mod.files) {
      if (newer_than_output(file.path))
        return false;
    }
  }
  return true;
}

struct build_result {
  int exit_code;
  std::filesystem::path output;
};

build_result do_build(const std::filesystem::path &root, bool force,
                      pit::driver::build_target tgt) {
  project proj(root);
  if (auto res = proj.scan(); !res) {
    std::println("error: cannot load project");
    return {2, {}};
  }

  const auto out_dir = root / "build";
  std::error_code ec;
  std::filesystem::create_directories(out_dir, ec);
  auto output = out_dir / proj.manifest().project;
  if (tgt == pit::driver::build_target::wasm32)
    output += ".wasm";

  if (!force && output_is_fresh(proj, output)) {
    std::println("up to date: {}", output.string());
    return {0, output};
  }

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  for (const auto &mod : proj.modules()) {
    for (const auto &file : mod.files)
      opts.input_paths.push_back(file.path);
  }
  opts.output_path = output;
  opts.emit = pit::driver::emit_kind::exe;
  opts.target = tgt;

  const auto result = pit::driver::compile(opts, sm);
  if (result.ok())
    std::println("built {}", output.string());
  return {result.exit_code(), output};
}

int exec_and_wait(const std::filesystem::path &exe) {
  const std::string path = exe.string();
  const pid_t pid = ::fork();
  if (pid < 0) {
    std::println("error: cannot fork to run '{}'", path);
    return 2;
  }
  if (pid == 0) {
    ::execl(path.c_str(), path.c_str(), static_cast<char *>(nullptr));
    ::_exit(127); // execl failed
  }
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  if (WIFEXITED(status))
    return WEXITSTATUS(status);
  return 128;
}

} // namespace

int cmd_check(const petal::command_context &ctx) {
  project proj(project_dir(ctx));
  if (auto res = proj.scan(); !res) {
    std::println("error: cannot load project");
    return 2;
  }

  std::println("project: {}", proj.manifest().project);
  std::println("version: {}", proj.manifest().version);
  std::println("entry: {}", proj.manifest().entry);
  std::println("source_dir: {}", proj.manifest().source_dir);
  std::println("modules: {}", proj.modules().size());
  for (const auto &mod : proj.modules())
    std::println("  {} ({} files)", mod.name, mod.files.size());
  return 0;
}

int cmd_build(const petal::command_context &ctx) {
  const auto tgt = parse_target(ctx);
  if (!tgt.has_value()) {
    std::println("error: unknown target '{}' (expected native or wasm32)",
                 ctx.value("target").value_or(""));
    return 2;
  }
  const auto res =
      do_build(project_dir(ctx), force_rebuild(ctx), *tgt);
  return res.exit_code;
}

int cmd_run(const petal::command_context &ctx) {
  const auto built = do_build(project_dir(ctx), force_rebuild(ctx),
                              pit::driver::build_target::native);
  if (built.exit_code != 0)
    return built.exit_code;
  return exec_and_wait(built.output);
}

} // namespace orchard::cli
