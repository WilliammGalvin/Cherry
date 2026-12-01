// Sema stage for pit::driver: declare + resolve + rendered diagnostics.
#include <pit/driver/driver.hpp>

#include <pit/sema/context.hpp>
#include <pit/sema/decl_gather.hpp>
#include <pit/sema/declare.hpp>
#include <pit/sema/diagnostic.hpp>
#include <pit/sema/resolve.hpp>

#include <cstdint>
#include <string>

namespace pit::driver {

namespace {

std::pair<std::uint32_t, std::uint32_t>
line_col(std::string_view text, std::uint32_t offset) {
  std::uint32_t line = 1;
  std::uint32_t col = 1;
  const std::uint32_t end =
      offset < text.size() ? offset : static_cast<std::uint32_t>(text.size());
  for (std::uint32_t i = 0; i < end; ++i) {
    if (text[i] == '\n') {
      ++line;
      col = 1;
    } else {
      ++col;
    }
  }
  return {line, col};
}

std::string render_one(const pit::sema::diagnostic &diag,
                       std::span<const common::lexing::token> tokens,
                       std::string_view text, std::string_view path) {
  std::uint32_t offset = 0;
  const auto idx = static_cast<std::uint32_t>(diag.token);
  if (idx < tokens.size())
    offset = tokens[idx].offset;

  const auto [line, col] = line_col(text, offset);
  const char *sev = "error";
  if (diag.sev == pit::sema::severity::warning)
    sev = "warning";
  else if (diag.sev == pit::sema::severity::note)
    sev = "note";

  std::string out(path);
  out += ':';
  out += std::to_string(line);
  out += ':';
  out += std::to_string(col);
  out += ": ";
  out += sev;
  out += ": ";
  out += diag.message;
  return out;
}

} // namespace

std::expected<void, std::vector<std::string>>
analyze(const ast::tree &tree,
        std::span<const common::lexing::token> tokens,
        std::string_view source_text, std::string_view source_path) {
  pit::sema::sema_context cx(64 * 1024);
  constexpr pit::sema::file_id file{1};

  const auto token_text = [&](ast::token_id tok) -> std::string_view {
    const auto i = static_cast<std::uint32_t>(tok);
    if (i >= tokens.size())
      return {};
    const auto &t = tokens[i];
    if (t.offset > source_text.size() ||
        t.length > source_text.size() - t.offset)
      return {};
    return source_text.substr(t.offset, t.length);
  };

  auto items = pit::sema::gather_decl_items(tree, cx, token_text);

  pit::sema::def module_def;
  module_def.kind = pit::sema::def_kind::module;
  module_def.file = file;
  const pit::sema::def_id module = cx.defs.add(module_def);

  pit::sema::module_scope scope;
  scope.push();
  pit::sema::collect_declarations(cx, file, module, items, scope);
  pit::sema::resolve_signatures(cx, tree, file, module, scope, token_text);
  scope.pop();

  if (!cx.diags.has_errors())
    return {};

  std::uint32_t errors = 0;
  std::vector<std::string> rendered;
  for (const auto &diag : cx.diags.all()) {
    if (diag.sev == pit::sema::severity::error)
      ++errors;
    rendered.push_back(render_one(diag, tokens, source_text, source_path));
  }
  if (errors == 0)
    return {};
  return std::unexpected(std::move(rendered));
}

} // namespace pit::driver
