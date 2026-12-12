#include <pit/ast/extra.hpp>
#include <pit/sema/check.hpp>
#include <pit/sema/literal.hpp>
#include <pit/sema/node_layout.hpp>

#include <charconv>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <system_error>
#include <unordered_map>
#include <vector>

namespace pit::sema {

namespace {

using ast::node_id;
using ast::node_tag;
using ast::token_id;

class body_checker {
public:
  body_checker(sema_context &cx, const ast::tree &tree, file_id file,
               module_scope &scope, const token_text_fn &text,
               std::vector<resolved_use> *uses)
      : _cx(cx), _tree(tree), _file(file), _scope(scope), _text(text),
        _uses(uses) {}

  void check_all(def_id module_id) {
    for (std::uint32_t i = 1; i < static_cast<std::uint32_t>(_cx.defs.end_id());
         ++i) {
      const def_id id = static_cast<def_id>(i);
      const def &d = _cx.defs.get(id);
      if (d.file != _file)
        continue;
      if (d.kind != def_kind::fn)
        continue;
      if (d.parent != module_id && _cx.defs.get(d.parent).kind != def_kind::impl_)
        continue;
      check_fn(id);
    }
  }

private:
  sema_context &_cx;
  const ast::tree &_tree;
  file_id _file;
  module_scope &_scope;
  const token_text_fn &_text;
  std::vector<resolved_use> *_uses;

  void note_use(ast::token_id tok, std::string detail,
                def_id def_id_value = def_id::none,
                file_id def_file = file_id::none,
                token_id def_token = token_id::none) {
    if (_uses == nullptr)
      return;
    if (def_id_value != def_id::none) {
      const def &d = _cx.defs.get(def_id_value);
      if (def_file == file_id::none)
        def_file = d.file;
      if (def_token == token_id::none)
        def_token = d.name_token;
    }
    _uses->push_back(
        resolved_use{tok, def_id_value, def_file, def_token, std::move(detail)});
  }

  // Id of the `offset`-th child starting at `first` in a def slice.
  static def_id def_id_at(def_id first, std::size_t offset) {
    return static_cast<def_id>(static_cast<std::uint32_t>(first) +
                               static_cast<std::uint32_t>(offset));
  }

  // A def found by lookup plus its table id (the pointer alone does not
  // carry its id).
  struct resolved_def {
    def_id id{def_id::none};
    const def *ptr{nullptr};
  };

  // A local slot: its type plus whether it was declared `const`.
  // Params, `var`/`let` bindings, and captures are mutable; only a
  // `const` declaration sets the bit (enforced at assignment and at
  // address-of below). `def`/`def_file`/`def_token` record where the
  // binding is declared: params have a def-table entry, locals and
  // captures do not (`def == none`) but still know their token.
  struct local_slot {
    type_id type{type_id::error};
    bool is_const{false};
    def_id def{def_id::none};
    file_id def_file{file_id::none};
    token_id def_token{token_id::none};
  };

  std::vector<std::unordered_map<name_id, local_slot>> _locals;
  std::vector<name_id> _generic_param_names;
  type_id _fn_ret{type_id::void_};
  int _loop_depth{0};

  void error(token_id at, std::string message) {
    _cx.diags.report(severity::error, _file, at, message);
  }

  name_id intern_token(token_id tok) {
    return _cx.names.intern(_text(tok));
  }

  bool assignable(type_id from, type_id to) const {
    if (from == to || is_error(from) || is_error(to))
      return true;
    if (_cx.types.coerces(from, to))
      return true;
    return is_integer(from) && is_float(to);
  }

  void check_fn(def_id fn) {
    const def &d = _cx.defs.get(fn);
    note_use(d.name_token, fn_signature(fn), fn);
    type_id ret = type_id::void_;
    if (_cx.types.is_compound(d.type) && _cx.types.is_fn(d.type))
      ret = _cx.types.info(d.type).elem;

    _locals.clear();
    _locals.emplace_back();
    _loop_depth = 0;
    _generic_param_names.clear();
    _fn_ret = ret;

    const def &self_def = _cx.defs.get(fn);
    if (_cx.defs.get(self_def.parent).kind == def_kind::impl_) {
      const node_id idecl = _cx.defs.get(self_def.parent).decl;
      const auto ie = layout::impl_ext(_tree, idecl);
      for (node_id g : _tree.range<node_id>(ie.generic_params))
        _generic_param_names.push_back(intern_token(_tree.main_token(g)));
    }
    // Free functions and generic methods declare their own params
    // (`fn f<T>`); these shadow nothing and append after impl params.
    {
      const node_id fdecl = _cx.defs.get(fn).decl;
      if (_tree.tag(fdecl) == node_tag::fn_decl) {
        const auto fe = layout::fn_ext(_tree, fdecl);
        for (node_id g : _tree.range<node_id>(fe.generic_params))
          _generic_param_names.push_back(intern_token(_tree.main_token(g)));
      }
    }

    {
      const auto params = _cx.defs.slice(d.first_child, d.child_count);
      for (std::size_t pi = 0; pi < params.size(); ++pi) {
        const def &p = params[pi];
        if (p.kind != def_kind::param)
          continue;
        const def_id param_id = def_id_at(d.first_child, pi);
        _locals.back()[p.name] =
            local_slot{p.type, false, param_id, p.file, p.name_token};
        note_use(p.name_token,
                 "param " + std::string(_cx.names.text(p.name)) + ": " +
                     _cx.type_name(p.type),
                 param_id);
      }
    }

    const bool returns = check_block(_tree.rhs(d.decl), ret);
    // Falling off the end is only valid for `void` and `!void` (a bare
    // return is success there). Any other return type — including
    // `!T` and `?T` — needs a return on every path. An unresolved
    // (error) return type already produced a diagnostic.
    const bool exempt = ret == type_id::void_ || is_error(ret) ||
                        (_cx.types.is_error_union(ret) &&
                         _cx.types.info(ret).elem == type_id::void_);
    if (!returns && !exempt) {
      error(d.name_token,
            "function '" + std::string(_cx.names.text(d.name)) +
                "' is missing a return value");
    }
  }

  std::string fn_signature(def_id id) {
    const def &f = _cx.defs.get(id);
    std::string s =
        f.kind == def_kind::extern_fn ? "extern fn " : "fn ";
    s += std::string(_cx.names.text(f.name));
    s += "(";
    bool first = true;
    for (const def &p : _cx.defs.slice(f.first_child, f.child_count)) {
      if (p.kind != def_kind::param)
        continue;
      if (!first)
        s += ", ";
      first = false;
      s += std::string(_cx.names.text(p.name)) + ": " +
           _cx.type_name(p.type);
    }
    s += "): ";
    if (_cx.types.is_compound(f.type) && _cx.types.is_fn(f.type))
      s += _cx.type_name(_cx.types.info(f.type).elem);
    else
      s += "?";
    return s;
  }

  const local_slot *lookup_local(name_id name) const {
    for (auto it = _locals.rbegin(); it != _locals.rend(); ++it) {
      const auto found = it->find(name);
      if (found != it->end())
        return &found->second;
    }
    return nullptr;
  }

  // Root const binding of a field/index/deref chain, if any: walk to
  // the innermost operand; a `const` local whose type is not a pointer
  // makes the whole chain immutable. A const pointer binding is fine:
  // it aliases mutable pointee storage. Sets `root_tok` to the root
  // identifier's token when the chain is const-rooted.
  bool const_rooted(node_id target, token_id &root_tok) {
    node_id cur = target;
    while (_tree.tag(cur) == node_tag::field_access ||
           _tree.tag(cur) == node_tag::index ||
           _tree.tag(cur) == node_tag::deref)
      cur = _tree.lhs(cur);
    if (_tree.tag(cur) != node_tag::identifier)
      return false;
    root_tok = _tree.main_token(cur);
    const local_slot *slot = lookup_local(intern_token(root_tok));
    return slot != nullptr && slot->is_const &&
           !_cx.types.is_pointer(slot->type);
  }

  // File visibility for top-level defs reached through the shared module
  // scope: same-file use is always allowed; cross-file use requires the
  // declaration to be public (public{}/lone public in its file).
  bool check_visible(const def &d, token_id tok) {
    if (d.is_public || d.file == _file || d.file == file_id::none)
      return true;
    error(tok, "'" + std::string(_cx.names.text(d.name)) +
                   "' is private to another file");
    return false;
  }

  struct frame_guard {
    body_checker &c;
    explicit frame_guard(body_checker &cc) : c(cc) {
      c._locals.emplace_back();
    }
    ~frame_guard() { c._locals.pop_back(); }
  };

  // Returns true when control cannot fall through the end of the block
  // (some statement on every path returns). Statements after a return
  // are still checked so dead code keeps its diagnostics.
  bool check_block(node_id block, type_id ret) {
    frame_guard frame(*this);
    bool returns = false;
    for (node_id stmt :
         _tree.range<node_id>(_tree.data_range(block))) {
      if (check_stmt(stmt, ret))
        returns = true;
    }
    return returns;
  }

