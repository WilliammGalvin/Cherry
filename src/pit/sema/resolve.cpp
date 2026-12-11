#include <pit/sema/literal.hpp>
#include <pit/sema/node_layout.hpp>
#include <pit/sema/resolve.hpp>

#include <charconv>
#include <limits>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace pit::sema {

namespace {

using ast::node_id;
using ast::node_tag;
using ast::token_id;

class resolver {
public:
  resolver(sema_context &cx, const ast::tree &tree, file_id file, def_id module_id,
           module_scope &scope, const token_text_fn &text)
      : _cx(cx), _tree(&tree), _file(file), _module(module_id), _scope(scope),
        _text(text) {}

  // Multi-file resolver: `trees[i]`/`texts[i]` correspond to `files[i]`
  // (file_id = index+1 in driver usage). Cross-file struct headers/fields
  // switch to the defining file's tree/text via file_guard.
  resolver(sema_context &cx, std::span<const ast::tree *const> trees,
           std::span<const file_id> files, def_id module_id,
           module_scope &scope, std::span<const token_text_fn> texts)
      : _cx(cx), _tree(trees.empty() ? nullptr : trees[0]),
        _file(files.empty() ? file_id{0} : files[0]), _module(module_id),
        _scope(scope), _text(texts.empty() ? token_text_fn{} : texts[0]),
        _all_trees(trees), _all_texts(texts), _all_files(files) {}

  void run() {
    const auto end = static_cast<std::uint32_t>(_cx.defs.end_id());
    for (std::uint32_t i = 1; i < end; ++i) {
      const auto id = static_cast<def_id>(i);
      const def &d = _cx.defs.get(id);
      if (d.parent != _module || d.file != _file)
        continue;

      switch (d.kind) {
      case def_kind::struct_:
        _ensure_struct_fields(id);
        break;

      case def_kind::fn:
      case def_kind::extern_fn:
        _resolve_fn(id);
        break;

      case def_kind::type_alias:
        _resolve_alias(id);
        break;

      case def_kind::const_:
      case def_kind::static_:
        _resolve_global(id);
        break;

      case def_kind::impl_:
        _resolve_impl(id);
        break;

      default:
        break;
      }
    }
  }

  void run_all() {
    const auto end = static_cast<std::uint32_t>(_cx.defs.end_id());
    for (std::uint32_t i = 1; i < end; ++i) {
      const auto id = static_cast<def_id>(i);
      const def &d = _cx.defs.get(id);
      if (d.parent != _module)
        continue;
      // Switch to the defining file so _tree/_text match the decl.
      file_guard fg(*this, d.file);
      // If the file is unknown (single-file legacy), fall back to current.
      if (d.file != _file && !fg.active)
        continue;

      switch (d.kind) {
      case def_kind::struct_:
        _ensure_struct_fields(id);
        break;

      case def_kind::fn:
      case def_kind::extern_fn:
        _resolve_fn(id);
        break;

      case def_kind::type_alias:
        _resolve_alias(id);
        break;

      case def_kind::const_:
      case def_kind::static_:
        _resolve_global(id);
        break;

      case def_kind::impl_:
        _resolve_impl(id);
        break;

      default:
        break;
      }
    }
  }

private:
  sema_context &_cx;
  const ast::tree *_tree{nullptr};
  file_id _file{file_id{0}};
  def_id _module{def_id::none};
  module_scope &_scope;
  token_text_fn _text;
  std::span<const ast::tree *const> _all_trees{};
  std::span<const token_text_fn> _all_texts{};
  std::span<const file_id> _all_files{};

  std::vector<std::pair<name_id, def_id>> _generics;

  struct generics_guard {
    resolver &r;
    std::vector<std::pair<name_id, def_id>> saved;

    explicit generics_guard(resolver &rr)
        : r(rr), saved(std::move(rr._generics)) {
      r._generics.clear();
    }

    ~generics_guard() { r._generics = std::move(saved); }

    generics_guard(const generics_guard &) = delete;
    generics_guard &operator=(const generics_guard &) = delete;
  };

  static def_id _nth(def_id first, std::uint32_t i) {
    return static_cast<def_id>(static_cast<std::uint32_t>(first) + i);
  }

