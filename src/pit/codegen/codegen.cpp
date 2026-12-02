#include <pit/ast/extra.hpp>
#include <pit/ast/node_tag.hpp>
#include <pit/codegen/codegen.hpp>
#include <pit/lex/token_type.hpp>

#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Type.h>
#include <llvm/IR/Verifier.h>
#include <llvm/IR/CFG.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/TargetParser/Triple.h>

namespace pit::codegen {

namespace {

using ast::node_id;
using ast::node_tag;
using ast::token_id;

struct scope_entry {
  llvm::AllocaInst *slot;
};

struct struct_entry {
  std::uint32_t unit{0};
  node_id decl{node_id::none};
};

struct struct_key {
  std::uint32_t unit{0};
  std::uint32_t decl{0};
  std::vector<llvm::Type *> args;

  bool operator==(const struct_key &other) const {
    return unit == other.unit && decl == other.decl && args == other.args;
  }
};

struct struct_key_hash {
  std::size_t operator()(const struct_key &key) const noexcept {
    std::size_t h = std::hash<std::uint32_t>{}(key.unit * 31u + key.decl);
    for (llvm::Type *arg : key.args)
      h = h * 31u + std::hash<const void *>{}(arg);
    return h;
  }
};

struct address {
  llvm::Value *ptr{nullptr};
  llvm::Type *pointee{nullptr};
};

struct loop_info {
  llvm::BasicBlock *cond;
  llvm::BasicBlock *step;
  llvm::BasicBlock *exit;
};

class generator {
public:
  generator(llvm::LLVMContext &ctx, llvm::Module *mod) : _ctx(ctx), _mod(mod) {}

  struct unit_view {
    const ast::tree *tree{nullptr};
    std::span<const common::lexing::token> tokens;
    std::string_view text;
  };

  void set_unit(const unit_input &unit, std::uint32_t index) {
    _cur.tree = unit.tree;
    _cur.tokens = unit.tokens;
    _cur.text = unit.source_text;
    _err_unit = index;
  }

  std::uint32_t err_unit() const { return _err_unit; }
  node_id err_node() const { return _err_node; }

  bool run(std::span<const unit_input> units, std::string &error) {
    _units = units;
    // Pass 0: register every struct in every unit so field types resolve
    // regardless of file or order.
    std::uint32_t ui = 0;
    for (const auto &unit : units) {
      set_unit(unit, ui++);
      for (node_id root : _cur.tree->items()) {
        _err_node = root;
        const auto tag = _cur.tree->tag(root);
        if (tag != node_tag::struct_decl)
          continue;
        const std::string name(spelling_of(root));
        if (name.empty()) {
          error = "struct is missing a name";
          return false;
        }
        if (_structs.contains(name)) {
          error = "duplicate struct '" + name + "'";
          return false;
        }
        _structs[name] = struct_entry{_err_unit, root};
      }
    }
    // Pass 1: declare every function in every unit so calls resolve
    // regardless of file or order.
    std::size_t roots = 0;
    ui = 0;
    for (const auto &unit : units) {
      set_unit(unit, ui++);
      for (node_id root : _cur.tree->items()) {
        _err_node = root;
        const auto tag = _cur.tree->tag(root);
        if (tag == node_tag::struct_decl)
          continue;
        if (tag != node_tag::fn_decl && tag != node_tag::extern_fn) {
          error = "only top-level functions and structs are supported yet";
          return false;
        }
        if (!declare_function(root, error))
          return false;
        ++roots;
      }
    }
    if (roots == 0) {
      error = "empty translation unit";
      return false;
    }
    // Pass 2: emit bodies.
    ui = 0;
    for (const auto &unit : units) {
      set_unit(unit, ui++);
      for (node_id root : _cur.tree->items()) {
        _err_node = root;
        if (_cur.tree->tag(root) == node_tag::fn_decl) {
          if (!emit_body(root, error))
            return false;
        }
      }
    }
    return true;
  }

private:
  llvm::LLVMContext &_ctx;
  llvm::Module *_mod;
  unit_view _cur;
  std::unordered_map<std::string, llvm::Function *> _functions;
  std::vector<std::unordered_map<std::string, scope_entry>> _scopes;
  std::span<const unit_input> _units;
  std::unordered_map<std::string, struct_entry> _structs;
  std::unordered_map<struct_key, llvm::StructType *, struct_key_hash>
      _struct_types;
  std::unordered_map<llvm::StructType *, std::vector<std::string>>
      _struct_fields;

  struct unit_guard {
    generator &gen;
    unit_view saved;
    std::uint32_t saved_unit;

    unit_guard(generator &g, std::uint32_t unit) : gen(g) {
      saved = gen._cur;
      saved_unit = gen._err_unit;
      gen.set_unit(gen._units[unit], unit);
    }
    ~unit_guard() {
      gen._cur = saved;
      gen._err_unit = saved_unit;
    }
    unit_guard(const unit_guard &) = delete;
    unit_guard &operator=(const unit_guard &) = delete;
  };

  struct scope_frame {
    generator &gen;
    explicit scope_frame(generator &g) : gen(g) {
      gen._scopes.emplace_back();
    }
    ~scope_frame() { gen._scopes.pop_back(); }
    scope_frame(const scope_frame &) = delete;
    scope_frame &operator=(const scope_frame &) = delete;
  };

  bool declare(const std::string &name, llvm::AllocaInst *slot,
               std::string &error) {
    auto &top = _scopes.back();
    if (name.empty() || top.contains(name)) {
      error = "invalid or duplicate local '" + name + "'";
      return false;
    }
    top[name] = scope_entry{slot};
    return true;
  }

  const scope_entry *lookup(const std::string &name) const {
    for (auto it = _scopes.rbegin(); it != _scopes.rend(); ++it) {
      const auto found = it->find(name);
      if (found != it->end())
        return &found->second;
    }
    return nullptr;
  }
  std::vector<loop_info> _loops;
  std::uint32_t _string_counter{0};
  std::uint32_t _err_unit{0};
  node_id _err_node{node_id::none};

