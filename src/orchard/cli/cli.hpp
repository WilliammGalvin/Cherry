#pragma once

#include <petal/petal.hpp>

#ifndef CHERRY_VERSION
#define CHERRY_VERSION "unknown"
#endif

namespace orchard::cli {

// Handlers are defined in cli.cpp; the config below is shared by the
// `orchard` binary and the CLI test so both exercise the same dispatch.
int cmd_check(const petal::command_context &ctx);
int cmd_build(const petal::command_context &ctx);
int cmd_run(const petal::command_context &ctx);
int cmd_lsp(const petal::command_context &ctx);

namespace detail {

inline constexpr petal::positional dir_positional{
    .name = "dir",
    .description = "Project directory (must contain build.orchard)",
    .required = false,
    .variadic = false,
};

inline constexpr std::array<petal::positional, 1> dir_positionals{{
    dir_positional,
}};

inline constexpr petal::option force_option{
    .long_name = "force",
    .short_name = 'f',
    .description = "Rebuild even if the output is up to date",
    .value_name = {},
    .default_value = {},
    .flags = petal::option_flag::none,
};

inline constexpr petal::option target_option{
    .long_name = "target",
    .short_name = '\0',
    .description = "Compiler target: native or wasm32",
    .value_name = "TARGET",
    .default_value = "native",
    .flags = petal::option_flag::takes_value,
};

inline constexpr petal::option emit_option{
    .long_name = "emit",
    .short_name = '\0',
    .description = "Output kind: exe, obj, or ir",
    .value_name = "KIND",
    .default_value = "exe",
    .flags = petal::option_flag::takes_value,
};

inline constexpr petal::option opt_option{
    .long_name = "opt",
    .short_name = 'O',
    .description = "Optimization level: 0, 1, 2, or 3",
    .value_name = "LEVEL",
    .default_value = "0",
    .flags = petal::option_flag::takes_value,
};

inline constexpr petal::option dump_tokens_option{
    .long_name = "dump-tokens",
    .short_name = '\0',
    .description = "Print the lexer token stream",
    .value_name = {},
    .default_value = {},
    .flags = petal::option_flag::none,
};

inline constexpr petal::option dump_ast_option{
    .long_name = "dump-ast",
    .short_name = '\0',
    .description = "Print the parsed AST",
    .value_name = {},
    .default_value = {},
    .flags = petal::option_flag::none,
};

inline constexpr petal::option dump_ir_option{
    .long_name = "dump-ir",
    .short_name = '\0',
    .description = "Write the LLVM IR next to the output",
    .value_name = {},
    .default_value = {},
    .flags = petal::option_flag::none,
};

inline constexpr petal::option std_option{
    .long_name = "std",
    .short_name = '\0',
    .description = "Standard library root searched for @import modules",
    .value_name = "DIR",
    .default_value = {},
    .flags = petal::option_flag::takes_value,
};

inline constexpr std::array<petal::option, 8> build_options{{
    force_option,
    target_option,
    emit_option,
    opt_option,
    dump_tokens_option,
    dump_ast_option,
    dump_ir_option,
    std_option,
}};

inline constexpr std::array<petal::option, 3> run_options{{
    force_option,
    target_option,
    std_option,
}};

} // namespace detail

struct orchard_config {
  static constexpr std::string_view name = "orchard";
  static constexpr std::string_view version = CHERRY_VERSION;
  static constexpr petal::help_style help{.layout =
                                              petal::help_layout::auto_};
  static constexpr std::array<petal::command, 4> commands{{
      {
          .name = "lsp",
          .description = "Run the Pit language server over stdio",
          .options = {},
          .positionals = {},
          .usage = {},
          .epilog = {},
          .aliases = {},
          .help = std::nullopt,
          .handler = &cmd_lsp,
      },
      {
          .name = "check",
          .description = "Print the project manifest and modules",
          .options = {},
          .positionals = detail::dir_positionals,
          .usage = {},
          .epilog = {},
          .aliases = {},
          .help = std::nullopt,
          .handler = &cmd_check,
      },
      {
          .name = "build",
          .description = "Compile the project to <root>/build/<project>",
          .options = detail::build_options,
          .positionals = detail::dir_positionals,
          .usage = {},
          .epilog = {},
          .aliases = {},
          .help = std::nullopt,
          .handler = &cmd_build,
      },
      {
          .name = "run",
          .description = "Build (if stale) and run the project",
          .options = detail::run_options,
          .positionals = detail::dir_positionals,
          .usage = {},
          .epilog = {},
          .aliases = {},
          .help = std::nullopt,
          .handler = &cmd_run,
      },
  }};
};

using app = petal::cli<orchard_config>;

inline int run(int argc, const char *const *argv) {
  return app::run(argc, argv);
}

} // namespace orchard::cli