  bool check_stmt(node_id stmt, type_id ret) {
    switch (_tree.tag(stmt)) {
    case node_tag::return_stmt: {
      const auto value = _tree.lhs(stmt);
      if (ret == type_id::void_) {
        if (value != node_id::none)
          error(_tree.main_token(stmt),
                 "void function cannot return a value");
        return true;
      }
      if (value == node_id::none) {
        // Bare `return true;` is success for `!void`.
        if (!is_error(ret) && _cx.types.is_error_union(ret)) {
          const type_id elem = _cx.types.info(ret).elem;
          if (elem == type_id::void_)
            return true;
        }
        error(_tree.main_token(stmt), "function must return a value");
        return true;
      }
      if (_tree.tag(value) == node_tag::none_literal) {
        if (!accepts_none(ret))
          error(_tree.main_token(stmt), "cannot return none from " +
                                             _cx.type_name(ret) + " function");
        return true;
      }
      if (_tree.tag(value) == node_tag::error_value) {
        if (!check_error_value(value))
          return true;
        if (!accepts_error_value(ret))
          error(_tree.main_token(stmt),
                "cannot return an error from " + _cx.type_name(ret) +
                    " function");
        return true;
      }
      const type_id got = infer(value);
      if (!assignable(got, ret) && !literal_compatible(value, ret)) {
        error(_tree.main_token(stmt),
              "cannot return " + _cx.type_name(got) + " from " +
                  _cx.type_name(ret) + " function");
      }
      return true;
    }
    case node_tag::expr_stmt:
      (void)infer(_tree.lhs(stmt));
      return false;
    case node_tag::const_decl:
    case node_tag::var_decl:
    case node_tag::let_decl: {
      const token_id name_tok = _tree.main_token(stmt);
      const name_id name = intern_token(name_tok);
      if (!is_valid(name) || _locals.back().contains(name)) {
        error(name_tok, "invalid or duplicate local");
        return false;
      }
      const auto type_node = _tree.lhs(stmt);
      const auto init = _tree.rhs(stmt);
      if (init == node_id::none && _tree.tag(stmt) != node_tag::let_decl) {
        error(name_tok, "local is missing an initializer");
        return false;
      }
      if (init == node_id::none) {
        // `let x: T;` reserves uninitialized storage (e.g. buffers).
        if (type_node == node_id::none) {
          error(name_tok, "cannot infer the type of an uninitialized binding");
          return false;
        }
        const type_id declared_uninit = resolve_body_type(type_node);
        if (is_error(declared_uninit))
          return false;
        _locals.back()[name] = local_slot{declared_uninit,
                                          _tree.tag(stmt) ==
                                              node_tag::const_decl,
                                          def_id::none, _file, name_tok};
        return false;
      }
      if (_tree.tag(init) == node_tag::error_value) {
        if (!check_error_value(init))
          return false;
        if (type_node == node_id::none) {
          error(name_tok,
                "cannot infer the type of an error; annotate the binding");
          return false;
        }
        const type_id declared_err = resolve_body_type(type_node);
        if (is_error(declared_err))
          return false;
        if (!_cx.types.is_error_union(declared_err)) {
          error(name_tok, "cannot initialize " +
                              _cx.type_name(declared_err) + " with an error");
          return false;
        }
        _locals.back()[name] = local_slot{declared_err,
                                          _tree.tag(stmt) ==
                                              node_tag::const_decl,
                                          def_id::none, _file, name_tok};
        return false;
      }
      if (_tree.tag(init) == node_tag::none_literal) {
        if (type_node == node_id::none) {
          error(name_tok,
                "cannot infer the type of 'none'; annotate the binding");
          return false;
        }
        const type_id declared_none = resolve_body_type(type_node);
        if (is_error(declared_none))
          return false;
        if (!accepts_none(declared_none)) {
          error(name_tok, "cannot initialize " +
                              _cx.type_name(declared_none) + " with none");
          return false;
        }
        _locals.back()[name] = local_slot{declared_none,
                                          _tree.tag(stmt) ==
                                              node_tag::const_decl,
                                          def_id::none, _file, name_tok};
        return false;
      }
      type_id declared = type_id::error;
      type_id got = type_id::error;
      if (type_node == node_id::none) {
        got = infer(init);
        declared = got;
      } else {
        declared = resolve_body_type(type_node);
        got = infer(init);
      }
      if (!assignable(got, declared) && !literal_compatible(init, declared)) {
        error(name_tok, "cannot initialize " + _cx.type_name(declared) +
                            " with " + _cx.type_name(got));
        return false;
      }
      _locals.back()[name] =
          local_slot{declared, _tree.tag(stmt) == node_tag::const_decl,
                     def_id::none, _file, name_tok};
      return false;
    }
    case node_tag::assign: {
      const auto target = _tree.lhs(stmt);
      const auto value = _tree.rhs(stmt);
      if (_tree.tag(target) == node_tag::field_access ||
          _tree.tag(target) == node_tag::index ||
          _tree.tag(target) == node_tag::deref) {
        token_id root_tok = token_id::none;
        if (const_rooted(target, root_tok)) {
          error(root_tok, "cannot assign to constant '" +
                              std::string(_text(root_tok)) + "'");
          (void)infer(value);
          return false;
        }
        const type_id want = lvalue_type(target);
        if (_tree.tag(value) == node_tag::none_literal) {
          if (!accepts_none(want)) {
            error(_tree.main_token(stmt),
                  "cannot assign none to field of type " +
                      _cx.type_name(want));
          }
          return false;
        }
        if (_tree.tag(value) == node_tag::error_value) {
          if (!check_error_value(value))
            return false;
          if (!accepts_error_value(want)) {
            error(_tree.main_token(stmt),
                  "cannot assign an error to field of type " +
                      _cx.type_name(want));
          }
          return false;
        }
        const type_id got = infer(value);
        if (!assignable(got, want) && !literal_compatible(value, want)) {
          error(_tree.main_token(stmt),
                "cannot assign " + _cx.type_name(got) + " to field of type " +
                    _cx.type_name(want));
        }
        return false;
      }
      const token_id target_tok = _tree.main_token(target);
      const name_id name = intern_token(target_tok);
      const local_slot *slot = lookup_local(name);
      local_slot global_slot{type_id::error, false};
      if (slot == nullptr) {
        const auto found = _scope.lookup(name);
        if (found) {
          const def &gd = _cx.defs.get(*found);
          if (gd.kind == def_kind::const_) {
            error(target_tok, "cannot assign to constant '" +
                                  std::string(_text(target_tok)) + "'");
            (void)infer(value);
            return false;
          }
          if (gd.kind == def_kind::static_) {
            if (!check_visible(gd, target_tok)) {
              (void)infer(value);
              return false;
            }
            global_slot =
                local_slot{gd.type, false, *found, gd.file, gd.name_token};
            slot = &global_slot;
          }
        }
      }
      if (slot == nullptr) {
        error(target_tok, "assignment to unknown variable '" +
                              std::string(_text(target_tok)) + "'");
        (void)infer(value);
        return false;
      }
      if (slot->is_const) {
        error(target_tok, "cannot assign to constant '" +
                              std::string(_text(target_tok)) + "'");
        (void)infer(value);
        return false;
      }
      if (_tree.tag(value) == node_tag::none_literal) {
        if (!accepts_none(slot->type)) {
          error(_tree.main_token(stmt), "cannot assign none to " +
                                            _cx.type_name(slot->type));
        }
        return false;
      }
      if (_tree.tag(value) == node_tag::error_value) {
        if (!check_error_value(value))
          return false;
        if (!accepts_error_value(slot->type)) {
          error(_tree.main_token(stmt), "cannot assign an error to " +
                                            _cx.type_name(slot->type));
        }
        return false;
      }
      const type_id got = infer(value);
      if (!assignable(got, slot->type) &&
          !literal_compatible(value, slot->type)) {
        error(_tree.main_token(stmt),
              "cannot assign " + _cx.type_name(got) + " to " +
                  _cx.type_name(slot->type));
      }
      return false;
    }
    case node_tag::if_simple: {
      const type_id simple_cond = infer(_tree.lhs(stmt));
      if (!is_error(simple_cond) && _cx.types.is_optional(simple_cond)) {
        error(_tree.main_token(stmt), "if on optional needs a capture");
      } else {
        check_cond(_tree.lhs(stmt));
      }
      check_block(_tree.rhs(stmt), ret);
      return false;
    }
    case node_tag::if_full: {
      const auto extra =
          _tree.extra<ast::if_extra>(_tree.rhs_extra(stmt));
      const type_id cond = infer(_tree.lhs(stmt));
      const bool bad = is_error(cond);
      const bool is_opt = !bad && _cx.types.is_optional(cond);
      if (extra.capture != ast::token_id::none && !is_opt && !bad) {
        error(extra.capture, "capture on non-optional condition");
      }
      if (is_opt && extra.capture == ast::token_id::none) {
        error(_tree.main_token(stmt), "if on optional needs a capture");
      }
      bool else_returns = false;
      if (extra.else_block != node_id::none) {
        if (_tree.tag(extra.else_block) == node_tag::block)
          else_returns = check_block(extra.else_block, ret);
        else
          else_returns = check_stmt_chain(extra.else_block, ret);
      }
      bool then_returns = false;
      if (is_opt) {
        if (extra.capture == ast::token_id::none) {
          then_returns = check_block(extra.then_block, ret);
        } else {
          frame_guard captured(*this);
          const type_id elem = _cx.types.info(cond).elem;
          const name_id cname = intern_token(extra.capture);
          _locals.back()[cname] =
              local_slot{elem, false, def_id::none, _file, extra.capture};
          note_use(extra.capture,
                   "capture " + std::string(_text(extra.capture)) + ": " +
                       _cx.type_name(elem),
                   def_id::none, _file, extra.capture);
          then_returns = check_block(extra.then_block, ret);
        }
      } else {
        if (!bad && cond != type_id::bool_) {
          error(_tree.main_token(stmt), "condition must be a boolean");
        }
        then_returns = check_block(extra.then_block, ret);
      }
      // Definitely returns only when both arms exist and both return.
      return extra.else_block != node_id::none && then_returns &&
             else_returns;
    }
    case node_tag::while_stmt: {
      check_cond(_tree.lhs(stmt));
      ++_loop_depth;
      const bool body_returns = check_block(_tree.rhs(stmt), ret);
      --_loop_depth;
      // A constant-true loop whose body always returns never falls
      // through (`while (true) { return ...; }`). Other loops may run
      // zero times, so they never count as returning.
      const node_id cond_node = _tree.lhs(stmt);
      const bool constant_true =
          _tree.tag(cond_node) == node_tag::bool_literal &&
          _text(_tree.main_token(cond_node)) == "true";
      return constant_true && body_returns;
    }
    case node_tag::while_let: {
      const auto extra =
          _tree.extra<ast::while_extra>(_tree.rhs_extra(stmt));
      const type_id cond = infer(_tree.lhs(stmt));
      const bool bad = is_error(cond);
      const bool is_opt = !bad && _cx.types.is_optional(cond);
      if (extra.capture != ast::token_id::none && !is_opt && !bad) {
        error(extra.capture, "capture on non-optional condition");
      }
      if (!is_opt && !bad) {
        error(_tree.main_token(stmt),
              "while-let needs an optional condition");
      }
      ++_loop_depth;
      if (is_opt) {
        frame_guard captured(*this);
        const type_id elem = _cx.types.info(cond).elem;
        const name_id cname = intern_token(extra.capture);
        _locals.back()[cname] =
            local_slot{elem, false, def_id::none, _file, extra.capture};
        note_use(extra.capture,
                 "capture " + std::string(_text(extra.capture)) + ": " +
                     _cx.type_name(elem),
                 def_id::none, _file, extra.capture);
        check_block(extra.body, ret);
      } else {
        check_block(extra.body, ret);
      }
      --_loop_depth;
      return false;
    }
    case node_tag::for_stmt: {
      const auto extra =
          _tree.extra<ast::for_extra>(_tree.rhs_extra(stmt));
      frame_guard loop(*this);
      check_stmt(_tree.lhs(stmt), ret);
      check_cond(extra.cond);
      ++_loop_depth;
      check_block(extra.body, ret);
      --_loop_depth;
      check_stmt(extra.step, ret);
      return false;
    }
    case node_tag::break_stmt:
    case node_tag::continue_stmt:
      if (_loop_depth == 0)
        error(_tree.main_token(stmt), "break or continue outside of a loop");
      return false;
    case node_tag::defer_stmt:
    case node_tag::errdefer_stmt:
      (void)infer(_tree.lhs(stmt));
      return false;
    case node_tag::block:
      return check_block(stmt, ret);
    default:
      error(_tree.main_token(stmt), "statement is not supported yet");
      return false;
    }
  }