  std::string_view spelling(token_id tok) const {
    const auto i = static_cast<std::uint32_t>(tok);
    if (i >= _cur.tokens.size())
      return {};
    const auto &t = _cur.tokens[i];
    if (t.offset > _cur.text.size() || t.length > _cur.text.size() - t.offset)
      return {};
    return _cur.text.substr(t.offset, t.length);
  }

  std::string_view spelling_of(node_id n) const {
    return spelling(_cur.tree->main_token(n));
  }

  llvm::Type *builtin_type(std::string_view name) {
    if (name == "void")
      return llvm::Type::getVoidTy(_ctx);
    if (name == "i32")
      return llvm::Type::getInt32Ty(_ctx);
    if (name == "i64")
      return llvm::Type::getInt64Ty(_ctx);
    if (name == "u32")
      return llvm::Type::getInt32Ty(_ctx);
    if (name == "u64")
      return llvm::Type::getInt64Ty(_ctx);
    if (name == "u8")
      return llvm::Type::getInt8Ty(_ctx);
    if (name == "f32")
      return llvm::Type::getFloatTy(_ctx);
    if (name == "f64")
      return llvm::Type::getDoubleTy(_ctx);
    if (name == "bool")
      return llvm::Type::getInt1Ty(_ctx);
    return nullptr;
  }

  std::uint32_t generic_count_of(const struct_entry &entry) {
    unit_guard guard(*this, entry.unit);
    const ast::tree *tree = _cur.tree;
    const auto extra =
        tree->extra<ast::struct_extra>(tree->lhs_extra(entry.decl));
    return static_cast<std::uint32_t>(
        tree->range<node_id>(extra.generic_params).size());
  }

  std::string type_label(llvm::Type *type) {
    if (type->isVoidTy())
      return "void";
    if (type->isIntegerTy(1))
      return "bool";
    if (type->isIntegerTy(8))
      return "u8";
    if (type->isIntegerTy(32))
      return "i32";
    if (type->isIntegerTy(64))
      return "i64";
    if (type->isFloatTy())
      return "f32";
    if (type->isDoubleTy())
      return "f64";
    if (type->isPointerTy())
      return "ptr";
    if (auto *struct_type =
            llvm::dyn_cast<llvm::StructType>(type))
      return struct_type->getName().str();
    if (type->isArrayTy())
      return "arr" + std::to_string(type->getArrayNumElements()) + "x" +
             type_label(type->getArrayElementType());
    return "t";
  }

  llvm::StructType *instantiate_struct(const struct_entry &entry,
                                       const std::vector<llvm::Type *> &args,
                                       std::string &error) {
    const struct_key key{entry.unit, static_cast<std::uint32_t>(entry.decl),
                         args};
    const auto hit = _struct_types.find(key);
    if (hit != _struct_types.end())
      return hit->second;

    std::string base_name;
    std::vector<std::string> param_names;
    std::vector<node_id> field_nodes;
    {
      unit_guard guard(*this, entry.unit);
      const ast::tree *tree = _cur.tree;
      base_name = std::string(spelling_of(entry.decl));
      const auto extra =
          tree->extra<ast::struct_extra>(tree->lhs_extra(entry.decl));
      for (node_id p : tree->range<node_id>(extra.generic_params))
        param_names.push_back(std::string(spelling_of(p)));
      for (node_id f : tree->range<node_id>(extra.fields))
        field_nodes.push_back(f);
    }

    if (param_names.size() != args.size()) {
      error = "wrong number of generic arguments for '" + base_name + "'";
      return nullptr;
    }

    std::string label = "pit." + base_name;
    if (!args.empty()) {
      label += "<";
      for (std::size_t i = 0; i < args.size(); ++i) {
        if (i != 0)
          label += ",";
        label += type_label(args[i]);
      }
      label += ">";
    }
    llvm::StructType *type = llvm::StructType::create(_ctx, label);
    _struct_types[key] = type;

    std::vector<llvm::Type *> field_types;
    std::vector<std::string> field_names;
    {
      unit_guard guard(*this, entry.unit);
      for (node_id f : field_nodes) {
        field_names.push_back(std::string(spelling_of(f)));
        llvm::Type *field_type = lower_type_node(_cur.tree->lhs(f), param_names,
                                                 args, error);
        if (field_type == nullptr)
          return nullptr;
        field_types.push_back(field_type);
      }
    }
    type->setBody(field_types, /*isPacked=*/false);
    _struct_fields[type] = std::move(field_names);
    return type;
  }

  llvm::Type *lower_type_node(node_id n,
                              const std::vector<std::string> &param_names,
                              const std::vector<llvm::Type *> &param_args,
                              std::string &error) {
    _err_node = n;
    switch (_cur.tree->tag(n)) {
    case node_tag::type_name: {
      const std::string name(spelling_of(n));
      for (std::size_t i = 0; i < param_names.size(); ++i) {
        if (param_names[i] == name)
          return param_args[i];
      }
      if (llvm::Type *builtin = builtin_type(name))
        return builtin;
      const auto found = _structs.find(name);
      if (found == _structs.end()) {
        error = "unsupported type '" + name + "'";
        return nullptr;
      }
      if (generic_count_of(found->second) != 0) {
        error = "wrong number of generic arguments for '" + name + "'";
        return nullptr;
      }
      return instantiate_struct(found->second, {}, error);
    }
    case node_tag::type_pointer:
      return llvm::PointerType::getUnqual(_ctx);
    case node_tag::type_array: {
      llvm::Type *elem =
          lower_type_node(_cur.tree->lhs(n), param_names, param_args, error);
      if (elem == nullptr)
        return nullptr;
      const auto len_node = _cur.tree->rhs(n);
      const auto word = spelling_of(len_node);
      std::uint32_t len = 0;
      const auto *begin = word.data();
      const auto result =
          std::from_chars(begin, begin + word.size(), len);
      if (result.ec != std::errc{} || result.ptr != begin + word.size()) {
        error = "invalid array length";
        return nullptr;
      }
      return llvm::ArrayType::get(elem, len);
    }
    case node_tag::type_generic: {
      const node_id base = _cur.tree->lhs(n);
      if (_cur.tree->tag(base) != node_tag::type_name) {
        error = "generic arguments require a named type";
        return nullptr;
      }
      const std::string name(spelling_of(base));
      const auto found = _structs.find(name);
      if (found == _structs.end()) {
        error = "unsupported type '" + name + "'";
        return nullptr;
      }
      const auto args_range =
          _cur.tree->range<node_id>(_cur.tree->data_range(_cur.tree->rhs(n)));
      std::vector<llvm::Type *> arg_types;
      for (node_id a : args_range) {
        llvm::Type *arg = lower_type_node(a, param_names, param_args, error);
        if (arg == nullptr)
          return nullptr;
        arg_types.push_back(arg);
      }
      if (arg_types.size() != generic_count_of(found->second)) {
        error = "wrong number of generic arguments for '" + name + "'";
        return nullptr;
      }
      return instantiate_struct(found->second, arg_types, error);
    }
    default:
      error = "unsupported type";
      return nullptr;
    }
  }