  name_id _name_of(token_id t) { return _cx.names.intern(_text(t)); }

  std::string_view _text_of(name_id n) const { return _cx.names.text(n); }

  // Switch _tree/_file/_text to the defining file's context for cross-file
  // struct headers/fields. Restores on destruction; no-op when same file.
  struct file_guard {
    resolver &r;
    const ast::tree *saved_tree;
    file_id saved_file;
    token_text_fn saved_text;
    bool active{false};

    file_guard(resolver &rr, file_id target) : r(rr) {
      if (target == r._file)
        return;
      for (std::size_t i = 0; i < r._all_files.size(); ++i) {
        if (r._all_files[i] == target && i < r._all_trees.size() &&
            i < r._all_texts.size() && r._all_trees[i] != nullptr) {
          saved_tree = r._tree;
          saved_file = r._file;
          saved_text = r._text;
          r._tree = r._all_trees[i];
          r._file = target;
          r._text = r._all_texts[i];
          active = true;
          return;
        }
      }
    }

    ~file_guard() {
      if (!active)
        return;
      r._tree = saved_tree;
      r._file = saved_file;
      r._text = saved_text;
    }

    file_guard(const file_guard &) = delete;
    file_guard &operator=(const file_guard &) = delete;
  };

  type_id _fail(token_id at, std::string_view message) {
    _cx.diags.report(severity::error, _file, at, message);
    return type_id::error;
  }

  std::optional<def_id> _lookup(name_id n) const {
    for (auto it = _generics.rbegin(); it != _generics.rend(); ++it)
      if (it->first == n)
        return it->second;

    return _scope.lookup(n);
  }

  // Cross-file visibility for signature resolution: same-file is always
  // allowed (`_file` is the defining file while resolving, thanks to the
  // file guards); cross-file needs a public declaration.
  bool _visible(def_id d) const {
    const def &def = _cx.defs.get(d);
    return def.is_public || def.file == _file || def.file == file_id::none;
  }

  bool _check_visible(def_id d, token_id tok, name_id name) {
    if (_visible(d))
      return true;
    _cx.diags.error(_file, tok, "'{}' is private to another file",
                    _text_of(name));
    return false;
  }

  template <typename Accept>
  void _make_children(def_id parent, def_kind kind, ast::id_view<node_id> nodes,
                      Accept accept, def_id &first, std::uint32_t &count) {
    first = def_id::none;
    count = 0;
    for (node_id n : nodes) {
      if (!accept(n))
        continue;

      def d;
      d.kind = kind;
      d.name_token = _tree->main_token(n);
      d.name = _name_of(d.name_token);
      d.file = _file;
      d.decl = n;
      d.parent = parent;
      d.index = count;
      d.is_public = (_tree->flags(n) & ast::flag::is_public) != 0;

      const def_id id = _cx.defs.add(d);
      if (count == 0)
        first = id;

      ++count;
    }
  }

  void _report_duplicates(def_id first, std::uint32_t count,
                          std::string_view what) {
    for (std::uint32_t i = 1; i < count; ++i) {
      const def &later = _cx.defs.get(_nth(first, i));
      for (std::uint32_t j = 0; j < i; ++j) {
        const def &earlier = _cx.defs.get(_nth(first, j));

        if (earlier.name != later.name)
          continue;

        _cx.diags.error(_file, later.name_token, "duplicate {} '{}'", what,
                        _text_of(later.name));
        _cx.diags.note(_file, earlier.name_token, "first declared here");
        break;
      }
    }
  }

  void _make_generics(def_id owner, ast::sub_range range) {
    def_id first;
    std::uint32_t count;
    _make_children(
        owner, def_kind::generic_param, _tree->range<node_id>(range),
        [&](node_id n) { return _tree->tag(n) == node_tag::generic_param; },
        first, count);

    for (std::uint32_t i = 0; i < count; ++i)
      _cx.defs.get(_nth(first, i)).type = _cx.types.generic_param(i);
    _report_duplicates(first, count, "generic parameter");

    def &o = _cx.defs.get(owner);
    o.first_generic = first;
    o.generic_count = count;
  }

  void _enter_generics(def_id owner) {
    const def &o = _cx.defs.get(owner);
    for (const def &g : _cx.defs.slice(o.first_generic, o.generic_count))
      _generics.emplace_back(g.name, _nth(o.first_generic, g.index));
  }