  // else-if chains nest ifs where a block is expected.
  bool check_stmt_chain(node_id n, type_id ret) {
    if (_tree.tag(n) == node_tag::if_simple ||
        _tree.tag(n) == node_tag::if_full)
      return check_stmt(n, ret);
    return check_block(n, ret);
  }

  void check_cond(node_id cond) {
    const type_id got = infer(cond);
    if (got != type_id::bool_ && got != type_id::error)
      error(_tree.main_token(cond), "condition must be a boolean");
  }

  type_id subst_type(type_id t, std::span<const type_id> args) {
    if (is_error(t) || !_cx.types.is_compound(t))
      return t;
    const type_info ti = _cx.types.info(t);
    switch (ti.kind) {
    case type_kind::generic_param: {
      if (ti.length < args.size())
        return args[ti.length];
      return t;
    }
    case type_kind::pointer:
      return _cx.types.pointer_to(subst_type(ti.elem, args));
    case type_kind::array:
      return _cx.types.array_of(subst_type(ti.elem, args), ti.length);
    case type_kind::optional:
      return _cx.types.optional_of(subst_type(ti.elem, args));
    case type_kind::error_union:
      return _cx.types.error_union_of(subst_type(ti.elem, args));
    case type_kind::struct_: {
      if (ti.args_count == 0)
        return t;
      std::vector<type_id> mapped;
      for (type_id a : _cx.types.args(t))
        mapped.push_back(subst_type(a, args));
      return _cx.types.struct_type(ti.def, mapped);
    }
    default:
      return t;
    }
  }

  type_id resolve_body_type(node_id n) {
    switch (_tree.tag(n)) {
    case node_tag::type_pointer:
      return _cx.types.pointer_to(resolve_body_type(_tree.lhs(n)));
    case node_tag::type_name: {
      const token_id tok = _tree.main_token(n);
      const name_id name = intern_token(tok);
      const type_id builtin = _cx.builtin_type(name);
      if (builtin != type_id::invalid)
        return builtin;
      for (std::size_t i = 0; i < _generic_param_names.size(); ++i) {
        if (_generic_param_names[i] == name)
          return _cx.types.generic_param(static_cast<std::uint32_t>(i));
      }
      const auto found = _scope.lookup(name);
      if (found && _cx.defs.get(*found).kind == def_kind::struct_) {
        const def &sd = _cx.defs.get(*found);
        if (!check_visible(sd, tok))
          return type_id::error;
        if (sd.generic_count != 0) {
          error(tok, "generic struct '" + std::string(_text(tok)) +
                         "' used without arguments");
          return type_id::error;
        }
        return _cx.types.struct_type(*found, {});
      }
      if (found && _cx.defs.get(*found).kind == def_kind::type_alias) {
        if (!check_visible(_cx.defs.get(*found), tok))
          return type_id::error;
        const type_id at = _cx.defs.get(*found).type;
        if (at == type_id::invalid || is_error(at)) {
          error(tok, "unknown type '" + std::string(_text(tok)) + "'");
          return type_id::error;
        }
        return at;
      }
      if (found) {
        error(tok, "'" + std::string(_text(tok)) + "' is not a type");
        return type_id::error;
      }
      error(tok, "unknown type '" + std::string(_text(tok)) + "'");
      return type_id::error;
    }
    case node_tag::type_generic: {
      const node_id base = layout::generic_base(_tree, n);
      if (_tree.tag(base) != node_tag::type_name) {
        error(_tree.main_token(n), "generic arguments require a named type");
        return type_id::error;
      }
      const token_id tok = _tree.main_token(base);
      const name_id name = intern_token(tok);
      const auto found = _scope.lookup(name);
      if (!found || _cx.defs.get(*found).kind != def_kind::struct_) {
        error(tok, "unknown type '" + std::string(_text(tok)) + "'");
        return type_id::error;
      }
      if (!check_visible(_cx.defs.get(*found), tok))
        return type_id::error;
      std::vector<type_id> args;
      for (node_id a : layout::generic_args(_tree, n))
        args.push_back(resolve_body_type(a));
      const def &sd = _cx.defs.get(*found);
      if (args.size() != sd.generic_count) {
        error(tok,
              "wrong number of generic arguments for '" +
                  std::string(_text(tok)) + "'");
        return type_id::error;
      }
      return _cx.types.struct_type(*found, args);
    }
    case node_tag::type_path:
      error(_tree.main_token(n), "qualified type paths are not supported yet");
      return type_id::error;
    case node_tag::type_optional: {
      const type_id inner = resolve_body_type(layout::inner_type(_tree, n));
      if (is_error(inner))
        return type_id::error;
      if (inner == type_id::void_) {
        error(_tree.main_token(n), "optional void is not a type");
        return type_id::error;
      }
      return _cx.types.optional_of(inner);
    }
    case node_tag::type_error_union: {
      const type_id inner = resolve_body_type(layout::inner_type(_tree, n));
      if (is_error(inner))
        return type_id::error;
      return _cx.types.error_union_of(inner);
    }
    case node_tag::type_array: {
      const type_id elem = resolve_body_type(layout::array_elem(_tree, n));
      if (is_error(elem))
        return type_id::error;
      const auto len_node = layout::array_len(_tree, n);
      if (_tree.tag(len_node) != node_tag::int_literal) {
        error(_tree.main_token(n), "array length must be an integer literal");
        return type_id::error;
      }
      const auto word = _text(_tree.main_token(len_node));
      const auto parsed = parse_unsigned_literal(word);
      if (!parsed || *parsed > std::numeric_limits<std::uint32_t>::max()) {
        error(_tree.main_token(n), "array length must be an integer literal");
        return type_id::error;
      }
      return _cx.types.array_of(elem, static_cast<std::uint32_t>(*parsed));
    }
    default:
      error(_tree.main_token(n), "expected a type");
      return type_id::error;
    }
  }