  llvm::Type *resolve_type(node_id n, std::string &error) {
    static const std::vector<std::string> no_names;
    static const std::vector<llvm::Type *> no_args;
    return lower_type_node(n, no_names, no_args, error);
  }

  static bool is_int_type(llvm::Type *ty) { return ty->isIntegerTy(); }

  static bool is_float_type(llvm::Type *ty) {
    return ty->isFloatTy() || ty->isDoubleTy();
  }

  static bool is_numeric_type(llvm::Type *ty) {
    return is_int_type(ty) || is_float_type(ty);
  }

  static bool is_bool_type(llvm::Type *ty) { return ty->isIntegerTy(1); }

  bool is_true_literal(node_id n) const {
    const auto i = static_cast<std::uint32_t>(_cur.tree->main_token(n));
    return i < _cur.tokens.size() &&
           static_cast<pit::lex::token_type>(_cur.tokens[i].type) ==
               pit::lex::token_type::boolean_literal_true;
  }

  // Conditions must be i1; the language treats only booleans as truthy.
  llvm::Value *emit_cond(node_id n, llvm::IRBuilder<> &builder,
                         std::string &error) {
    llvm::Value *v = emit_value(n, builder, error);
    if (v == nullptr)
      return nullptr;
    if (!is_bool_type(v->getType())) {
      error = "condition must be a boolean";
      return nullptr;
    }
    return v;
  }

  // Cast a numeric value to ty, erroring when out of range or mismatched.
  // Mixed int/float converts with SIToFP/FPToSI; float widths use
  // FPExt/FPTrunc. Non-numeric values are rejected.
  llvm::Value *cast_value(llvm::Value *v, llvm::Type *ty,
                          std::string &error) {
    if (v->getType() == ty)
      return v;
    if (!is_numeric_type(v->getType()) || !is_numeric_type(ty)) {
      error = "type mismatch in conversion";
      return nullptr;
    }
    const bool from_int = is_int_type(v->getType());
    const bool to_int = is_int_type(ty);
    if (from_int && to_int) {
      if (const auto *c = llvm::dyn_cast<llvm::ConstantInt>(v)) {
        if (!llvm::ConstantInt::isValueValidForType(ty, c->getSExtValue())) {
          error = "integer out of range for target type";
          return nullptr;
        }
      }
      return _builder().CreateIntCast(v, ty, /*isSigned=*/true);
    }
    if (!from_int && !to_int) {
      if (ty->isDoubleTy())
        return _builder().CreateFPExt(v, ty);
      return _builder().CreateFPTrunc(v, ty);
    }
    if (from_int)
      return _builder().CreateSIToFP(v, ty);
    return _builder().CreateFPToSI(v, ty);
  }

  llvm::Value *cast_int(llvm::Value *v, llvm::Type *ty, std::string &error) {
    return cast_value(v, ty, error);
  }

  llvm::IRBuilder<> &_builder() { return *_builder_ptr; }
  llvm::IRBuilder<> *_builder_ptr{nullptr};

  bool declare_function(node_id fn, std::string &error) {
    const std::string name(spelling_of(fn));
    if (name.empty()) {
      error = "function is missing a name";
      return false;
    }
    if (_mod->getFunction(name) != nullptr) {
      error = "duplicate function '" + name + "'";
      return false;
    }

    const auto extra = _cur.tree->extra<ast::fn_extra>(_cur.tree->lhs_extra(fn));
    if (!range_empty(extra.generic_params)) {
      error = "generic functions are not supported yet: '" + name + "'";
      return false;
    }
    if (!range_empty(extra.attributes)) {
      error = "function attributes are not supported yet: '" + name + "'";
      return false;
    }

    llvm::Type *ret_ty = resolve_type(extra.return_type, error);
    if (ret_ty == nullptr) {
      error += " in '" + name + "'";
      return false;
    }

    std::vector<llvm::Type *> param_tys;
    for (node_id p : _cur.tree->range<node_id>(extra.params)) {
      llvm::Type *pt = resolve_type(_cur.tree->lhs(p), error);
      if (pt == nullptr || pt->isVoidTy()) {
        error = "unsupported parameter type in '" + name + "'";
        return false;
      }
      param_tys.push_back(pt);
    }

    llvm::FunctionType *fn_ty =
        llvm::FunctionType::get(ret_ty, param_tys, /*isVarArg=*/false);
    llvm::Function *llvm_fn = llvm::Function::Create(
        fn_ty, llvm::Function::ExternalLinkage, name, _mod);
    _functions[name] = llvm_fn;
    return true;
  }

  static bool range_empty(ast::sub_range r) {
    return r.start == r.end;
  }

