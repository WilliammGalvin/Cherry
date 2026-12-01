#pragma once

#include <petal/petal.hpp>

namespace orchard::cli {

// Handlers are defined in cli.cpp; the config below is shared by the
// `orchard` binary and the CLI test so both exercise the same dispatch.
int cmd_check(const petal::command_context &ctx);
int cmd_build(const petal::command_context &ctx);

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

} // namespace detail

struct orchard_config {
  static constexpr std::string_view name = "orchard";
  static constexpr std::string_view version = "0.1.0";
  static constexpr petal::help_style help{.layout =
                                              petal::help_layout::auto_};
  static constexpr std::array<petal::command, 2> commands{{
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
          .options = {},
          .positionals = detail::dir_positionals,
          .usage = {},
          .epilog = {},
          .aliases = {},
          .help = std::nullopt,
          .handler = &cmd_build,
      },
  }};
};

using app = petal::cli<orchard_config>;

inline int run(int argc, const char *const *argv) {
  return app::run(argc, argv);
}

} // namespace orchard::cli