  std::optional<std::uint32_t> _array_length(node_id n) {
    if (_tree->tag(n) != node_tag::int_literal)
      return std::nullopt;

    const auto value = parse_unsigned_literal(_text(_tree->main_token(n)));
    if (!value || *value > std::numeric_limits<std::uint32_t>::max())
      return std::nullopt;

    return static_cast<std::uint32_t>(*value);
  }

  type_id _resolve_type(node_id n) {
    const token_id tok = _tree->main_token(n);

    switch (_tree->tag(n)) {
    case node_tag::type_name:
      return _resolve_name(tok);

    case node_tag::type_pointer:
      return _cx.types.pointer_to(_resolve_type(layout::inner_type(*_tree, n)));

    case node_tag::type_optional:
      return _cx.types.optional_of(_resolve_type(layout::inner_type(*_tree, n)));

    case node_tag::type_error_union:
      return _cx.types.error_union_of(
          _resolve_type(layout::inner_type(*_tree, n)));

    case node_tag::type_array: {
      const type_id elem = _resolve_type(layout::array_elem(*_tree, n));
      const auto len = _array_length(layout::array_len(*_tree, n));
      if (!len)
        return _fail(tok, "array length must be an integer literal");

      return _cx.types.array_of(elem, *len);
    }

    case node_tag::type_generic:
      return _resolve_generic(n);

    case node_tag::type_path:
      return _fail(tok, "qualified type paths are not supported yet");

    default:
      return _fail(tok, "expected a type");
    }
  }

  type_id _resolve_name(token_id tok) {
    const name_id name = _name_of(tok);

    const auto found = _lookup(name);
    if (!found) {
      const type_id builtin = _cx.builtin_type(name);
      if (builtin != type_id::invalid)
        return builtin;

      _cx.diags.error(_file, tok, "unknown type '{}'", _text_of(name));
      return type_id::error;
    }

    switch (_cx.defs.get(*found).kind) {
    case def_kind::generic_param:
      return _cx.defs.get(*found).type;

    case def_kind::struct_: {
      if (!_check_visible(*found, tok, name))
        return type_id::error;
      const type_id t = _struct_header(*found);
      const std::uint32_t expected = _cx.defs.get(*found).generic_count;
      if (expected != 0) {
        _cx.diags.error(_file, tok,
                        "'{}' expects {} generic argument(s), found 0",
                        _text_of(name), expected);
        return type_id::error;
      }

      return t;
    }

    case def_kind::type_alias: {
      if (!_check_visible(*found, tok, name))
        return type_id::error;
      return _resolve_alias(*found);
    }

    default:
      _cx.diags.error(_file, tok, "'{}' is not a type", _text_of(name));
      return type_id::error;
    }
  }

  type_id _resolve_generic(node_id n) {
    const token_id tok = _tree->main_token(n);
    const node_id base = layout::generic_base(*_tree, n);

    if (_tree->tag(base) != node_tag::type_name)
      return _fail(tok, "generic arguments require a named type");

    const token_id base_tok = _tree->main_token(base);
    const name_id name = _name_of(base_tok);
    const auto found = _lookup(name);

    if (!found) {
      _cx.diags.error(_file, base_tok, "unknown type '{}'", _text_of(name));
      return type_id::error;
    }

    if (_cx.defs.get(*found).kind != def_kind::struct_) {
      _cx.diags.error(_file, base_tok, "'{}' is not a generic type",
                      _text_of(name));
      return type_id::error;
    }
    if (!_check_visible(*found, base_tok, name))
      return type_id::error;

    _struct_header(*found);

    std::vector<type_id> args;
    for (node_id a : layout::generic_args(*_tree, n))
      args.push_back(_resolve_type(a));

    const std::uint32_t expected = _cx.defs.get(*found).generic_count;
    if (args.size() != expected) {
      _cx.diags.error(_file, base_tok,
                      "'{}' expects {} generic argument(s), found {}",
                      _text_of(name), expected, args.size());

      return type_id::error;
    }

    return _cx.types.struct_type(*found, args);
  }