  // Untyped literals coerce to any matching kind; codegen checks ranges.
  // String literals decay to `u8` slices (their length is known).
  bool is_u8_slice(type_id t) {
    if (!_cx.types.is_struct(t))
      return false;
    const type_info ti = _cx.types.info(t);
    const def &sd = _cx.defs.get(ti.def);
    if (sd.name != _cx.names.intern("slice"))
      return false;
    const auto args = _cx.types.args(t);
    if (args.size() != 1)
      return false;
    return args[0] == _cx.builtin_type(_cx.names.intern("u8"));
  }

  bool literal_compatible(node_id init, type_id want) {
    if (is_error(want))
      return true;
    // Unwrap optional/error-union: `return 1` from `!usize` checks against `usize`.
    if (_cx.types.is_compound(want)) {
      const type_info ti = _cx.types.info(want);
      if (ti.kind == type_kind::optional ||
          ti.kind == type_kind::error_union)
        return literal_compatible(init, ti.elem);
    }
    switch (_tree.tag(init)) {
    case node_tag::int_literal:
      return is_integer(want);
    case node_tag::float_literal:
      return is_float(want);
    case node_tag::char_literal:
      return is_integer(want);
    case node_tag::string_literal:
      return is_u8_slice(want);
    default:
      return false;
    }
  }

  bool accepts_error_value(type_id want) {
    return is_error(want) || _cx.types.is_error_union(want) ||
           is_error_value(want);
  }

  bool accepts_none(type_id want) {
    if (is_error(want) || _cx.types.is_optional(want))
      return true;
    if (!_cx.types.is_compound(want))
      return false;
    const type_info ti = _cx.types.info(want);
    // `!?T` is an error union whose payload is optional.
    if (ti.kind == type_kind::error_union &&
        _cx.types.is_compound(ti.elem) &&
        _cx.types.info(ti.elem).kind == type_kind::optional)
      return true;
    return false;
  }

  bool check_error_value(node_id n) {
    const token_id tok = _tree.main_token(n);
    const name_id name = intern_token(tok);
    const auto found = _scope.lookup(name);
    if (found && _cx.defs.get(*found).kind == def_kind::error_name) {
      if (!check_visible(_cx.defs.get(*found), tok))
        return false;
      return true;
    }
    error(tok, "unknown error '" + std::string(_text(tok)) + "'");
    return false;
  }

  // The type of an assignment target that is not a plain variable.
  // Returns error on failure (after reporting).
  type_id lvalue_type(node_id target) {
    const auto tag = _tree.tag(target);
    if (tag == node_tag::field_access)
      return infer(target);
    if (tag == node_tag::deref) {
      const type_id inner = infer(_tree.lhs(target));
      if (is_error(inner))
        return type_id::error;
      if (!_cx.types.is_pointer(inner)) {
        error(_tree.main_token(target),
              "cannot assign through a non-pointer");
        return type_id::error;
      }
      return _cx.types.elem_of(inner);
    }
    if (tag == node_tag::index) {
      const type_id base = infer(_tree.lhs(target));
      const type_id idx = infer(_tree.rhs(target));
      if (is_error(base) || is_error(idx))
        return type_id::error;
      if (!is_integer(idx)) {
        error(_tree.main_token(target), "index must be an integer");
        return type_id::error;
      }
      if (_cx.types.is_array(base))
        return _cx.types.elem_of(base);
      if (_cx.types.is_pointer(base))
        return _cx.types.elem_of(base);
      error(_tree.main_token(target), "cannot assign through a non-array");
      return type_id::error;
    }
    return type_id::error;
  }

  resolved_def lookup_field(type_id struct_type, token_id field_tok) {
    const type_info ti = _cx.types.info(struct_type);
    const def &sd = _cx.defs.get(ti.def);
    const name_id fname = intern_token(field_tok);
    const auto fields = _cx.defs.slice(sd.first_child, sd.child_count);
    for (std::size_t fi = 0; fi < fields.size(); ++fi) {
      if (fields[fi].kind == def_kind::field && fields[fi].name == fname)
        return resolved_def{def_id_at(sd.first_child, fi), &fields[fi]};
    }
    return resolved_def{};
  }

  type_id field_type_of(type_id struct_type, token_id field_tok) {
    const resolved_def found = lookup_field(struct_type, field_tok);
    const def *f = found.ptr;
    if (f == nullptr) {
      error(field_tok, "unknown field '" + std::string(_text(field_tok)) + "'");
      return type_id::error;
    }
    note_use(field_tok, "field " + std::string(_text(field_tok)) + ": " +
                            _cx.type_name(f->type),
             found.id);
    const type_info ti = _cx.types.info(struct_type);
    if (ti.args_count == 0)
      return f->type;
    return subst_type(f->type, _cx.types.args(struct_type));
  }