  bool emit_body(node_id fn, std::string &error) {
    const std::string name(spelling_of(fn));
    llvm::Function *llvm_fn = _mod->getFunction(name);
    if (llvm_fn == nullptr) {
      error = "internal error: missing declaration for '" + name + "'";
      return false;
    }

    const auto extra = _cur.tree->extra<ast::fn_extra>(_cur.tree->lhs_extra(fn));
    llvm::BasicBlock *entry =
        llvm::BasicBlock::Create(_ctx, "entry", llvm_fn);
    llvm::IRBuilder<> builder(entry);
    _builder_ptr = &builder;
    scope_frame function_scope(*this);

    // Parameters become allocas so identifiers uniformly load from slots.
    std::uint32_t i = 0;
    for (node_id p : _cur.tree->range<node_id>(extra.params)) {
      const std::string pname(spelling_of(p));
      llvm::Type *pt = llvm_fn->getFunctionType()->getParamType(i);
      llvm::AllocaInst *slot = builder.CreateAlloca(pt, nullptr, pname);
      builder.CreateStore(llvm_fn->getArg(i), slot);
      if (!declare(pname, slot, error))
        return false;
      ++i;
    }

    const auto body = _cur.tree->rhs(fn);
    llvm::Type *ret_ty = llvm_fn->getReturnType();
    if (!emit_block(body, builder, ret_ty, name, error))
      return false;

    if (builder.GetInsertBlock()->getTerminator() == nullptr) {
      if (ret_ty->isVoidTy()) {
        builder.CreateRetVoid();
      } else if (llvm::pred_empty(builder.GetInsertBlock())) {
        // All paths returned; the merge block is unreachable.
        builder.CreateUnreachable();
      } else {
        error = "function '" + name + "' is missing a return value";
        return false;
      }
    }
    _builder_ptr = nullptr;
    return true;
  }

  bool emit_block(node_id block, llvm::IRBuilder<> &builder, llvm::Type *ret_ty,
                  const std::string &fn_name, std::string &error) {
    scope_frame block_scope(*this);
    if (_cur.tree->tag(block) != node_tag::block) {
      error = "function '" + fn_name + "' body is not a block";
      return false;
    }
    for (node_id stmt : _cur.tree->range<node_id>(_cur.tree->data_range(block))) {
      if (!emit_stmt(stmt, builder, ret_ty, fn_name, error))
        return false;
      if (builder.GetInsertBlock()->getTerminator() != nullptr)
        break; // dead code after return is ignored for now
    }
    return true;
  }