  void _resolve_global(def_id d) {
    file_guard fg(*this, _cx.defs.get(d).file);
    if (_cx.defs.get(d).state != def_state::unresolved)
      return;
    _cx.defs.get(d).state = def_state::resolving;

    const node_id decl = _cx.defs.get(d).decl;
    type_id type = type_id::error;
    if (_tree->tag(decl) == node_tag::const_decl ||
        _tree->tag(decl) == node_tag::static_decl) {
      const node_id type_node = _tree->lhs(decl);
      if (type_node == node_id::none) {
        _cx.diags.error(_file, _cx.defs.get(d).name_token,
                        "global needs an annotated type");
      } else {
        type = _resolve_type(type_node);
        _require_complete(type, _tree->main_token(type_node));
      }
    }
    // Initializers must be integer literals; codegen folds them directly.
    // `0 as T*` is also accepted as a null pointer for globals.
    const node_id init = _tree->rhs(decl);
    if (init != node_id::none) {
      bool ok_init = _tree->tag(init) == node_tag::int_literal;
      if (!ok_init && _tree->tag(init) == node_tag::cast) {
        const node_id cast_lhs = _tree->lhs(init);
        ok_init = cast_lhs != node_id::none &&
                  _tree->tag(cast_lhs) == node_tag::int_literal;
      }
      if (!ok_init) {
        _cx.diags.error(_file, _tree->main_token(init),
                        "global initializer must be an integer literal");
        type = type_id::error;
      }
    }

    def &gd = _cx.defs.get(d);
    gd.type = type;
    gd.state = def_state::resolved;
  }

  type_id _resolve_alias(def_id d) {
    file_guard fg(*this, _cx.defs.get(d).file);
    {
      def &df = _cx.defs.get(d);
      if (df.state == def_state::resolved)
        return df.type;

      if (df.state == def_state::resolving) {
        _cx.diags.error(_file, df.name_token,
                        "type alias '{}' refers to itself", _text_of(df.name));
        return type_id::error;
      }

      df.state = def_state::resolving;
    }

    generics_guard guard(*this);
    const node_id decl = _cx.defs.get(d).decl;
    const type_id target = _resolve_type(layout::alias_target(*_tree, decl));

    def &df = _cx.defs.get(d);
    df.type = target;
    df.state = def_state::resolved;
    return target;
  }

  type_id _struct_header(def_id d) {
    if (_cx.defs.get(d).type != type_id::invalid)
      return _cx.defs.get(d).type;

    // Cross-file structs use their defining file's tree.
    file_guard fg(*this, _cx.defs.get(d).file);
    const node_id decl = _cx.defs.get(d).decl;
    _make_generics(d, layout::struct_ext(*_tree, decl).generic_params);

    std::vector<type_id> params;
    const def &df = _cx.defs.get(d);
    for (std::uint32_t i = 0; i < df.generic_count; ++i)
      params.push_back(_cx.types.generic_param(i));

    const type_id t = _cx.types.struct_type(d, params);
    _cx.defs.get(d).type = t;
    return t;
  }

  void _ensure_struct_fields(def_id d) {
    // Resolve with the defining file's tree/text, not the current file's.
    file_guard fg(*this, _cx.defs.get(d).file);
    _struct_header(d);
    if (_cx.defs.get(d).state != def_state::unresolved)
      return;

    _cx.defs.get(d).state = def_state::resolving;

    generics_guard guard(*this);
    _enter_generics(d);

    const node_id decl = _cx.defs.get(d).decl;
    const ast::struct_extra se = layout::struct_ext(*_tree, decl);

    def_id first;
    std::uint32_t count;
    _make_children(
        d, def_kind::field, _tree->range<node_id>(se.fields),
        [&](node_id n) { return _tree->tag(n) == node_tag::field_decl; }, first,
        count);
    {
      def &sd = _cx.defs.get(d);
      sd.first_child = first;
      sd.child_count = count;
    }
    _report_duplicates(first, count, "field");

    for (std::uint32_t i = 0; i < count; ++i) {
      const def_id fid = _nth(first, i);
      const node_id fnode = _cx.defs.get(fid).decl;
      const type_id t = _resolve_type(layout::member_type(*_tree, fnode));
      const token_id at = _cx.defs.get(fid).name_token;

      _cx.defs.get(fid).type = t;
      _require_complete(t, at);
      _cx.defs.get(fid).state = def_state::resolved;
    }

    _cx.defs.get(d).state = def_state::resolved;
  }