  type_id infer(node_id n) {
    switch (_tree.tag(n)) {
    case node_tag::int_literal:
      return type_id::i32;
    case node_tag::float_literal:
      return type_id::f64;
    case node_tag::string_literal:
      return _cx.types.pointer_to(_cx.builtin_type(intern_u8()));
    case node_tag::bool_literal:
      return type_id::bool_;
    case node_tag::char_literal:
      return type_id::u8;
    case node_tag::identifier: {
      const token_id name_tok = _tree.main_token(n);
      const name_id name = intern_token(name_tok);
      if (const local_slot *local = lookup_local(name)) {
        note_use(name_tok, "local " + std::string(_text(name_tok)) + ": " +
                               _cx.type_name(local->type),
                 local->def, local->def_file, local->def_token);
        return local->type;
      }
      if (const auto found = _scope.lookup(name)) {
        const def &gd = _cx.defs.get(*found);
        if (gd.kind == def_kind::const_ || gd.kind == def_kind::static_) {
          if (!check_visible(gd, name_tok))
            return type_id::error;
          note_use(name_tok, "global " + std::string(_text(name_tok)) + ": " +
                                 _cx.type_name(gd.type),
                   *found);
          return gd.type;
        }
      }
      error(name_tok,
            "unknown variable '" + std::string(_text(name_tok)) + "'");
      return type_id::error;
    }
    case node_tag::cast: {
      const type_id from = infer(_tree.lhs(n));
      const type_id to = resolve_body_type(_tree.rhs(n));
      if (is_error(from) || is_error(to))
        return type_id::error;
      // Casts to/from a generic placeholder (e.g. `0 as T`) check out at
      // monomorphization time.
      if (_cx.types.is_generic_param(from) ||
          _cx.types.is_generic_param(to))
        return to;
      const bool numeric = is_numeric(from) && is_numeric(to);
      const bool ptr = _cx.types.is_pointer(from) && _cx.types.is_pointer(to);
      const bool to_ptr =
          is_integer(from) && _cx.types.is_pointer(to);
      const bool of_ptr =
          _cx.types.is_pointer(from) && is_integer(to);
      if (!numeric && !ptr && !to_ptr && !of_ptr) {
        error(_tree.main_token(n), "cannot cast " + _cx.type_name(from) +
                                       " to " + _cx.type_name(to));
        return type_id::error;
      }
      return to;
    }
    case node_tag::address_of: {
      const node_id base = _tree.lhs(n);
      const auto tag = _tree.tag(base);
      if (tag != node_tag::identifier && tag != node_tag::field_access &&
          tag != node_tag::index && tag != node_tag::deref) {
        error(_tree.main_token(n), "cannot take the address of this value");
        return type_id::error;
      }
      // The type system has no const-pointee types, so a pointer to a
      // const local would silently allow mutation through it. Diagnose
      // at address-of instead: a plain const identifier always, and a
      // field/index/deref chain rooted at a non-pointer const local.
      // A const pointer binding may still have its pointee addressed
      // (`&p.x`, `&*p`).
      if (tag == node_tag::identifier) {
        const name_id base_name = intern_token(_tree.main_token(base));
        if (const local_slot *local = lookup_local(base_name);
            local != nullptr && local->is_const) {
          error(_tree.main_token(n),
                "cannot take the address of const '" +
                    std::string(_text(_tree.main_token(base))) + "'");
          return type_id::error;
        }
      } else {
        token_id root_tok = token_id::none;
        if (const_rooted(base, root_tok)) {
          error(_tree.main_token(n),
                "cannot take the address of const '" +
                    std::string(_text(root_tok)) + "'");
          return type_id::error;
        }
      }
      const type_id inner = infer(base);
      if (is_error(inner))
        return type_id::error;
      return _cx.types.pointer_to(inner);
    }
    case node_tag::index: {
      const type_id base = infer(_tree.lhs(n));
      const type_id idx = infer(_tree.rhs(n));
      if (is_error(base) || is_error(idx))
        return type_id::error;
      if (!is_integer(idx)) {
        error(_tree.main_token(n), "index must be an integer");
        return type_id::error;
      }
      if (_cx.types.is_array(base))
        return _cx.types.elem_of(base);
      if (_cx.types.is_pointer(base))
        return _cx.types.elem_of(base);
      error(_tree.main_token(n), "cannot index non-array value");
      return type_id::error;
    }
    case node_tag::deref: {
      const type_id inner = infer(_tree.lhs(n));
      if (is_error(inner))
        return type_id::error;
      if (!_cx.types.is_pointer(inner)) {
        error(_tree.main_token(n), "cannot dereference a non-pointer");
        return type_id::error;
      }
      return _cx.types.elem_of(inner);
    }
    case node_tag::neg: {
      const type_id inner = infer(_tree.lhs(n));
      if (!is_numeric(inner) && inner != type_id::error &&
          !_cx.types.is_generic_param(inner))
        error(_tree.main_token(n), "unary '-' needs a number");
      return inner;
    }
    case node_tag::logical_not: {
      const type_id inner = infer(_tree.lhs(n));
      if (inner != type_id::bool_ && inner != type_id::error)
        error(_tree.main_token(n), "'!' needs a boolean");
      return type_id::bool_;
    }
    case node_tag::add:
    case node_tag::sub:
    case node_tag::mul:
    case node_tag::div:
    case node_tag::rem: {
      const type_id lhs = infer(_tree.lhs(n));
      const type_id rhs = infer(_tree.rhs(n));
      if (is_error(lhs) || is_error(rhs))
        return type_id::error;
      const bool tag_is_add = _tree.tag(n) == node_tag::add;
      const bool tag_is_sub = _tree.tag(n) == node_tag::sub;
      const bool lhs_ptr = _cx.types.is_pointer(lhs);
      const bool rhs_ptr = _cx.types.is_pointer(rhs);
      if (lhs_ptr || rhs_ptr) {
        // Pointer arithmetic: pointer +/- integer. Anything else
        // (pointer-pointer, *, /, %) is rejected.
        const bool ok_shape =
            (tag_is_add || tag_is_sub) &&
            ((lhs_ptr && is_integer(rhs)) || (rhs_ptr && is_integer(lhs)));
        if (!ok_shape) {
          error(_tree.main_token(n),
                "pointer arithmetic needs + or - with an integer offset");
          return type_id::error;
        }
        return lhs_ptr ? lhs : rhs;
      }
      if (!is_numeric(lhs) || !is_numeric(rhs)) {
        // Generic placeholders (e.g. `T` in `fn min<T>`) are assumed
        // numeric; monomorphization will check concrete types.
        if (_cx.types.is_generic_param(lhs))
          return lhs;
        if (_cx.types.is_generic_param(rhs))
          return rhs;
        error(_tree.main_token(n), "arithmetic needs numbers");
        return type_id::error;
      }
      if (is_float(lhs) || is_float(rhs))
        // f32 op f32 stays f32; any other float mix promotes to f64.
        return (lhs == type_id::f32 && rhs == type_id::f32) ? type_id::f32
                                                            : type_id::f64;
      return lhs;
    }
    case node_tag::eq:
    case node_tag::ne:
    case node_tag::lt:
    case node_tag::le:
    case node_tag::gt:
    case node_tag::ge: {
      const type_id lhs = infer(_tree.lhs(n));
      const type_id rhs = infer(_tree.rhs(n));
      if (is_error_value(lhs) && is_error_value(rhs) &&
          (_tree.tag(n) == node_tag::eq || _tree.tag(n) == node_tag::ne))
        return type_id::bool_;
      // Pointer equality: `p == 0 as u8*`, `a == b` for same pointee.
      if ((_tree.tag(n) == node_tag::eq || _tree.tag(n) == node_tag::ne) &&
          _cx.types.is_pointer(lhs) && _cx.types.is_pointer(rhs)) {
        const type_id lhs_elem = _cx.types.elem_of(lhs);
        const type_id rhs_elem = _cx.types.elem_of(rhs);
        // Generic placeholders (and pointers to them) stay permissive:
        // their concrete pointee is only known at monomorphization.
        if (!_cx.types.is_generic_param(lhs) &&
            !_cx.types.is_generic_param(rhs) &&
            !_cx.types.is_generic_param(lhs_elem) &&
            !_cx.types.is_generic_param(rhs_elem) && lhs_elem != rhs_elem) {
          error(_tree.main_token(n),
                "cannot compare " + _cx.type_name(lhs) + " with " +
                    _cx.type_name(rhs) +
                    ": pointer operands must have the same pointee type");
        }
        return type_id::bool_;
      }
      // Generic placeholders compare like their concrete types will.
      if (_cx.types.is_generic_param(lhs) ||
          _cx.types.is_generic_param(rhs))
        return type_id::bool_;
      if ((!is_numeric(lhs) || !is_numeric(rhs)) &&
          lhs != type_id::error && rhs != type_id::error)
        error(_tree.main_token(n), "comparisons need numbers");
      return type_id::bool_;
    }
    case node_tag::logical_and:
    case node_tag::logical_or: {
      const type_id lhs = infer(_tree.lhs(n));
      const type_id rhs = infer(_tree.rhs(n));
      if ((lhs != type_id::bool_ && lhs != type_id::error) ||
          (rhs != type_id::bool_ && rhs != type_id::error))
        error(_tree.main_token(n), "logical operators need booleans");
      return type_id::bool_;
    }
    case node_tag::none_literal:
      error(_tree.main_token(n), "cannot infer the type of 'none' here");
      return type_id::error;
    case node_tag::error_value:
      if (!check_error_value(n))
        return type_id::error;
      return type_id::error_value;
    case node_tag::size_of: {
      const type_id inner = resolve_body_type(_tree.lhs(n));
      if (is_error(inner))
        return type_id::error;
      return _cx.builtin_type(_cx.names.intern("usize"));
    }
    case node_tag::try_expr: {
      const node_id operand = _tree.lhs(n);
      if (_tree.tag(operand) == node_tag::error_value) {
        if (!check_error_value(operand))
          return type_id::error;
        if (is_error(_fn_ret) || !_cx.types.is_error_union(_fn_ret)) {
          error(_tree.main_token(n),
                "cannot propagate an error from a non-error-union function");
          return type_id::error;
        }
        return _cx.types.info(_fn_ret).elem;
      }
      const type_id inner = infer(operand);
      if (is_error(inner))
        return type_id::error;
      if (!_cx.types.is_error_union(inner)) {
        error(_tree.main_token(n), "try needs an error union");
        return type_id::error;
      }
      if (is_error(_fn_ret) || !_cx.types.is_error_union(_fn_ret)) {
        error(_tree.main_token(n),
              "cannot propagate an error from a non-error-union function");
        return type_id::error;
      }
      return _cx.types.info(inner).elem;
    }
    case node_tag::coalesce: {
      const node_id co_lhs = _tree.lhs(n);
      const node_id co_rhs = _tree.rhs(n);
      const auto co_tag = _tree.tag(co_rhs);
      if (co_tag == node_tag::return_stmt ||
          co_tag == node_tag::break_stmt ||
          co_tag == node_tag::continue_stmt) {
        const type_id co_base = infer(co_lhs);
        if (is_error(co_base))
          return type_id::error;
        if (!_cx.types.is_optional(co_base)) {
          error(_tree.main_token(n), "left of ?? must be an optional");
          return type_id::error;
        }
        if (co_tag == node_tag::break_stmt ||
            co_tag == node_tag::continue_stmt) {
          if (_loop_depth == 0) {
            error(_tree.main_token(co_rhs),
                  "break or continue outside of a loop");
            return type_id::error;
          }
          return _cx.types.info(co_base).elem;
        }
        const node_id co_val = _tree.lhs(co_rhs);
        if (co_val == node_id::none) {
          bool ok = _fn_ret == type_id::void_ || is_error(_fn_ret);
          if (!ok && _cx.types.is_error_union(_fn_ret))
            ok = _cx.types.info(_fn_ret).elem == type_id::void_;
          if (!ok)
            error(_tree.main_token(co_rhs), "cannot return from here");
          return _cx.types.info(co_base).elem;
        }
        const type_id co_got = infer(co_val);
        if (!is_error(co_got) && !is_error(_fn_ret) &&
            !assignable(co_got, _fn_ret)) {
          error(_tree.main_token(co_val),
                "cannot return " + _cx.type_name(co_got) + " from " +
                    _cx.type_name(_fn_ret) + " function");
        }
        return _cx.types.info(co_base).elem;
      }
      const type_id lhs = infer(_tree.lhs(n));
      const type_id rhs = infer(_tree.rhs(n));
      if (is_error(lhs) || is_error(rhs))
        return type_id::error;
      if (!_cx.types.is_optional(lhs)) {
        error(_tree.main_token(n), "left of ?? must be an optional");
        return type_id::error;
      }
      const type_id elem = _cx.types.info(lhs).elem;
      if (!assignable(rhs, elem) &&
          !literal_compatible(_tree.rhs(n), elem)) {
        error(_tree.main_token(n), "incompatible fallback for ??");
        return type_id::error;
      }
      return elem;
    }
    case node_tag::call:
      return infer_call(n);
    case node_tag::generic_call:
      return infer_generic_call(n);
    case node_tag::field_access: {
      // Module qualifier fallback: `libc.STDERR` where `libc` is a module
      // resolves to the global `STDERR`. Check before inferring the base
      // so we don't emit a spurious "unknown variable" for the module.
      if (_tree.tag(_tree.lhs(n)) == node_tag::identifier) {
        const name_id base_name =
            intern_token(_tree.main_token(_tree.lhs(n)));
        const name_id field_name = intern_token(_tree.main_token(n));
        if (lookup_local(base_name) == nullptr) {
          const auto bfound = _scope.lookup(base_name);
          const bool base_is_value =
              bfound && (_cx.defs.get(*bfound).kind == def_kind::struct_ ||
                         _cx.defs.get(*bfound).kind == def_kind::fn ||
                         _cx.defs.get(*bfound).kind == def_kind::extern_fn);
          if (!base_is_value) {
            const auto gfound = _scope.lookup(field_name);
            if (gfound) {
              const def &gd = _cx.defs.get(*gfound);
              if (gd.kind == def_kind::const_ ||
                  gd.kind == def_kind::static_) {
                if (!check_visible(gd, _tree.main_token(n)))
                  return type_id::error;
                note_use(_tree.main_token(n), fn_signature(*gfound),
                         *gfound);
                return gd.type;
              }
            }
          }
        }
      }
      const type_id base = infer(_tree.lhs(n));
      if (is_error(base))
        return type_id::error;
      // Auto-deref: `p.f` works when `p` is a pointer to a struct.
      type_id navigable = base;
      while (_cx.types.is_pointer(navigable))
        navigable = _cx.types.elem_of(navigable);
      if (!_cx.types.is_struct(navigable)) {
        error(_tree.main_token(n), "field access on non-struct value");
        return type_id::error;
      }
      return field_type_of(navigable, _tree.main_token(n));
    }
    case node_tag::struct_literal:
      return infer_struct_literal(n);
    default:
      error(_tree.main_token(n), "expression is not supported yet");
      return type_id::error;
    }
  }