  bool emit_stmt(node_id stmt, llvm::IRBuilder<> &builder, llvm::Type *ret_ty,
                 const std::string &fn_name, std::string &error) {
    _err_node = stmt;
    switch (_cur.tree->tag(stmt)) {
    case node_tag::return_stmt: {
      const auto value = _cur.tree->lhs(stmt);
      if (ret_ty->isVoidTy()) {
        if (value != node_id::none) {
          error = "void function '" + fn_name +
                  "' cannot return a value";
          return false;
        }
        builder.CreateRetVoid();
        return true;
      }
      if (value == node_id::none) {
        error = "function '" + fn_name + "' must return a value";
        return false;
      }
      llvm::Value *v = emit_value(value, builder, error);
      if (v == nullptr)
        return false;
      v = cast_int(v, ret_ty, error);
      if (v == nullptr) {
        error += " in return of '" + fn_name + "'";
        return false;
      }
      builder.CreateRet(v);
      return true;
    }
    case node_tag::expr_stmt: {
      const auto value = _cur.tree->lhs(stmt);
      return emit_value(value, builder, error) != nullptr;
    }
    case node_tag::const_decl:
    case node_tag::var_decl: {
      const std::string name(spelling_of(stmt));
      llvm::Type *ty = resolve_type(_cur.tree->lhs(stmt), error);
      if (ty == nullptr || ty->isVoidTy()) {
        error = "unsupported local type for '" + name + "'";
        return false;
      }
      const auto init = _cur.tree->rhs(stmt);
      if (init == node_id::none) {
        error = "local '" + name + "' is missing an initializer";
        return false;
      }
      llvm::Value *v = emit_value(init, builder, error);
      if (v == nullptr)
        return false;
      v = cast_int(v, ty, error);
      if (v == nullptr) {
        error += " in initializer of '" + name + "'";
        return false;
      }
      llvm::AllocaInst *slot = builder.CreateAlloca(ty, nullptr, name);
      builder.CreateStore(v, slot);
      if (!declare(name, slot, error))
        return false;
      return true;
    }
    case node_tag::assign: {
      const auto target = _cur.tree->lhs(stmt);
      const auto value = _cur.tree->rhs(stmt);
      if (_cur.tree->tag(target) == node_tag::field_access) {
        address addr;
        if (!emit_address(target, builder, error, addr))
          return false;
        llvm::Value *v = emit_value(value, builder, error);
        if (v == nullptr)
          return false;
        v = cast_int(v, addr.pointee, error);
        if (v == nullptr) {
          error += " in assignment to field";
          return false;
        }
        builder.CreateStore(v, addr.ptr);
        return true;
      }
      const std::string name(spelling(_cur.tree->main_token(target)));
      const scope_entry *slot = lookup(name);
      if (slot == nullptr) {
        error = "assignment to unknown variable '" + name + "'";
        return false;
      }
      llvm::Value *v = emit_value(value, builder, error);
      if (v == nullptr)
        return false;
      v = cast_int(v, slot->slot->getAllocatedType(), error);
      if (v == nullptr) {
        error += " in assignment to '" + name + "'";
        return false;
      }
      builder.CreateStore(v, slot->slot);
      return true;
    }
    case node_tag::if_simple: {
      llvm::Value *cond =
          emit_cond(_cur.tree->lhs(stmt), builder, error);
      if (cond == nullptr) {
        error += " in 'if' in '" + fn_name + "'";
        return false;
      }
      llvm::Function *fn = builder.GetInsertBlock()->getParent();
      llvm::BasicBlock *then_bb =
          llvm::BasicBlock::Create(_ctx, "if.then", fn);
      llvm::BasicBlock *merge_bb =
          llvm::BasicBlock::Create(_ctx, "if.end", fn);
      builder.CreateCondBr(cond, then_bb, merge_bb);
      builder.SetInsertPoint(then_bb);
      if (!emit_block(_cur.tree->rhs(stmt), builder, ret_ty, fn_name, error))
        return false;
      if (builder.GetInsertBlock()->getTerminator() == nullptr)
        builder.CreateBr(merge_bb);
      builder.SetInsertPoint(merge_bb);
      return true;
    }
    case node_tag::if_full: {
      const auto extra =
          _cur.tree->extra<ast::if_extra>(_cur.tree->rhs_extra(stmt));
      llvm::Value *cond = emit_cond(_cur.tree->lhs(stmt), builder, error);
      if (cond == nullptr) {
        error += " in 'if' in '" + fn_name + "'";
        return false;
      }
      llvm::Function *fn = builder.GetInsertBlock()->getParent();
      llvm::BasicBlock *then_bb =
          llvm::BasicBlock::Create(_ctx, "if.then", fn);
      llvm::BasicBlock *else_bb =
          llvm::BasicBlock::Create(_ctx, "if.else", fn);
      llvm::BasicBlock *merge_bb =
          llvm::BasicBlock::Create(_ctx, "if.end", fn);
      builder.CreateCondBr(cond, then_bb, else_bb);
      builder.SetInsertPoint(then_bb);
      if (!emit_block(extra.then_block, builder, ret_ty, fn_name, error))
        return false;
      if (builder.GetInsertBlock()->getTerminator() == nullptr)
        builder.CreateBr(merge_bb);
      builder.SetInsertPoint(else_bb);
      if (!emit_block(extra.else_block, builder, ret_ty, fn_name, error))
        return false;
      if (builder.GetInsertBlock()->getTerminator() == nullptr)
        builder.CreateBr(merge_bb);
      builder.SetInsertPoint(merge_bb);
      return true;
    }
    case node_tag::while_stmt: {
      const auto cond_node = _cur.tree->lhs(stmt);
      const auto body_node = _cur.tree->rhs(stmt);
      llvm::Function *fn = builder.GetInsertBlock()->getParent();
      llvm::BasicBlock *cond_bb =
          llvm::BasicBlock::Create(_ctx, "while.cond", fn);
      llvm::BasicBlock *body_bb =
          llvm::BasicBlock::Create(_ctx, "while.body", fn);
      llvm::BasicBlock *exit_bb =
          llvm::BasicBlock::Create(_ctx, "while.end", fn);
      builder.CreateBr(cond_bb);
      builder.SetInsertPoint(cond_bb);
      llvm::Value *cond = emit_cond(cond_node, builder, error);
      if (cond == nullptr) {
        error += " in 'while' in '" + fn_name + "'";
        return false;
      }
      builder.CreateCondBr(cond, body_bb, exit_bb);
      builder.SetInsertPoint(body_bb);
      _loops.push_back(loop_info{cond_bb, cond_bb, exit_bb});
      const bool ok = emit_block(body_node, builder, ret_ty, fn_name, error);
      _loops.pop_back();
      if (!ok)
        return false;
      if (builder.GetInsertBlock()->getTerminator() == nullptr)
        builder.CreateBr(cond_bb);
      builder.SetInsertPoint(exit_bb);
      return true;
    }
    case node_tag::for_stmt: {
      scope_frame loop_scope(*this);
      const auto extra =
          _cur.tree->extra<ast::for_extra>(_cur.tree->rhs_extra(stmt));
      if (!emit_stmt(_cur.tree->lhs(stmt), builder, ret_ty, fn_name,
                     error))
        return false;
      if (builder.GetInsertBlock()->getTerminator() != nullptr) {
        error = "for-loop initializer must not return";
        return false;
      }
      llvm::Function *fn = builder.GetInsertBlock()->getParent();
      llvm::BasicBlock *cond_bb =
          llvm::BasicBlock::Create(_ctx, "for.cond", fn);
      llvm::BasicBlock *body_bb =
          llvm::BasicBlock::Create(_ctx, "for.body", fn);
      llvm::BasicBlock *step_bb =
          llvm::BasicBlock::Create(_ctx, "for.step", fn);
      llvm::BasicBlock *exit_bb =
          llvm::BasicBlock::Create(_ctx, "for.end", fn);
      builder.CreateBr(cond_bb);
      builder.SetInsertPoint(cond_bb);
      llvm::Value *cond = emit_cond(extra.cond, builder, error);
      if (cond == nullptr) {
        error += " in 'for' in '" + fn_name + "'";
        return false;
      }
      builder.CreateCondBr(cond, body_bb, exit_bb);
      builder.SetInsertPoint(body_bb);
      _loops.push_back(loop_info{cond_bb, step_bb, exit_bb});
      const bool body_ok =
          emit_block(extra.body, builder, ret_ty, fn_name, error);
      _loops.pop_back();
      if (!body_ok)
        return false;
      if (builder.GetInsertBlock()->getTerminator() == nullptr)
        builder.CreateBr(step_bb);
      builder.SetInsertPoint(step_bb);
      if (!emit_stmt(extra.step, builder, ret_ty, fn_name, error))
        return false;
      if (builder.GetInsertBlock()->getTerminator() == nullptr)
        builder.CreateBr(cond_bb);
      builder.SetInsertPoint(exit_bb);
      return true;
    }
    case node_tag::break_stmt: {
      if (_loops.empty()) {
        error = "break outside of a loop";
        return false;
      }
      builder.CreateBr(_loops.back().exit);
      return true;
    }
    case node_tag::continue_stmt: {
      if (_loops.empty()) {
        error = "continue outside of a loop";
        return false;
      }
      builder.CreateBr(_loops.back().step);
      return true;
    }
    default:
      error = "statement is not supported yet in '" + fn_name + "'";
      return false;
    }
  }