  void _require_complete(type_id t, token_id at) {
    while (_cx.types.is_compound(t)) {
      const type_info &ti = _cx.types.info(t);
      switch (ti.kind) {
      case type_kind::array:
      case type_kind::optional:
      case type_kind::error_union:
        t = ti.elem;
        continue;

      case type_kind::struct_: {
        const def_id sd = ti.def;
        switch (_cx.defs.get(sd).state) {
        case def_state::resolving:
          _cx.diags.error(_file, at, "struct '{}' contains itself by value",
                          _text_of(_cx.defs.get(sd).name));
          break;

        case def_state::unresolved:
          _ensure_struct_fields(sd);
          break;

        case def_state::resolved:
          break;
        }

        return;
      }

      default:
        return;
      }
    }
  }

  void _resolve_impl(def_id d) {
    file_guard fg(*this, _cx.defs.get(d).file);
    if (_cx.defs.get(d).state != def_state::unresolved)
      return;

    _cx.defs.get(d).state = def_state::resolving;

    generics_guard guard(*this);

    const node_id decl = _cx.defs.get(d).decl;
    const ast::impl_extra ie = layout::impl_ext(*_tree, decl);

    _make_generics(d, ie.generic_params);
    _enter_generics(d);

    type_id target = type_id::error;
    const node_id tnode = ie.target_type;
    if (_tree->tag(tnode) == node_tag::type_name) {
      const token_id tok = _tree->main_token(tnode);
      const name_id name = _name_of(tok);
      const auto found = _lookup(name);
      if (!found || _cx.defs.get(*found).kind != def_kind::struct_) {
        _cx.diags.error(_file, tok, "impl target must be a struct");
        return;
      }
      if (!_check_visible(*found, tok, name))
        return;
      _struct_header(*found);
      if (_cx.defs.get(*found).generic_count != 0) {
        _cx.diags.error(_file, tok,
                        "generic struct '{}' needs generic arguments in impl",
                        _text_of(name));
        return;
      }
      target = _cx.types.struct_type(*found, {});
    } else if (_tree->tag(tnode) == node_tag::type_generic) {
      target = _resolve_type(tnode);
      if (is_error(target))
        return;
    } else {
      _cx.diags.error(_file, _tree->main_token(tnode),
                      "impl target must be a struct");
      return;
    }

    _cx.defs.get(d).type = target;

    def_id first;
    std::uint32_t count;
    _make_children(
        d, def_kind::fn, _tree->range<node_id>(ie.methods),
        [&](node_id n) { return _tree->tag(n) == node_tag::fn_decl; }, first,
        count);
    {
      def &id = _cx.defs.get(d);
      id.first_child = first;
      id.child_count = count;
    }
    _report_duplicates(first, count, "method");

    for (std::uint32_t i = 0; i < count; ++i)
      _resolve_method(d, _nth(first, i));

    _cx.defs.get(d).state = def_state::resolved;
  }