  resolved_def lookup_method(def_id struct_def, name_id method_name) {
    for (std::uint32_t i = 1;
         i < static_cast<std::uint32_t>(_cx.defs.end_id()); ++i) {
      const def_id id = static_cast<def_id>(i);
      const def &d = _cx.defs.get(id);
      if (d.kind != def_kind::impl_)
        continue;
      const type_info iti = _cx.types.info(d.type);
      if (iti.def != struct_def)
        continue;
      const auto methods = _cx.defs.slice(d.first_child, d.child_count);
      for (std::size_t mi = 0; mi < methods.size(); ++mi) {
        if (methods[mi].kind == def_kind::fn &&
            methods[mi].name == method_name)
          return resolved_def{def_id_at(d.first_child, mi), &methods[mi]};
      }
    }
    return resolved_def{};
  }

  bool method_takes_receiver(const def *method) {
    return method->takes_receiver;
  }

  // Impl member visibility at external call sites: same-file calls are
  // always allowed; cross-file calls need the method public (declared
  // in a `public {}` sub-block of its impl).
  bool method_visible(const def *method, token_id tok) {
    if (method->is_public || method->file == _file ||
        method->file == file_id::none)
      return true;
    error(tok, "method '" + std::string(_cx.names.text(method->name)) +
                   "' is private to another file");
    return false;
  }

  type_id infer_static_call(node_id n, node_id type_node) {
    const type_id st = resolve_body_type(type_node);
    if (is_error(st))
      return type_id::error;
    if (!_cx.types.is_struct(st)) {
      error(_tree.main_token(n),
            "cannot call an associated function on a non-struct");
      return type_id::error;
    }
    const type_info bti = _cx.types.info(st);
    const std::span<const type_id> struct_args =
        bti.args_count == 0 ? std::span<const type_id>{}
                            : _cx.types.args(st);
    return infer_static_call_on(n, bti.def, struct_args);
  }

  type_id infer_static_call_on(node_id n, def_id struct_def,
                               std::span<const type_id> struct_args) {
    const auto callee = _tree.lhs(n);
    const token_id method_tok = _tree.main_token(callee);
    const name_id method_name = intern_token(method_tok);
    const def &sd = _cx.defs.get(struct_def);

    const resolved_def method_found =
        lookup_method(struct_def, method_name);
    const def *method = method_found.ptr;
    if (method == nullptr) {
      error(method_tok, "unknown method '" + std::string(_text(method_tok)) +
                            "' for struct '" +
                            std::string(_cx.names.text(sd.name)) + "'");
      return type_id::error;
    }
    if (!method_visible(method, method_tok))
      return type_id::error;
    note_use(method_tok,
             "method " + std::string(_text(method_tok)) + " of " +
                 std::string(_cx.names.text(sd.name)),
             method_found.id);

    if (method->generic_count != 0) {
      error(method_tok, "generic methods are not supported yet");
      return type_id::error;
    }
    if (method_takes_receiver(method)) {
      error(_tree.main_token(n), "method '" + std::string(_text(method_tok)) +
                                     "' needs a receiver value");
      return type_id::error;
    }

    const auto arg_range =
        _tree.extra<ast::call_extra>(_tree.rhs_extra(n)).args;
    const auto args = _tree.range<node_id>(arg_range);

    std::vector<type_id> expected;
    for (const def &pm :
         _cx.defs.slice(method->first_child, method->child_count)) {
      if (pm.kind != def_kind::param)
        continue;
      type_id pt = pm.type;
      if (!struct_args.empty())
        pt = subst_type(pt, struct_args);
      expected.push_back(pt);
    }

    if (args.size() != expected.size()) {
      error(_tree.main_token(n), "wrong number of arguments in call");
      return type_id::error;
    }

    std::size_t i = 0;
    for (node_id a : args) {
      if (_tree.tag(a) == node_tag::none_literal) {
        if (!accepts_none(expected[i]))
          error(_tree.main_token(a), "none is not a valid argument");
        ++i;
        continue;
      }
      if (_tree.tag(a) == node_tag::error_value) {
        if (!check_error_value(a)) {
          ++i;
          continue;
        }
        if (!accepts_error_value(expected[i]))
          error(_tree.main_token(a), "an error is not a valid argument");
        ++i;
        continue;
      }
      const type_id got = infer(a);
      if (!assignable(got, expected[i]) && !literal_compatible(a, expected[i])) {
        error(_tree.main_token(a), "argument type mismatch in call");
      }
      ++i;
    }

    type_id ret = _cx.types.info(method->type).elem;
    if (!struct_args.empty())
      ret = subst_type(ret, struct_args);
    return ret;
  }

