#include <pit/ast/extra.hpp>
#include <pit/sema/check.hpp>
#include <pit/sema/node_layout.hpp>

#include <cstdint>
#include <span>
#include <string>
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

  void check_all(def_id module) {
    for (std::uint32_t i = 1; i < static_cast<std::uint32_t>(_cx.defs.end_id());
         ++i) {
      const def_id id = static_cast<def_id>(i);
      const def &d = _cx.defs.get(id);
      if (d.file != _file)
        continue;
      if (d.kind != def_kind::fn)
        continue;
      if (d.parent != module && _cx.defs.get(d.parent).kind != def_kind::impl_)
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

  void note_use(ast::token_id tok, std::string detail) {
    if (_uses != nullptr)
      _uses->push_back(resolved_use{tok, std::move(detail)});
  }

  std::vector<std::unordered_map<name_id, type_id>> _locals;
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
    note_use(d.name_token, fn_signature(fn));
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

    for (const def &p :
         _cx.defs.slice(d.first_child, d.child_count)) {
      if (p.kind != def_kind::param)
        continue;
      _locals.back()[p.name] = p.type;
      note_use(p.name_token, "param " + std::string(_cx.names.text(p.name)) +
                                 ": " + _cx.type_name(p.type));
    }

    check_block(_tree.rhs(d.decl), ret);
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

  const type_id *lookup_local(name_id name) const {
    for (auto it = _locals.rbegin(); it != _locals.rend(); ++it) {
      const auto found = it->find(name);
      if (found != it->end())
        return &found->second;
    }
    return nullptr;
  }

  struct frame_guard {
    body_checker &c;
    explicit frame_guard(body_checker &cc) : c(cc) {
      c._locals.emplace_back();
    }
    ~frame_guard() { c._locals.pop_back(); }
  };

  void check_block(node_id block, type_id ret) {
    frame_guard frame(*this);
    for (node_id stmt :
         _tree.range<node_id>(_tree.data_range(block)))
      check_stmt(stmt, ret);
  }

  void check_stmt(node_id stmt, type_id ret) {
    switch (_tree.tag(stmt)) {
    case node_tag::return_stmt: {
      const auto value = _tree.lhs(stmt);
      if (ret == type_id::void_) {
        if (value != node_id::none)
          error(_tree.main_token(stmt),
                 "void function cannot return a value");
        return;
      }
      if (value == node_id::none) {
        // Bare `return;` is success for `!void`.
        if (!is_error(ret) && _cx.types.is_error_union(ret)) {
          const type_id elem = _cx.types.info(ret).elem;
          if (elem == type_id::void_)
            return;
        }
        error(_tree.main_token(stmt), "function must return a value");
        return;
      }
      if (_tree.tag(value) == node_tag::none_literal) {
        if (!is_error(ret) && !_cx.types.is_optional(ret))
          error(_tree.main_token(stmt), "cannot return none from " +
                                             _cx.type_name(ret) + " function");
        return;
      }
      if (_tree.tag(value) == node_tag::error_value) {
        if (!check_error_value(value))
          return;
        if (!is_error(ret) && !_cx.types.is_error_union(ret))
          error(_tree.main_token(stmt),
                "cannot return an error from " + _cx.type_name(ret) +
                    " function");
        return;
      }
      const type_id got = infer(value);
      if (!assignable(got, ret)) {
        error(_tree.main_token(stmt),
              "cannot return " + _cx.type_name(got) + " from " +
                  _cx.type_name(ret) + " function");
      }
      return;
    }
    case node_tag::expr_stmt:
      (void)infer(_tree.lhs(stmt));
      return;
    case node_tag::const_decl:
    case node_tag::var_decl: {
      const token_id name_tok = _tree.main_token(stmt);
      const name_id name = intern_token(name_tok);
      if (!is_valid(name) || _locals.back().contains(name)) {
        error(name_tok, "invalid or duplicate local");
        return;
      }
      const auto type_node = _tree.lhs(stmt);
      const auto init = _tree.rhs(stmt);
      if (init == node_id::none) {
        error(name_tok, "local is missing an initializer");
        return;
      }
      if (_tree.tag(init) == node_tag::error_value) {
        if (!check_error_value(init))
          return;
        if (type_node == node_id::none) {
          error(name_tok,
                "cannot infer the type of an error; annotate the binding");
          return;
        }
        const type_id declared_err = resolve_body_type(type_node);
        if (is_error(declared_err))
          return;
        if (!_cx.types.is_error_union(declared_err)) {
          error(name_tok, "cannot initialize " +
                              _cx.type_name(declared_err) + " with an error");
          return;
        }
        _locals.back()[name] = declared_err;
        return;
      }
      if (_tree.tag(init) == node_tag::none_literal) {
        if (type_node == node_id::none) {
          error(name_tok,
                "cannot infer the type of 'none'; annotate the binding");
          return;
        }
        const type_id declared_none = resolve_body_type(type_node);
        if (is_error(declared_none))
          return;
        if (!_cx.types.is_optional(declared_none)) {
          error(name_tok, "cannot initialize " +
                              _cx.type_name(declared_none) + " with none");
          return;
        }
        _locals.back()[name] = declared_none;
        return;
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
      if (!assignable(got, declared)) {
        error(name_tok, "cannot initialize " + _cx.type_name(declared) +
                            " with " + _cx.type_name(got));
        return;
      }
      _locals.back()[name] = declared;
      return;
    }
    case node_tag::assign: {
      const auto target = _tree.lhs(stmt);
      const auto value = _tree.rhs(stmt);
      if (_tree.tag(target) == node_tag::field_access) {
        const type_id want = infer(target);
        if (_tree.tag(value) == node_tag::none_literal) {
          if (!is_error(want) && !_cx.types.is_optional(want)) {
            error(_tree.main_token(stmt),
                  "cannot assign none to field of type " +
                      _cx.type_name(want));
          }
          return;
        }
        if (_tree.tag(value) == node_tag::error_value) {
          if (!check_error_value(value))
            return;
          if (!is_error(want) && !_cx.types.is_error_union(want)) {
            error(_tree.main_token(stmt),
                  "cannot assign an error to field of type " +
                      _cx.type_name(want));
          }
          return;
        }
        const type_id got = infer(value);
        if (!assignable(got, want)) {
          error(_tree.main_token(stmt),
                "cannot assign " + _cx.type_name(got) + " to field of type " +
                    _cx.type_name(want));
        }
        return;
      }
      const token_id target_tok = _tree.main_token(target);
      const name_id name = intern_token(target_tok);
      const type_id *slot = lookup_local(name);
      if (slot == nullptr) {
        error(target_tok, "assignment to unknown variable '" +
                              std::string(_text(target_tok)) + "'");
        (void)infer(value);
        return;
      }
      if (_tree.tag(value) == node_tag::none_literal) {
        if (!is_error(*slot) && !_cx.types.is_optional(*slot)) {
          error(_tree.main_token(stmt), "cannot assign none to " +
                                            _cx.type_name(*slot));
        }
        return;
      }
      if (_tree.tag(value) == node_tag::error_value) {
        if (!check_error_value(value))
          return;
        if (!is_error(*slot) && !_cx.types.is_error_union(*slot)) {
          error(_tree.main_token(stmt), "cannot assign an error to " +
                                            _cx.type_name(*slot));
        }
        return;
      }
      const type_id got = infer(value);
      if (!assignable(got, *slot)) {
        error(_tree.main_token(stmt),
              "cannot assign " + _cx.type_name(got) + " to " +
                  _cx.type_name(*slot));
      }
      return;
    }
    case node_tag::if_simple: {
      const type_id simple_cond = infer(_tree.lhs(stmt));
      if (!is_error(simple_cond) && _cx.types.is_optional(simple_cond)) {
        error(_tree.main_token(stmt), "if on optional needs a capture");
      } else {
        check_cond(_tree.lhs(stmt));
      }
      check_block(_tree.rhs(stmt), ret);
      return;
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
      if (extra.else_block != node_id::none) {
        if (_tree.tag(extra.else_block) == node_tag::block)
          check_block(extra.else_block, ret);
        else
          check_stmt_chain(extra.else_block, ret);
      }
      if (is_opt) {
        if (extra.capture == ast::token_id::none) {
          check_block(extra.then_block, ret);
        } else {
          frame_guard captured(*this);
          const type_id elem = _cx.types.info(cond).elem;
          const name_id cname = intern_token(extra.capture);
          _locals.back()[cname] = elem;
          note_use(extra.capture,
                   "capture " + std::string(_text(extra.capture)) + ": " +
                       _cx.type_name(elem));
          check_block(extra.then_block, ret);
        }
      } else {
        if (!bad && cond != type_id::bool_) {
          error(_tree.main_token(stmt), "condition must be a boolean");
        }
        check_block(extra.then_block, ret);
      }
      return;
    }
    case node_tag::while_stmt: {
      check_cond(_tree.lhs(stmt));
      ++_loop_depth;
      check_block(_tree.rhs(stmt), ret);
      --_loop_depth;
      return;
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
      return;
    }
    case node_tag::break_stmt:
    case node_tag::continue_stmt:
      if (_loop_depth == 0)
        error(_tree.main_token(stmt), "break or continue outside of a loop");
      return;
    case node_tag::defer_stmt:
    case node_tag::errdefer_stmt:
      (void)infer(_tree.lhs(stmt));
      return;
    case node_tag::block:
      check_block(stmt, ret);
      return;
    default:
      error(_tree.main_token(stmt), "statement is not supported yet");
      return;
    }
  }

  // else-if chains nest ifs where a block is expected.
  void check_stmt_chain(node_id n, type_id ret) {
    if (_tree.tag(n) == node_tag::if_simple ||
        _tree.tag(n) == node_tag::if_full) {
      check_stmt(n, ret);
      return;
    }
    check_block(n, ret);
  }

  void check_cond(node_id cond) {
    const type_id got = infer(cond);
    if (got != type_id::bool_ && got != type_id::error)
      error(_tree.main_token(cond), "condition must be a boolean");
  }

  type_id subst_type(type_id t, std::span<const type_id> args) {
    if (is_error(t) || !_cx.types.is_compound(t))
      return t;
    const type_info &ti = _cx.types.info(t);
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
        if (sd.generic_count != 0) {
          error(tok, "generic struct '" + std::string(_text(tok)) +
                         "' used without arguments");
          return type_id::error;
        }
        return _cx.types.struct_type(*found, {});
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
    case node_tag::type_array:
      error(_tree.main_token(n), "array types are not supported yet");
      return type_id::error;
    default:
      error(_tree.main_token(n), "expected a type");
      return type_id::error;
    }
  }

  bool check_error_value(node_id n) {
    const token_id tok = _tree.main_token(n);
    const name_id name = intern_token(tok);
    const auto found = _scope.lookup(name);
    if (found && _cx.defs.get(*found).kind == def_kind::error_name)
      return true;
    error(tok, "unknown error '" + std::string(_text(tok)) + "'");
    return false;
  }

  const def *lookup_field(type_id struct_type, token_id field_tok) {
    const type_info &ti = _cx.types.info(struct_type);
    const def &sd = _cx.defs.get(ti.def);
    const name_id fname = intern_token(field_tok);
    for (const def &f :
         _cx.defs.slice(sd.first_child, sd.child_count)) {
      if (f.kind == def_kind::field && f.name == fname)
        return &f;
    }
    return nullptr;
  }

  type_id field_type_of(type_id struct_type, token_id field_tok) {
    const def *f = lookup_field(struct_type, field_tok);
    if (f == nullptr) {
      error(field_tok, "unknown field '" + std::string(_text(field_tok)) + "'");
      return type_id::error;
    }
    note_use(field_tok, "field " + std::string(_text(field_tok)) + ": " +
                            _cx.type_name(f->type));
    const type_info &ti = _cx.types.info(struct_type);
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
      if (const type_id *local = lookup_local(name)) {
        note_use(name_tok, "local " + std::string(_text(name_tok)) + ": " +
                               _cx.type_name(*local));
        return *local;
      }
      error(name_tok,
            "unknown variable '" + std::string(_text(name_tok)) + "'");
      return type_id::error;
    }
    case node_tag::neg: {
      const type_id inner = infer(_tree.lhs(n));
      if (!is_numeric(inner) && inner != type_id::error)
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
      if (!is_numeric(lhs) || !is_numeric(rhs)) {
        if (lhs != type_id::error && rhs != type_id::error)
          error(_tree.main_token(n), "arithmetic needs numbers");
        return type_id::error;
      }
      if (is_float(lhs) || is_float(rhs))
        return type_id::f64;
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
      error(_tree.main_token(n), "error values need an error-union context");
      return type_id::error;
    case node_tag::try_expr: {
      const node_id operand = _tree.lhs(n);
      if (_tree.tag(operand) == node_tag::error_value) {
        if (!check_error_value(operand))
          return type_id::error;
        if (!is_error(_fn_ret) && !_cx.types.is_error_union(_fn_ret)) {
          error(_tree.main_token(n),
                "cannot propagate an error from a non-error-union function");
          return type_id::error;
        }
        if (is_error(_fn_ret))
          return type_id::error;
        return _cx.types.info(_fn_ret).elem;
      }
      const type_id inner = infer(operand);
      if (is_error(inner))
        return type_id::error;
      if (!_cx.types.is_error_union(inner)) {
        error(_tree.main_token(n), "try needs an error union");
        return type_id::error;
      }
      if (!is_error(_fn_ret) && !_cx.types.is_error_union(_fn_ret)) {
        error(_tree.main_token(n),
              "cannot propagate an error from a non-error-union function");
        return type_id::error;
      }
      return _cx.types.info(inner).elem;
    }
    case node_tag::coalesce: {
      const type_id lhs = infer(_tree.lhs(n));
      const type_id rhs = infer(_tree.rhs(n));
      if (is_error(lhs) || is_error(rhs))
        return type_id::error;
      if (!_cx.types.is_optional(lhs)) {
        error(_tree.main_token(n), "left of ?? must be an optional");
        return type_id::error;
      }
      const type_id elem = _cx.types.info(lhs).elem;
      if (!assignable(rhs, elem)) {
        error(_tree.main_token(n), "incompatible fallback for ??");
        return type_id::error;
      }
      return elem;
    }
    case node_tag::call:
      return infer_call(n);
    case node_tag::field_access: {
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

  type_id infer_method_call(node_id n) {
    const auto callee = _tree.lhs(n);
    const token_id method_tok = _tree.main_token(callee);
    const name_id method_name = intern_token(method_tok);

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

    const type_info &bti = _cx.types.info(navigable);
    const def &sd = _cx.defs.get(bti.def);
    const std::span<const type_id> struct_args =
        bti.args_count == 0 ? std::span<const type_id>{}
                            : _cx.types.args(navigable);

    const def *method = nullptr;
    for (std::uint32_t i = 1;
         i < static_cast<std::uint32_t>(_cx.defs.end_id()); ++i) {
      const def_id id = static_cast<def_id>(i);
      const def &d = _cx.defs.get(id);
      if (d.kind != def_kind::impl_ || d.file != _file)
        continue;
      const type_info &iti = _cx.types.info(d.type);
      if (iti.def != bti.def)
        continue;
      for (const def &m :
           _cx.defs.slice(d.first_child, d.child_count)) {
        if (m.kind == def_kind::fn && m.name == method_name) {
          method = &m;
          break;
        }
      }
      if (method != nullptr)
        break;
    }

    if (method == nullptr) {
      error(method_tok, "unknown method '" + std::string(_text(method_tok)) +
                            "' for struct '" +
                            std::string(_cx.names.text(sd.name)) + "'");
      return type_id::error;
    }
    note_use(method_tok,
             "method " + std::string(_text(method_tok)) + " of " +
                 std::string(_cx.names.text(sd.name)));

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
        if (!is_error(expected[i + 1]) &&
            !_cx.types.is_optional(expected[i + 1]))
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
      if (!assignable(got, expected[i + 1])) {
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

    const type_info &ti = _cx.types.info(st);
    const def &sd = _cx.defs.get(ti.def);
    std::vector<char> seen(sd.child_count, 0);

    const auto inits =
        _tree.range<node_id>(_tree.extra<ast::call_extra>(_tree.rhs_extra(n)).args);
    for (node_id init : inits) {
      const token_id ftok = _tree.main_token(init);
      const name_id fname = intern_token(ftok);
      const def *field = nullptr;
      for (const def &f : _cx.defs.slice(sd.first_child, sd.child_count)) {
        if (f.kind == def_kind::field && f.name == fname) {
          field = &f;
          break;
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
        if (!is_error(want) && !_cx.types.is_optional(want))
          error(ftok, "cannot initialize field '" + std::string(_text(ftok)) +
                          "' with none");
        note_use(ftok, "field " + std::string(_text(ftok)) + ": " +
                           _cx.type_name(want));
        continue;
      }
      if (_tree.tag(_tree.lhs(init)) == node_tag::error_value) {
        if (!check_error_value(_tree.lhs(init))) {
          note_use(ftok, "field " + std::string(_text(ftok)) + ": " +
                             _cx.type_name(want));
          continue;
        }
        if (!is_error(want) && !_cx.types.is_error_union(want))
          error(ftok, "cannot initialize field '" + std::string(_text(ftok)) +
                          "' with an error");
        note_use(ftok, "field " + std::string(_text(ftok)) + ": " +
                           _cx.type_name(want));
        continue;
      }
      const type_id got = infer(_tree.lhs(init));
      if (!assignable(got, want)) {
        error(ftok, "cannot initialize field '" + std::string(_text(ftok)) +
                        "' with " + _cx.type_name(got));
      }
      note_use(ftok, "field " + std::string(_text(ftok)) + ": " +
                         _cx.type_name(want));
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
    note_use(_tree.main_token(callee_node), fn_signature(*found));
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
        if (!is_error(expected[i]) && !_cx.types.is_optional(expected[i]))
          error(_tree.main_token(a), "none is not a valid argument");
        ++i;
        continue;
      }
      if (_tree.tag(a) == node_tag::error_value) {
        if (!check_error_value(a)) {
          ++i;
          continue;
        }
        if (!is_error(expected[i]) && !_cx.types.is_error_union(expected[i]))
          error(_tree.main_token(a), "an error is not a valid argument");
        ++i;
        continue;
      }
      const type_id got = infer(a);
      if (!assignable(got, expected[i])) {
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
                  def_id module, module_scope &scope,
                  const token_text_fn &token_text,
                  std::vector<resolved_use> *uses) {
  body_checker(cx, tree, file, scope, token_text, uses)
      .check_all(module);
}

} // namespace pit::sema