  void _resolve_method(def_id impl, def_id d) {
    if (_cx.defs.get(d).state != def_state::unresolved)
      return;

    _cx.defs.get(d).state = def_state::resolving;

    generics_guard guard(*this);
    _enter_generics(impl);

    const node_id decl = _cx.defs.get(d).decl;
    const ast::fn_extra fe = layout::fn_ext(*_tree, decl);

    _make_generics(d, fe.generic_params);
    _enter_generics(d);

    def_id first;
    std::uint32_t count;
    _make_children(
        d, def_kind::param, _tree->range<node_id>(fe.params),
        [&](node_id n) {
          return _tree->tag(n) == node_tag::param ||
                 _tree->tag(n) == node_tag::self_param;
        },
        first, count);
    {
      def &fd = _cx.defs.get(d);
      fd.first_child = first;
      fd.child_count = count;
    }
    _report_duplicates(first, count, "parameter");

    const name_id self_name = _cx.names.intern("self");
    std::vector<type_id> param_types;
    for (std::uint32_t i = 0; i < count; ++i) {
      const def_id pid = _nth(first, i);
      const node_id pnode = _cx.defs.get(pid).decl;
      const token_id at = _cx.defs.get(pid).name_token;

      if (_tree->tag(pnode) == node_tag::self_param) {
        if (i != 0)
          _cx.diags.error(_file, at, "'self' must be the first parameter");
        if (_cx.defs.get(pid).name != self_name)
          _cx.diags.error(_file, at,
                          "bare parameters must be named 'self'");
        const type_id self_ty = _cx.defs.get(impl).type;
        _cx.defs.get(pid).type = self_ty;
        _cx.defs.get(pid).state = def_state::resolved;
        _require_complete(self_ty, at);
        param_types.push_back(self_ty);
        continue;
      }

      const type_id t = _resolve_type(layout::member_type(*_tree, pnode));
      _cx.defs.get(pid).type = t;
      _cx.defs.get(pid).state = def_state::resolved;
      _require_complete(t, at);
      param_types.push_back(t);
    }

    type_id ret = type_id::void_;
    if (fe.return_type != node_id::none) {
      ret = _resolve_type(fe.return_type);
      _require_complete(ret, _tree->main_token(fe.return_type));
    }

    def &fd = _cx.defs.get(d);
    fd.type = _cx.types.fn_type(param_types, ret);
    // Record receiver-ness while the defining tree is active so later
    // cross-file callers don't need to re-read the declaration.
    if (count > 0) {
      const node_id first_node = _cx.defs.get(_nth(first, 0)).decl;
      fd.takes_receiver =
          _tree->tag(first_node) == node_tag::self_param ||
          _cx.defs.get(_nth(first, 0)).name ==
              _cx.names.intern("self");
    }
    fd.state = def_state::resolved;
  }

  void _resolve_fn(def_id d) {
    file_guard fg(*this, _cx.defs.get(d).file);
    if (_cx.defs.get(d).state != def_state::unresolved)
      return;

    _cx.defs.get(d).state = def_state::resolving;

    generics_guard guard(*this);

    const node_id decl = _cx.defs.get(d).decl;
    const ast::fn_extra fe = layout::fn_ext(*_tree, decl);

    _make_generics(d, fe.generic_params);
    _enter_generics(d);

    for (node_id p : _tree->range<node_id>(fe.params)) {
      if (_tree->tag(p) == node_tag::self_param)
        _cx.diags.error(_file, _tree->main_token(p),
                        "'self' parameter outside of an impl");
    }

    def_id first;
    std::uint32_t count;
    _make_children(
        d, def_kind::param, _tree->range<node_id>(fe.params),
        [&](node_id n) { return _tree->tag(n) == node_tag::param; }, first,
        count);
    {
      def &fd = _cx.defs.get(d);
      fd.first_child = first;
      fd.child_count = count;
    }
    _report_duplicates(first, count, "parameter");

    std::vector<type_id> param_types;
    for (std::uint32_t i = 0; i < count; ++i) {
      const def_id pid = _nth(first, i);
      const node_id pnode = _cx.defs.get(pid).decl;
      const type_id t = _resolve_type(layout::member_type(*_tree, pnode));
      const token_id at = _cx.defs.get(pid).name_token;

      _cx.defs.get(pid).type = t;
      _cx.defs.get(pid).state = def_state::resolved;
      _require_complete(t, at);
      param_types.push_back(t);
    }

    type_id ret = type_id::void_;
    if (fe.return_type != node_id::none) {
      ret = _resolve_type(fe.return_type);
      _require_complete(ret, _tree->main_token(fe.return_type));
    }

    def &fd = _cx.defs.get(d);
    fd.type = _cx.types.fn_type(param_types, ret);
    fd.state = def_state::resolved;
  }
};

} // namespace

void resolve_signatures(sema_context &cx, const ast::tree &tree, file_id file,
                        def_id module_id, module_scope &scope,
                        const token_text_fn &token_text) {
  resolver(cx, tree, file, module_id, scope, token_text).run();
}

void resolve_all_signatures(
    sema_context &cx, std::span<const ast::tree *const> trees,
    std::span<const file_id> files, def_id module_id, module_scope &scope,
    std::span<const token_text_fn> texts) {
  resolver(cx, trees, files, module_id, scope, texts).run_all();
}

} // namespace pit::sema