  type_id infer_method_call(node_id n) {
    const auto callee = _tree.lhs(n);
    const token_id method_tok = _tree.main_token(callee);
    const name_id method_name = intern_token(method_tok);

    // Static call: `Type.method()` or `Type<Args>.method()`. A bare
    // identifier resolves as a value first so locals shadow types.
    if (_tree.tag(_tree.lhs(callee)) == node_tag::type_generic)
      return infer_static_call(n, _tree.lhs(callee));
    if (_tree.tag(_tree.lhs(callee)) == node_tag::identifier) {
      const name_id base_name = intern_token(_tree.main_token(_tree.lhs(callee)));
      if (lookup_local(base_name) == nullptr) {
        const auto found = _scope.lookup(base_name);
        if (found && _cx.defs.get(*found).kind == def_kind::struct_) {
          const def &sd = _cx.defs.get(*found);
          if (!check_visible(sd, _tree.main_token(_tree.lhs(callee))))
            return type_id::error;
          if (sd.generic_count != 0) {
            const token_id base_tok = _tree.main_token(_tree.lhs(callee));
          error(base_tok, "generic struct '" + std::string(_text(base_tok)) +
                              "' used without arguments");
            return type_id::error;
          }
          return infer_static_call_on(n, *found, {});
        }
        // Module qualifier fallback: `libc.malloc(x)` where `libc` is a
        // module (not a value) resolves to global `malloc`. Locals and
        // structs take precedence above; anything else with an unknown
        // base falls through to a global function lookup.
        const bool base_known =
            found || _cx.builtin_type(base_name) != type_id::invalid;
        if (!base_known) {
          const auto gfound = _scope.lookup(method_name);
          if (gfound) {
            const def &gt = _cx.defs.get(*gfound);
            if (gt.kind == def_kind::fn ||
                gt.kind == def_kind::extern_fn) {
              if (!check_visible(gt, method_tok))
                return type_id::error;
              // Reinterpret as a plain call to the global function.
              // Build expected/args from the outer call node `n`.
              note_use(method_tok, fn_signature(*gfound), *gfound);
              if (!_cx.types.is_compound(gt.type) ||
                  !_cx.types.is_fn(gt.type)) {
                error(_tree.main_token(n), "call target is not a function");
                return type_id::error;
              }
              const auto expected = _cx.types.args(gt.type);
              const auto arg_range =
                  _tree.extra<ast::call_extra>(_tree.rhs_extra(n)).args;
              const auto args = _tree.range<node_id>(arg_range);
              if (args.size() != expected.size()) {
                error(_tree.main_token(n),
                      "wrong number of arguments in call");
                return _cx.types.info(gt.type).elem;
              }
              std::size_t i = 0;
              for (node_id a : args) {
                if (_tree.tag(a) == node_tag::none_literal) {
                  if (!accepts_none(expected[i]))
                    error(_tree.main_token(a), "none is not a valid argument");
                  ++i;
                  continue;
                }
                if (_tree.tag(a) == node_tag::error_value) {
                  if (!check_error_value(a)) {
                    ++i;
                    continue;
                  }
                  if (!accepts_error_value(expected[i]))
                    error(_tree.main_token(a),
                          "an error is not a valid argument");
                  ++i;
                  continue;
                }
                const type_id got = infer(a);
                if (!assignable(got, expected[i]) &&
                    !literal_compatible(a, expected[i])) {
                  error(_tree.main_token(a),
                        "argument type mismatch in call");
                }
                ++i;
              }
              return _cx.types.info(gt.type).elem;
            }
          }
        }
      }
    }

    const type_id base = infer(_tree.lhs(callee));
    if (is_error(base))
      return type_id::error;
    type_id navigable = base;
    while (_cx.types.is_pointer(navigable))
      navigable = _cx.types.elem_of(navigable);
    if (!_cx.types.is_struct(navigable)) {
      error(method_tok, "cannot call method on non-struct value");
      return type_id::error;
    }

    const type_info bti = _cx.types.info(navigable);
    const def &sd = _cx.defs.get(bti.def);
    const std::span<const type_id> struct_args =
        bti.args_count == 0 ? std::span<const type_id>{}
                            : _cx.types.args(navigable);

    const resolved_def method_found = lookup_method(bti.def, method_name);
    const def *method = method_found.ptr;
    if (method == nullptr) {
      error(method_tok, "unknown method '" + std::string(_text(method_tok)) +
                            "' for struct '" +
                            std::string(_cx.names.text(sd.name)) + "'");
      return type_id::error;
    }
    if (!method_visible(method, method_tok))
      return type_id::error;
    if (!method_takes_receiver(method)) {
      error(_tree.main_token(n),
            "cannot call associated function on a value; use Type.name()");
      return type_id::error;
    }
    note_use(method_tok,
             "method " + std::string(_text(method_tok)) + " of " +
                 std::string(_cx.names.text(sd.name)),
             method_found.id);

    if (method->generic_count != 0) {
      error(method_tok, "generic methods are not supported yet");
      return type_id::error;
    }

    const auto arg_range =
        _tree.extra<ast::call_extra>(_tree.rhs_extra(n)).args;
    const auto args = _tree.range<node_id>(arg_range);

    std::vector<type_id> expected;
    for (const def &pm :
         _cx.defs.slice(method->first_child, method->child_count)) {
      if (pm.kind != def_kind::param)
        continue;
      type_id pt = pm.type;
      if (bti.args_count != 0)
        pt = subst_type(pt, struct_args);
      expected.push_back(pt);
    }

    if (expected.empty() || args.size() + 1 != expected.size()) {
      error(_tree.main_token(n), "wrong number of arguments in method call");
      return type_id::error;
    }

    bool receiver_ok = assignable(base, expected[0]);
    if (!receiver_ok) {
      // Auto-address (`v.m()` with `self: *T`) and auto-deref
      // (`p.m()` with `self: T`) receivers.
      if (_cx.types.is_pointer(expected[0]) &&
          _cx.types.elem_of(expected[0]) == base)
        receiver_ok = true;
      else if (_cx.types.is_pointer(base) &&
               _cx.types.elem_of(base) == expected[0])
        receiver_ok = true;
    }
    if (!receiver_ok) {
      error(_tree.main_token(n), "cannot call method with this receiver");
      return type_id::error;
    }

    std::size_t i = 0;
    for (node_id a : args) {
      if (_tree.tag(a) == node_tag::none_literal) {
        if (!accepts_none(expected[i + 1]))
          error(_tree.main_token(a), "none is not a valid argument");
        ++i;
        continue;
      }
      if (_tree.tag(a) == node_tag::error_value) {
        if (!check_error_value(a)) {
          ++i;
          continue;
        }
        if (!is_error(expected[i + 1]) &&
            !_cx.types.is_error_union(expected[i + 1]))
          error(_tree.main_token(a), "an error is not a valid argument");
        ++i;
        continue;
      }
      const type_id got = infer(a);
      if (!assignable(got, expected[i + 1]) && !literal_compatible(a, expected[i + 1])) {
        error(_tree.main_token(a), "argument type mismatch in method call");
      }
      ++i;
    }

    type_id ret = _cx.types.info(method->type).elem;
    if (bti.args_count != 0)
      ret = subst_type(ret, struct_args);
    return ret;
  }

  name_id intern_u8() { return _cx.names.intern("u8"); }

  type_id infer_struct_literal(node_id n) {
    const type_id st = resolve_body_type(_tree.lhs(n));
    if (is_error(st))
      return type_id::error;
    if (!_cx.types.is_struct(st)) {
      error(_tree.main_token(n), "struct literal needs a struct type");
      return type_id::error;
    }

    const type_info ti = _cx.types.info(st);
    const def sd = _cx.defs.get(ti.def);
    std::vector<char> seen(sd.child_count, 0);

    const auto inits =
        _tree.range<node_id>(_tree.extra<ast::call_extra>(_tree.rhs_extra(n)).args);
    for (node_id init : inits) {
      const token_id ftok = _tree.main_token(init);
      const name_id fname = intern_token(ftok);
      const def *field = nullptr;
      def_id field_id = def_id::none;
      {
        const auto fields = _cx.defs.slice(sd.first_child, sd.child_count);
        for (std::size_t fi = 0; fi < fields.size(); ++fi) {
          if (fields[fi].kind == def_kind::field &&
              fields[fi].name == fname) {
            field = &fields[fi];
            field_id = def_id_at(sd.first_child, fi);
            break;
          }
        }
      }
      if (field == nullptr) {
        error(ftok, "unknown field '" + std::string(_text(ftok)) +
                        "' in struct literal");
        continue;
      }
      if (seen[field->index]) {
        error(ftok, "duplicate field '" + std::string(_text(ftok)) +
                        "' in struct literal");
        continue;
      }
      seen[field->index] = 1;

      type_id want = field->type;
      if (ti.args_count != 0)
        want = subst_type(want, _cx.types.args(st));
      if (_tree.tag(_tree.lhs(init)) == node_tag::none_literal) {
        if (!accepts_none(want))
          error(ftok, "cannot initialize field '" + std::string(_text(ftok)) +
                          "' with none");
        note_use(ftok, "field " + std::string(_text(ftok)) + ": " +
                           _cx.type_name(want),
                 field_id);
        continue;
      }
      if (_tree.tag(_tree.lhs(init)) == node_tag::error_value) {
        if (!check_error_value(_tree.lhs(init))) {
          note_use(ftok, "field " + std::string(_text(ftok)) + ": " +
                             _cx.type_name(want),
                   field_id);
          continue;
        }
        if (!accepts_error_value(want))
          error(ftok, "cannot initialize field '" + std::string(_text(ftok)) +
                          "' with an error");
        note_use(ftok, "field " + std::string(_text(ftok)) + ": " +
                           _cx.type_name(want),
                 field_id);
        continue;
      }
      const type_id got = infer(_tree.lhs(init));
      if (!assignable(got, want) &&
          !literal_compatible(_tree.lhs(init), want)) {
        error(ftok, "cannot initialize field '" + std::string(_text(ftok)) +
                        "' with " + _cx.type_name(got));
      }
      note_use(ftok, "field " + std::string(_text(ftok)) + ": " +
                         _cx.type_name(want),
               field_id);
    }

    for (const def &f : _cx.defs.slice(sd.first_child, sd.child_count)) {
      if (f.kind == def_kind::field && !seen[f.index]) {
        error(_tree.main_token(n),
              "missing field '" + std::string(_cx.names.text(f.name)) +
                  "' in struct literal");
      }
    }

    return st;
  }

