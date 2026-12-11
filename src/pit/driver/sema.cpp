// Sema stage for pit::driver: declare + resolve + rendered diagnostics.
#include <pit/driver/driver.hpp>

#include <pit/sema/check.hpp>
#include <pit/sema/context.hpp>
#include <pit/sema/decl_gather.hpp>
#include <pit/sema/declare.hpp>
#include <pit/sema/diagnostic.hpp>
#include <pit/sema/resolve.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace pit::driver {

namespace {

std::string render_one(const pit::sema::diagnostic &diag,
                       std::span<const common::lexing::token> tokens,
                       std::string_view text, std::string_view path) {
  const char *sev = "error";
  if (diag.sev == pit::sema::severity::warning)
    sev = "warning";
  else if (diag.sev == pit::sema::severity::note)
    sev = "note";

  std::string out =
      pit::driver::format_location(tokens, text, diag.token, path);
  out += ": ";
  out += sev;
  out += ": ";
  out += diag.message;
  return out;
}

std::string_view slice_token(const common::lexing::token &tok,
                             std::string_view text) {
  if (tok.offset > text.size() || tok.length > text.size() - tok.offset)
    return {};
  return text.substr(tok.offset, tok.length);
}

} // namespace

std::expected<void, std::vector<std::string>>
analyze_all(std::span<const sema_unit> units) {
  if (units.empty())
    return {};

  pit::sema::sema_context cx(64 * 1024);

  // One shared module: every file's top-level declarations land in the
  // same scope so cross-file calls resolve, while per-file ids keep
  // definitions distinct for diagnostics and layout.
  pit::sema::def module_def;
  module_def.kind = pit::sema::def_kind::module;
  module_def.file = static_cast<pit::sema::file_id>(1);
  const pit::sema::def_id module_id = cx.defs.add(module_def);

  pit::sema::module_scope scope;
  scope.push();

  std::vector<pit::sema::token_text_fn> text_fns;
  text_fns.reserve(units.size());
  for (const auto &u : units) {
    text_fns.push_back([tokens = u.tokens,
                        text = u.source_text](pit::ast::token_id tok) {
      const auto i = static_cast<std::uint32_t>(tok);
      if (i >= tokens.size())
        return std::string_view{};
      return slice_token(tokens[i], text);
    });
  }

  for (std::size_t ui = 0; ui < units.size(); ++ui) {
    const auto file = static_cast<pit::sema::file_id>(ui + 1);
    auto items =
        pit::sema::gather_decl_items(*units[ui].tree, cx, text_fns[ui]);
    pit::sema::collect_declarations(cx, file, module_id, items, scope);
  }
  // Validate selective imports now that every unit has contributed
  // its top-level names to the shared module scope.
  for (std::size_t ui = 0; ui < units.size(); ++ui) {
    const auto file = static_cast<pit::sema::file_id>(ui + 1);
    const auto &tree = *units[ui].tree;
    for (pit::ast::node_id n : tree.items()) {
      if (tree.tag(n) != pit::ast::node_tag::import)
        continue;
      const auto extra =
          tree.extra<pit::ast::import_extra>(tree.lhs_extra(n));
      for (pit::ast::node_id s :
           tree.range<pit::ast::node_id>(extra.selected)) {
        const auto name =
            cx.names.intern(text_fns[ui](tree.main_token(s)));
        const auto found = pit::sema::is_valid(name)
                               ? scope.lookup(name)
                               : std::optional<pit::sema::def_id>{};
        if (!found) {
          cx.diags.error(file, tree.main_token(s),
                         "imported name '{}' was not found",
                         std::string(text_fns[ui](tree.main_token(s))));
        } else {
          // Selective imports obey file visibility like any other
          // cross-file reference: a private decl cannot be imported.
          const pit::sema::def &d = cx.defs.get(*found);
          if (!d.is_public && d.file != file &&
              d.file != pit::sema::file_id::none) {
            cx.diags.error(file, tree.main_token(s),
                           "imported name '{}' is private to another file",
                           std::string(text_fns[ui](tree.main_token(s))));
          }
        }
      }
    }
    if (cx.diags.has_errors())
      break;
  }
  {
    std::vector<const pit::ast::tree *> trees;
    std::vector<pit::sema::file_id> files;
    trees.reserve(units.size());
    files.reserve(units.size());
    for (std::size_t ui = 0; ui < units.size(); ++ui) {
      trees.push_back(units[ui].tree);
      files.push_back(static_cast<pit::sema::file_id>(ui + 1));
    }
    pit::sema::resolve_all_signatures(cx, trees, files, module_id, scope,
                                      text_fns);
  }

  if (!cx.diags.has_errors()) {
    for (std::size_t ui = 0; ui < units.size(); ++ui) {
      const auto file = static_cast<pit::sema::file_id>(ui + 1);
      pit::sema::check_bodies(cx, *units[ui].tree, file, module_id, scope,
                              text_fns[ui]);
    }
  }
  scope.pop();

  if (!cx.diags.has_errors())
    return {};

  std::uint32_t errors = 0;
  std::vector<std::string> rendered;
  for (const auto &diag : cx.diags.all()) {
    if (diag.sev == pit::sema::severity::error)
      ++errors;
    const auto fi = static_cast<std::size_t>(diag.file);
    const sema_unit *unit = &units.front();
    if (fi >= 1 && fi <= units.size())
      unit = &units[fi - 1];
    rendered.push_back(
        render_one(diag, unit->tokens, unit->source_text, unit->source_path));
  }
  if (errors == 0)
    return {};
  return std::unexpected(std::move(rendered));
}

std::expected<void, std::vector<std::string>>
analyze(const ast::tree &tree,
        std::span<const common::lexing::token> tokens,
        std::string_view source_text, std::string_view source_path) {
  const sema_unit unit{&tree, tokens, source_text, source_path};
  return analyze_all(std::span<const sema_unit>(&unit, 1));
}

} // namespace pit::driver
