#include <common/io/source_manager.hpp>
#include <orchard/cli/cli.hpp>
#include <orchard/project/project.hpp>
#include <pit/driver/driver.hpp>

#include <filesystem>
#include <print>
#include <system_error>

namespace orchard::cli {

namespace {

std::filesystem::path project_dir(const petal::command_context &ctx) {
  const auto args = ctx.positionals();
  if (args.empty())
    return ".";
  return std::filesystem::path(args.front());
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
  const auto root = project_dir(ctx);
  project proj(root);
  if (auto res = proj.scan(); !res) {
    std::println("error: cannot load project");
    return 2;
  }

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  for (const auto &mod : proj.modules()) {
    for (const auto &file : mod.files)
      opts.input_paths.push_back(file.path);
  }
  const auto out_dir = root / "build";
  std::error_code ec;
  std::filesystem::create_directories(out_dir, ec);
  opts.output_path = out_dir / proj.manifest().project;
  opts.emit = pit::driver::emit_kind::exe;

  const auto result = pit::driver::compile(opts, sm);
  if (result.ok())
    std::println("built {}", opts.output_path->string());
  return result.exit_code();
}

} // namespace orchard::cli