  type_id infer_generic_call(node_id n) {
    const auto callee_node = _tree.lhs(n);
    const auto extra =
        _tree.extra<ast::generic_call_extra>(_tree.rhs_extra(n));
    std::vector<type_id> type_args;
    for (node_id tn : _tree.range<node_id>(extra.type_args)) {
      const type_id t = resolve_body_type(tn);
      if (is_error(t))
        return type_id::error;
      type_args.push_back(t);
    }

    // Method generic call (`recv.method<T>(...)`) vs free function
    // (`f<T>(...)` / `mod.f<T>(...)`). If the base is a known value,
    // struct, or type, it's a method; otherwise (unknown module prefix)
    // fall back to a global function.
    if (_tree.tag(callee_node) == node_tag::field_access) {
      const node_id base_node = _tree.lhs(callee_node);
      bool base_is_module = false;
      if (_tree.tag(base_node) == node_tag::identifier) {
        const name_id base_name = intern_token(_tree.main_token(base_node));
        if (lookup_local(base_name) == nullptr) {
          const auto bfound = _scope.lookup(base_name);
          if (!bfound)
            base_is_module = true;
          else {
            const def_kind bk = _cx.defs.get(*bfound).kind;
            if (bk != def_kind::struct_ && bk != def_kind::fn &&
                bk != def_kind::extern_fn)
              base_is_module = true;
          }
        }
      }
      if (!base_is_module) {
        // Receiver method with explicit type args. Only non-generic impls
        // with generic methods are supported for 1.0 (arena.alloc<T>);
        // generic-impl + generic-method combinations are rejected.
        const token_id method_tok = _tree.main_token(callee_node);
        const name_id method_name = intern_token(method_tok);
        // Static `Type.method<T>()` is not supported yet.
        if (_tree.tag(base_node) == node_tag::type_generic ||
            (_tree.tag(base_node) == node_tag::identifier &&
             [&] {
               const auto bf = _scope.lookup(
                   intern_token(_tree.main_token(base_node)));
               return bf &&
                      _cx.defs.get(*bf).kind == def_kind::struct_;
             }())) {
          error(_tree.main_token(n),
                "generic static calls are not supported yet");
          return type_id::error;
        }
        const type_id base_ty = infer(base_node);
        if (is_error(base_ty))
          return type_id::error;
        type_id navigable = base_ty;
        while (_cx.types.is_pointer(navigable))
          navigable = _cx.types.elem_of(navigable);
        if (!_cx.types.is_struct(navigable)) {
          error(method_tok, "cannot call method on non-struct value");
          return type_id::error;
        }
        const type_info bti = _cx.types.info(navigable);
        if (bti.args_count != 0) {
          error(_tree.main_token(n),
                "generic methods on generic structs are not supported yet");
          return type_id::error;
        }
        const resolved_def method_found =
            lookup_method(bti.def, method_name);
        const def *method = method_found.ptr;
        if (method == nullptr) {
          error(method_tok, "unknown method");
          return type_id::error;
        }
        if (!method_visible(method, method_tok))
          return type_id::error;
        if (method->generic_count != type_args.size()) {
          error(_tree.main_token(n),
                "wrong number of generic arguments in call");
          return type_id::error;
        }
        if (!method_takes_receiver(method)) {
          error(_tree.main_token(n), "method needs a receiver value");
          return type_id::error;
        }
        note_use(method_tok, "method", method_found.id);
        // Substitute method type args (impl has none, so direct).
        std::vector<type_id> expected;
        for (const def &pm :
             _cx.defs.slice(method->first_child, method->child_count)) {
          if (pm.kind != def_kind::param)
            continue;
          expected.push_back(subst_type(pm.type, type_args));
        }
        type_id ret = subst_type(_cx.types.info(method->type).elem, type_args);
        const auto args = _tree.range<node_id>(extra.args);
        if (expected.empty() || args.size() + 1 != expected.size()) {
          error(_tree.main_token(n), "wrong number of arguments in call");
          return ret;
        }
        // Skip receiver (first param), check the rest.
        std::vector<node_id> arg_vec;
        for (node_id av : args)
          arg_vec.push_back(av);
        for (std::size_t i = 0; i < arg_vec.size(); ++i) {
          const type_id want = expected[i + 1];
          node_id a = arg_vec[i];
          const type_id got = infer(a);
          if (!assignable(got, want) && !literal_compatible(a, want))
            error(_tree.main_token(a), "argument type mismatch in call");
        }
        return ret;
      }
    }

    // Callee may be `f` or `mod.f` (module prefix stripped to global `f`).
    token_id fn_tok = _tree.main_token(callee_node);
    if (_tree.tag(callee_node) == node_tag::field_access)
      fn_tok = _tree.main_token(callee_node);
    const name_id name = intern_token(fn_tok);
    const auto found = _scope.lookup(name);
    if (!found) {
      error(_tree.main_token(n), "call to unknown function");
      return type_id::error;
    }
    const def &target = _cx.defs.get(*found);
    if (target.kind != def_kind::fn &&
        target.kind != def_kind::extern_fn) {
      error(_tree.main_token(n), "call target is not a function");
      return type_id::error;
    }
    if (!check_visible(target, fn_tok))
      return type_id::error;
    if (target.generic_count != type_args.size()) {
      error(_tree.main_token(n), "wrong number of generic arguments in call");
      return type_id::error;
    }
    note_use(fn_tok, fn_signature(*found), *found);
    if (!_cx.types.is_compound(target.type) ||
        !_cx.types.is_fn(target.type)) {
      error(_tree.main_token(n), "call target is not a function");
      return type_id::error;
    }
    const auto expected_all = _cx.types.args(target.type);
    std::vector<type_id> expected;
    expected.reserve(expected_all.size());
    for (type_id e : expected_all)
      expected.push_back(subst_type(e, type_args));
    type_id ret = subst_type(_cx.types.info(target.type).elem, type_args);

    const auto args = _tree.range<node_id>(extra.args);
    if (args.size() != expected.size()) {
      error(_tree.main_token(n), "wrong number of arguments in call");
      return ret;
    }
    std::size_t i = 0;
    for (node_id a : args) {
      if (_tree.tag(a) == node_tag::none_literal) {
        if (!accepts_none(expected[i]))
          error(_tree.main_token(a), "none is not a valid argument");
        ++i;
        continue;
      }
      if (_tree.tag(a) == node_tag::error_value) {
        if (!check_error_value(a)) {
          ++i;
          continue;
        }
        if (!accepts_error_value(expected[i]))
          error(_tree.main_token(a), "an error is not a valid argument");
        ++i;
        continue;
      }
      const type_id got = infer(a);
      if (!assignable(got, expected[i]) && !literal_compatible(a, expected[i])) {
        error(_tree.main_token(a), "argument type mismatch in call");
      }
      ++i;
    }
    return ret;
  }

  type_id infer_call(node_id n) {
    const auto callee_node = _tree.lhs(n);
    if (_tree.tag(callee_node) == node_tag::field_access)
      return infer_method_call(n);
    const name_id name = intern_token(_tree.main_token(callee_node));
    const auto found = _scope.lookup(name);
    if (!found) {
      error(_tree.main_token(n), "call to unknown function");
      return type_id::error;
    }
    const def &target = _cx.defs.get(*found);
    if (target.kind != def_kind::fn &&
        target.kind != def_kind::extern_fn) {
      error(_tree.main_token(n), "call target is not a function");
      return type_id::error;
    }
    if (!check_visible(target, _tree.main_token(callee_node)))
      return type_id::error;
    note_use(_tree.main_token(callee_node), fn_signature(*found), *found);
    if (!_cx.types.is_compound(target.type) ||
        !_cx.types.is_fn(target.type)) {
      error(_tree.main_token(n), "call target is not a function");
      return type_id::error;
    }
    const auto expected = _cx.types.args(target.type);
    const auto arg_range =
        _tree.extra<ast::call_extra>(_tree.rhs_extra(n)).args;
    const auto args = _tree.range<node_id>(arg_range);
    if (args.size() != expected.size()) {
      error(_tree.main_token(n),
            "wrong number of arguments in call");
      return _cx.types.info(target.type).elem;
    }
    std::size_t i = 0;
    for (node_id a : args) {
      if (_tree.tag(a) == node_tag::none_literal) {
        if (!accepts_none(expected[i]))
          error(_tree.main_token(a), "none is not a valid argument");
        ++i;
        continue;
      }
      if (_tree.tag(a) == node_tag::error_value) {
        if (!check_error_value(a)) {
          ++i;
          continue;
        }
        if (!accepts_error_value(expected[i]))
          error(_tree.main_token(a), "an error is not a valid argument");
        ++i;
        continue;
      }
      const type_id got = infer(a);
      if (!assignable(got, expected[i]) && !literal_compatible(a, expected[i])) {
        error(_tree.main_token(a),
              "argument type mismatch in call");
      }
      ++i;
    }
    return _cx.types.info(target.type).elem;
  }
};

} // namespace

void check_bodies(sema_context &cx, const ast::tree &tree, file_id file,
                  def_id module_id, module_scope &scope,
                  const token_text_fn &token_text,
                  std::vector<resolved_use> *uses) {
  body_checker(cx, tree, file, scope, token_text, uses)
      .check_all(module_id);
}

} // namespace pit::sema
