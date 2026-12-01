#include <pit/ast/extra.hpp>
#include <pit/sema/check.hpp>

#include <cstdint>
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
      if (d.parent != module || d.file != _file)
        continue;
      if (d.kind != def_kind::fn)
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
        error(_tree.main_token(stmt), "function must return a value");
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
      const type_id declared = named_type(_tree.lhs(stmt));
      const auto init = _tree.rhs(stmt);
      if (init == node_id::none) {
        error(name_tok, "local is missing an initializer");
        return;
      }
      const type_id got = infer(init);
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
      const token_id target_tok = _tree.main_token(target);
      const name_id name = intern_token(target_tok);
      const type_id *slot = lookup_local(name);
      if (slot == nullptr) {
        error(target_tok, "assignment to unknown variable '" +
                              std::string(_text(target_tok)) + "'");
        (void)infer(value);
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
      check_cond(_tree.lhs(stmt));
      check_block(_tree.rhs(stmt), ret);
      return;
    }
    case node_tag::if_full: {
      const auto extra =
          _tree.extra<ast::if_extra>(_tree.rhs_extra(stmt));
      check_cond(_tree.lhs(stmt));
      check_block(extra.then_block, ret);
      if (_tree.tag(extra.else_block) == node_tag::block)
        check_block(extra.else_block, ret);
      else
        check_stmt_chain(extra.else_block, ret);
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

  type_id named_type(node_id n) {
    if (_tree.tag(n) == node_tag::type_pointer)
      return _cx.types.pointer_to(named_type(_tree.lhs(n)));
    if (_tree.tag(n) != node_tag::type_name)
      return type_id::error;
    const name_id name = intern_token(_tree.main_token(n));
    const type_id builtin = _cx.builtin_type(name);
    if (builtin != type_id::invalid)
      return builtin;
    error(_tree.main_token(n), "unknown type");
    return type_id::error;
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
    case node_tag::call:
      return infer_call(n);
    default:
      error(_tree.main_token(n), "expression is not supported yet");
      return type_id::error;
    }
  }

  name_id intern_u8() { return _cx.names.intern("u8"); }

  type_id infer_call(node_id n) {
    const auto callee_node = _tree.lhs(n);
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