  bool field_index(llvm::StructType *type, std::string_view name,
                     std::uint32_t &index, std::string &error) {
    const auto found = _struct_fields.find(type);
    if (found == _struct_fields.end()) {
      error = "internal error: unknown struct layout";
      return false;
    }
    for (std::size_t i = 0; i < found->second.size(); ++i) {
      if (found->second[i] == name) {
        index = static_cast<std::uint32_t>(i);
        return true;
      }
    }
    error = "unknown field '" + std::string(name) + "'";
    return false;
  }

  bool emit_address(node_id n, llvm::IRBuilder<> &builder, std::string &error,
                    address &out) {
    _err_node = n;
    switch (_cur.tree->tag(n)) {
    case node_tag::identifier: {
      const std::string name(spelling_of(n));
      const scope_entry *slot = lookup(name);
      if (slot == nullptr) {
        error = "unknown variable '" + name + "'";
        return false;
      }
      out = address{slot->slot, slot->slot->getAllocatedType()};
      return true;
    }
    case node_tag::field_access: {
      address base;
      if (!emit_address(_cur.tree->lhs(n), builder, error, base))
        return false;
      auto *struct_type = llvm::dyn_cast<llvm::StructType>(base.pointee);
      if (struct_type == nullptr) {
        error = "field access on non-struct value";
        return false;
      }
      std::uint32_t index = 0;
      if (!field_index(struct_type, spelling_of(n), index, error))
        return false;
      llvm::Value *ptr = builder.CreateStructGEP(struct_type, base.ptr, index);
      out = address{ptr, struct_type->getElementType(index)};
      return true;
    }
    default:
      error = "cannot take the address of this expression";
      return false;
    }
  }

  llvm::Value *emit_struct_literal(node_id n, llvm::IRBuilder<> &builder,
                                   std::string &error) {
    _err_node = n;
    llvm::Type *type = resolve_type(_cur.tree->lhs(n), error);
    if (type == nullptr)
      return nullptr;
    auto *struct_type = llvm::dyn_cast<llvm::StructType>(type);
    if (struct_type == nullptr) {
      error = "struct literal needs a struct type";
      return nullptr;
    }
    llvm::AllocaInst *slot = builder.CreateAlloca(struct_type, nullptr, "lit");
    const auto inits = _cur.tree->range<node_id>(
        _cur.tree->extra<ast::call_extra>(_cur.tree->rhs_extra(n)).args);
    for (node_id init : inits) {
      const std::string name(spelling(_cur.tree->main_token(init)));
      std::uint32_t index = 0;
      if (!field_index(struct_type, name, index, error))
        return nullptr;
      llvm::Value *value = emit_value(_cur.tree->lhs(init), builder, error);
      if (value == nullptr)
        return nullptr;
      value = cast_int(value, struct_type->getElementType(index), error);
      if (value == nullptr) {
        error += " in field '" + name + "'";
        return nullptr;
      }
      builder.CreateStore(value,
                          builder.CreateStructGEP(struct_type, slot, index));
    }
    return builder.CreateLoad(struct_type, slot, "lit.val");
  }

