#include <pit/sema/declare.hpp>

namespace pit::sema {

void collect_declarations(sema_context &cx, file_id file, def_id module,
                          std::span<const decl_item> items,
                          module_scope &scope) {
  for (const decl_item &item : items) {
    def d;
    d.kind = item.kind;
    d.is_public = item.is_public;
    d.name = item.name;
    d.name_token = item.name_token;
    d.file = file;
    d.decl = item.decl;
    d.parent = module;

    // Anonymous items (impl blocks) own method defs but take no scope entry.
    if (!is_valid(item.name)) {
      if (item.kind == def_kind::impl_)
        cx.defs.add(d);
      continue;
    }

    if (cx.builtin_type(item.name) != type_id::invalid) {
      cx.diags.error(file, item.name_token,
                     "'{}' is a builtin type and cannot be redefined",
                     cx.names.text(item.name));
      continue;
    }

    if (auto previous = scope.lookup_in_current(item.name)) {
      cx.diags.error(file, item.name_token, "duplicate definition of '{}'",
                     cx.names.text(item.name));
      cx.diags.note(file, cx.defs.get(*previous).name_token,
                    "first defined here");
      continue;
    }

    scope.declare(item.name, cx.defs.add(d));
  }
}

} // namespace pit::sema