  llvm::Value *emit_value(node_id n, llvm::IRBuilder<> &builder,
                          std::string &error) {
    _err_node = n;
    switch (_cur.tree->tag(n)) {
    case node_tag::int_literal: {
      const auto word = spelling_of(n);
      std::int64_t v = 0;
      const auto *begin = word.data();
      const auto r =
          std::from_chars(begin, begin + word.size(), v);
      if (r.ec != std::errc{} || r.ptr != begin + word.size()) {
        error = "invalid integer literal";
        return nullptr;
      }
      return llvm::ConstantInt::get(
          llvm::Type::getInt32Ty(_ctx),
          static_cast<std::uint64_t>(v), /*isSigned=*/true);
    }
    case node_tag::neg: {
      llvm::Value *inner =
          emit_value(_cur.tree->lhs(n), builder, error);
      if (inner == nullptr)
        return nullptr;
      if (is_float_type(inner->getType()))
        return builder.CreateFNeg(inner);
      if (!is_int_type(inner->getType())) {
        error = "unary '-' needs a number";
        return nullptr;
      }
      return builder.CreateNeg(inner);
    }
    case node_tag::identifier: {
      const std::string name(spelling_of(n));
      const scope_entry *slot = lookup(name);
      if (slot == nullptr) {
        error = "unknown variable '" + name + "'";
        return nullptr;
      }
      return builder.CreateLoad(slot->slot->getAllocatedType(), slot->slot,
                                name);
    }
    case node_tag::float_literal: {
      const auto word = spelling_of(n);
      double v = 0;
      const auto *begin = word.data();
      const auto r =
          std::from_chars(begin, begin + word.size(), v);
      if (r.ec != std::errc{} || r.ptr != begin + word.size()) {
        error = "invalid float literal";
        return nullptr;
      }
      return llvm::ConstantFP::get(llvm::Type::getDoubleTy(_ctx), v);
    }
    case node_tag::char_literal: {
      const auto raw = spelling_of(n);
      char c = 0;
      if (raw.size() == 1 && raw[0] != '\\') {
        c = raw[0];
      } else if (raw.size() == 2 && raw[0] == '\\') {
        switch (raw[1]) {
        case 'n':
          c = '\n';
          break;
        case 't':
          c = '\t';
          break;
        case 'r':
          c = '\r';
          break;
        case '0':
          c = '\0';
          break;
        case '\\':
          c = '\\';
          break;
        case '\'':
          c = '\'';
          break;
        case '"':
          c = '"';
          break;
        default:
          error = "bad escape in character literal";
          return nullptr;
        }
      } else {
        error = "bad character literal";
        return nullptr;
      }
      return llvm::ConstantInt::get(llvm::Type::getInt8Ty(_ctx),
                                    static_cast<std::uint8_t>(c),
                                    /*isSigned=*/false);
    }
    case node_tag::bool_literal:
      return llvm::ConstantInt::get(llvm::Type::getInt1Ty(_ctx),
                                    is_true_literal(n) ? 1 : 0,
                                    /*isSigned=*/false);
    case node_tag::logical_not: {
      llvm::Value *inner =
          emit_value(_cur.tree->lhs(n), builder, error);
      if (inner == nullptr)
        return nullptr;
      if (!is_bool_type(inner->getType())) {
        error = "'!' needs a boolean";
        return nullptr;
      }
      return builder.CreateNot(inner);
    }
    case node_tag::eq:
    case node_tag::ne:
    case node_tag::lt:
    case node_tag::le:
    case node_tag::gt:
    case node_tag::ge: {
      // NOTE: signed predicates; u32/u64/u8 values above the signed range
      // compare incorrectly. Threading signedness through is future work.
      llvm::Value *lhs = emit_value(_cur.tree->lhs(n), builder, error);
      if (lhs == nullptr)
        return nullptr;
      llvm::Value *rhs = emit_value(_cur.tree->rhs(n), builder, error);
      if (rhs == nullptr)
        return nullptr;
      if (!is_numeric_type(lhs->getType()) ||
          !is_numeric_type(rhs->getType())) {
        error = "comparisons need numbers";
        return nullptr;
      }
      if (is_float_type(lhs->getType()) ||
          is_float_type(rhs->getType())) {
        llvm::Type *fty = llvm::Type::getDoubleTy(_ctx);
        lhs = cast_value(lhs, fty, error);
        if (lhs == nullptr)
          return nullptr;
        rhs = cast_value(rhs, fty, error);
        if (rhs == nullptr)
          return nullptr;
        using llvm::CmpInst;
        switch (_cur.tree->tag(n)) {
        case node_tag::eq:
          return builder.CreateFCmp(CmpInst::FCMP_OEQ, lhs, rhs);
        case node_tag::ne:
          return builder.CreateFCmp(CmpInst::FCMP_UNE, lhs, rhs);
        case node_tag::lt:
          return builder.CreateFCmp(CmpInst::FCMP_OLT, lhs, rhs);
        case node_tag::le:
          return builder.CreateFCmp(CmpInst::FCMP_OLE, lhs, rhs);
        case node_tag::gt:
          return builder.CreateFCmp(CmpInst::FCMP_OGT, lhs, rhs);
        default:
          return builder.CreateFCmp(CmpInst::FCMP_OGE, lhs, rhs);
        }
      }
      rhs = cast_value(rhs, lhs->getType(), error);
      if (rhs == nullptr)
        return nullptr;
      using llvm::CmpInst;
      switch (_cur.tree->tag(n)) {
      case node_tag::eq:
        return builder.CreateICmp(CmpInst::ICMP_EQ, lhs, rhs);
      case node_tag::ne:
        return builder.CreateICmp(CmpInst::ICMP_NE, lhs, rhs);
      case node_tag::lt:
        return builder.CreateICmp(CmpInst::ICMP_SLT, lhs, rhs);
      case node_tag::le:
        return builder.CreateICmp(CmpInst::ICMP_SLE, lhs, rhs);
      case node_tag::gt:
        return builder.CreateICmp(CmpInst::ICMP_SGT, lhs, rhs);
      default:
        return builder.CreateICmp(CmpInst::ICMP_SGE, lhs, rhs);
      }
    }
    case node_tag::logical_and:
    case node_tag::logical_or: {
      const bool is_and = _cur.tree->tag(n) == node_tag::logical_and;
      llvm::Function *fn = builder.GetInsertBlock()->getParent();
      llvm::BasicBlock *rhs_bb = llvm::BasicBlock::Create(
          _ctx, is_and ? "and.rhs" : "or.rhs", fn);
      llvm::BasicBlock *merge_bb = llvm::BasicBlock::Create(
          _ctx, is_and ? "and.end" : "or.end", fn);
      llvm::Value *lhs = emit_value(_cur.tree->lhs(n), builder, error);
      if (lhs == nullptr)
        return nullptr;
      if (!is_bool_type(lhs->getType())) {
        error = "logical operators need booleans";
        return nullptr;
      }
      llvm::BasicBlock *lhs_bb = builder.GetInsertBlock();
      // Short-circuit: only evaluate the right side when it matters.
      if (is_and)
        builder.CreateCondBr(lhs, rhs_bb, merge_bb);
      else
        builder.CreateCondBr(lhs, merge_bb, rhs_bb);
      builder.SetInsertPoint(rhs_bb);
      llvm::Value *rhs = emit_value(_cur.tree->rhs(n), builder, error);
      if (rhs == nullptr)
        return nullptr;
      if (!is_bool_type(rhs->getType())) {
        error = "logical operators need booleans";
        return nullptr;
      }
      llvm::BasicBlock *rhs_end = builder.GetInsertBlock();
      builder.CreateBr(merge_bb);
      builder.SetInsertPoint(merge_bb);
      llvm::PHINode *phi =
          builder.CreatePHI(llvm::Type::getInt1Ty(_ctx), 2);
      phi->addIncoming(
          llvm::ConstantInt::get(llvm::Type::getInt1Ty(_ctx),
                                  is_and ? 0 : 1),
          lhs_bb);
      phi->addIncoming(rhs, rhs_end);
      return phi;
    }
    case node_tag::field_access: {
      address addr;
      if (!emit_address(n, builder, error, addr))
        return nullptr;
      return builder.CreateLoad(addr.pointee, addr.ptr);
    }
    case node_tag::struct_literal:
      return emit_struct_literal(n, builder, error);
    case node_tag::string_literal:
      return emit_string(spelling_of(n), builder, error);
    case node_tag::call:
      return emit_call(n, builder, error);
    case node_tag::add:
    case node_tag::sub:
    case node_tag::mul:
    case node_tag::div:
    case node_tag::rem: {
      llvm::Value *lhs = emit_value(_cur.tree->lhs(n), builder, error);
      if (lhs == nullptr)
        return nullptr;
      llvm::Value *rhs = emit_value(_cur.tree->rhs(n), builder, error);
      if (rhs == nullptr)
        return nullptr;
      if (!is_numeric_type(lhs->getType()) ||
          !is_numeric_type(rhs->getType())) {
        error = "arithmetic needs numbers";
        return nullptr;
      }
      if (is_float_type(lhs->getType()) ||
          is_float_type(rhs->getType())) {
        llvm::Type *fty = llvm::Type::getDoubleTy(_ctx);
        lhs = cast_value(lhs, fty, error);
        if (lhs == nullptr)
          return nullptr;
        rhs = cast_value(rhs, fty, error);
        if (rhs == nullptr)
          return nullptr;
        switch (_cur.tree->tag(n)) {
        case node_tag::add:
          return builder.CreateFAdd(lhs, rhs);
        case node_tag::sub:
          return builder.CreateFSub(lhs, rhs);
        case node_tag::mul:
          return builder.CreateFMul(lhs, rhs);
        case node_tag::div:
          return builder.CreateFDiv(lhs, rhs);
        default:
          return builder.CreateFRem(lhs, rhs);
        }
      }
      rhs = cast_value(rhs, lhs->getType(), error);
      if (rhs == nullptr)
        return nullptr;
      switch (_cur.tree->tag(n)) {
      case node_tag::add:
        return builder.CreateAdd(lhs, rhs);
      case node_tag::sub:
        return builder.CreateSub(lhs, rhs);
      case node_tag::mul:
        return builder.CreateMul(lhs, rhs);
      case node_tag::div:
        return builder.CreateSDiv(lhs, rhs);
      default:
        return builder.CreateSRem(lhs, rhs);
      }
    }
    default:
      error = "expression is not supported yet";
      return nullptr;
    }
  }

  llvm::Value *emit_string(std::string_view raw, llvm::IRBuilder<> &builder,
                          std::string &error) {
    std::string cooked;
    cooked.reserve(raw.size() + 1);
    for (std::size_t i = 0; i < raw.size(); ++i) {
      if (raw[i] != '\\') {
        cooked += raw[i];
        continue;
      }
      if (++i >= raw.size()) {
        error = "bad escape in string literal";
        return nullptr;
      }
      switch (raw[i]) {
      case 'n':
        cooked += '\n';
        break;
      case 't':
        cooked += '\t';
        break;
      case 'r':
        cooked += '\r';
        break;
      case '0':
        cooked += '\0';
        break;
      case '\\':
        cooked += '\\';
        break;
      case '\'':
        cooked += '\'';
        break;
      case '"':
        cooked += '"';
        break;
      default:
        error = "bad escape in string literal";
        return nullptr;
      }
    }

    llvm::Constant *data =
        llvm::ConstantDataArray::getString(_ctx, cooked, /*AddNull=*/true);
    const std::string global_name =
        "__str_" + std::to_string(_string_counter++);
    auto *global = new llvm::GlobalVariable(
        *_mod, data->getType(), /*isConstant=*/true,
        llvm::GlobalValue::PrivateLinkage, data, global_name);
    global->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
    global->setAlignment(llvm::Align(1));

    llvm::Value *zero =
        llvm::ConstantInt::get(llvm::Type::getInt32Ty(_ctx), 0);
    return builder.CreateInBoundsGEP(global->getValueType(), global,
                                     {zero, zero});
  }

  llvm::Value *emit_call(node_id n, llvm::IRBuilder<> &builder,
                         std::string &error) {
    const auto callee_node = _cur.tree->lhs(n);
    const std::string name(spelling_of(callee_node));
    llvm::Function *callee = _mod->getFunction(name);
    if (callee == nullptr) {
      error = "call to unknown function '" + name + "'";
      return nullptr;
    }
    const auto args_range =
        _cur.tree->extra<ast::call_extra>(_cur.tree->rhs_extra(n)).args;
    const auto arg_ids = _cur.tree->range<node_id>(args_range);
    if (arg_ids.size() != callee->arg_size()) {
      error = "wrong number of arguments in call to '" + name + "'";
      return nullptr;
    }
    std::vector<llvm::Value *> args;
    std::uint32_t i = 0;
    for (node_id a : arg_ids) {
      llvm::Value *v = emit_value(a, builder, error);
      if (v == nullptr)
        return nullptr;
      llvm::Type *param_ty = callee->getFunctionType()->getParamType(i);
      if (v->getType() != param_ty) {
        if (is_int_type(v->getType()) && is_int_type(param_ty)) {
          v = cast_int(v, param_ty, error);
          if (v == nullptr) {
            error += " in argument " + std::to_string(i) + " of '" + name +
                     "'";
            return nullptr;
          }
        } else {
          error = "argument " + std::to_string(i) + " type mismatch in '" +
                  name + "'";
          return nullptr;
        }
      }
      args.push_back(v);
      ++i;
    }
    return builder.CreateCall(callee, args);
  }
};

} // namespace

std::expected<std::unique_ptr<llvm::Module>, codegen_error>
generate(llvm::LLVMContext &ctx, const codegen_input &in) {
  if (in.units.empty())
    return std::unexpected(codegen_error{"no translation units provided", 0, ast::node_id::none});

  auto mod = std::make_unique<llvm::Module>(in.module_name, ctx);
  if (in.target == codegen_target::wasm32) {
    mod->setTargetTriple(llvm::Triple("wasm32-unknown-unknown"));
    // Canonical wasm32 data layout (matches clang's default).
    mod->setDataLayout("e-m:e-p:32:32-p10:8:8-p20:8:8-i64:64-n32:64-S128");
  } else {
    mod->setTargetTriple(
        llvm::Triple(llvm::sys::getDefaultTargetTriple()));
  }
  generator gen(ctx, mod.get());

  std::string error;
  if (!gen.run(in.units, error))
    return std::unexpected(
        codegen_error{std::move(error), gen.err_unit(), gen.err_node()});

  std::string verify_msg;
  llvm::raw_string_ostream verify_out(verify_msg);
  if (llvm::verifyModule(*mod, &verify_out)) {
    verify_out.flush();
    return std::unexpected(codegen_error{"invalid IR: " + verify_msg, 0, gen.err_node()});
  }

  return mod;
}

} // namespace pit::codegen
