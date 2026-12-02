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
  node_id type_node{node_id::none};
  llvm::StructType *known_struct{nullptr};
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
  llvm::StructType *as_struct{nullptr};
};

struct impl_entry {
  std::uint32_t unit{0};
  node_id decl{node_id::none};
  std::vector<std::string> generic_names;
};

struct method_job {
  llvm::Function *fn{nullptr};
  std::uint32_t impl_unit{0};
  node_id method{node_id::none};
  std::vector<std::string> env_names;
  std::vector<llvm::Type *> env_types;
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
        if (tag == node_tag::error_decl) {
          const auto members = _cur.tree->range<node_id>(
              _cur.tree->extra<ast::call_extra>(
                  _cur.tree->lhs_extra(root)).args);
          for (node_id m : members) {
            const std::string name(spelling(_cur.tree->main_token(m)));
            if (_error_codes.contains(name)) {
              error = "duplicate error '" + name + "'";
              return false;
            }
            _error_codes[name] =
                static_cast<std::uint32_t>(_error_codes.size());
          }
          continue;
        }
        if (tag == node_tag::impl_decl) {
          if (!register_impl(root, _err_unit, error))
            return false;
          continue;
        }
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
        if (tag == node_tag::struct_decl || tag == node_tag::impl_decl ||
            tag == node_tag::error_decl)
          continue;
        if (tag != node_tag::fn_decl && tag != node_tag::extern_fn) {
          error =
              "only top-level functions, structs, and impls are supported yet";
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
    // Pass 3: emit lazily-declared method bodies. The queue can grow
    // while emitting (mutual recursion), so index instead of iterating.
    for (std::size_t i = 0; i < _method_queue.size(); ++i) {
      const method_job job = _method_queue[i];
      _err_node = job.method;
      if (!emit_method_body(job, error))
        return false;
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
  struct struct_layout {
    struct_entry entry;
    std::vector<llvm::Type *> args;
    std::vector<std::string> generic_names;
    std::vector<std::string> field_names;
    std::vector<node_id> field_type_nodes;
  };
  std::unordered_map<llvm::StructType *, struct_layout> _struct_layouts;
  std::unordered_map<llvm::StructType *, llvm::Type *> _optional_elem;
  std::unordered_map<llvm::Type *, llvm::StructType *> _optional_types;
  std::unordered_map<std::string, std::uint32_t> _error_codes;
  std::unordered_map<llvm::StructType *, llvm::Type *> _error_union_elem;
  std::unordered_map<llvm::Type *, llvm::StructType *> _error_union_types;
  std::vector<std::string> _env_names;
  std::vector<llvm::Type *> _env_types;
  std::unordered_map<std::string, std::vector<impl_entry>> _impls;
  struct method_entry {
    llvm::Function *fn{nullptr};
    bool takes_receiver{false};
  };

  struct method_callee {
    llvm::Function *fn{nullptr};
    bool takes_receiver{false};
  };
  std::unordered_map<std::string, method_entry> _methods;
  std::vector<method_job> _method_queue;

  struct env_guard {
    generator &gen;
    std::vector<std::string> saved_names;
    std::vector<llvm::Type *> saved_types;

    env_guard(generator &g, std::vector<std::string> names,
              std::vector<llvm::Type *> types)
        : gen(g), saved_names(std::move(gen._env_names)),
          saved_types(std::move(gen._env_types)) {
      gen._env_names = std::move(names);
      gen._env_types = std::move(types);
    }
    ~env_guard() {
      gen._env_names = std::move(saved_names);
      gen._env_types = std::move(saved_types);
    }
    env_guard(const env_guard &) = delete;
    env_guard &operator=(const env_guard &) = delete;
  };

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
               node_id type_node, llvm::StructType *known_struct,
               std::string &error) {
    auto &top = _scopes.back();
    if (name.empty() || top.contains(name)) {
      error = "invalid or duplicate local '" + name + "'";
      return false;
    }
    top[name] = scope_entry{slot, type_node, known_struct};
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
  struct deferred_action {
    node_id expr{node_id::none};
    bool on_error{false};
  };
  std::vector<deferred_action> _defer_stack;
  std::vector<loop_info> _loops;
  llvm::Type *_cur_ret_ty{nullptr};
  std::string _cur_fn_name;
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
    if (name == "i8")
      return llvm::Type::getInt8Ty(_ctx);
    if (name == "i16" || name == "u16")
      return llvm::Type::getInt16Ty(_ctx);
    if (name == "i32")
      return llvm::Type::getInt32Ty(_ctx);
    if (name == "i64")
      return llvm::Type::getInt64Ty(_ctx);
    if (name == "i128" || name == "u128")
      return llvm::Type::getInt128Ty(_ctx);
    if (name == "u32")
      return llvm::Type::getInt32Ty(_ctx);
    if (name == "u64")
      return llvm::Type::getInt64Ty(_ctx);
    if (name == "u8")
      return llvm::Type::getInt8Ty(_ctx);
    if (name == "isize" || name == "usize") {
      // Pointer-sized: 64 bits natively, 32 bits on wasm32.
      const bool is64 =
          !llvm::Triple(_mod->getTargetTriple()).isArch32Bit();
      return is64 ? llvm::Type::getInt64Ty(_ctx)
                  : llvm::Type::getInt32Ty(_ctx);
    }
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
    std::vector<node_id> field_type_nodes;
    {
      unit_guard guard(*this, entry.unit);
      const ast::tree *tree = _cur.tree;
      const auto extra =
          tree->extra<ast::struct_extra>(tree->lhs_extra(entry.decl));
      for (node_id f : tree->range<node_id>(extra.fields))
        field_type_nodes.push_back(tree->lhs(f));
    }
    struct_layout layout{entry,
                         args,
                         param_names,
                         std::move(field_names),
                         std::move(field_type_nodes)};
    _struct_layouts[type] = std::move(layout);
    return type;
  }

  std::string struct_name_of(const struct_entry &entry) {
    unit_guard guard(*this, entry.unit);
    return std::string(spelling_of(entry.decl));
  }

  bool register_impl(node_id root, std::uint32_t unit, std::string &error) {
    _err_node = root;
    const ast::tree *tree = _cur.tree;
    const auto extra = tree->extra<ast::impl_extra>(tree->lhs_extra(root));
    const node_id target = extra.target_type;
    std::string name;
    if (tree->tag(target) == node_tag::type_name) {
      name = std::string(spelling(tree->main_token(target)));
    } else if (tree->tag(target) == node_tag::type_generic) {
      const node_id base = tree->lhs(target);
      if (tree->tag(base) != node_tag::type_name) {
        error = "impl target must be a struct";
        return false;
      }
      name = std::string(spelling(tree->main_token(base)));
    } else {
      error = "impl target must be a struct";
      return false;
    }
    impl_entry entry{unit, root, {}};
    for (node_id g : tree->range<node_id>(extra.generic_params))
      entry.generic_names.push_back(std::string(spelling(tree->main_token(g))));
    _impls[name].push_back(std::move(entry));
    return true;
  }

  bool match_target(node_id target, const struct_entry &receiver,
                    const std::vector<llvm::Type *> &receiver_args,
                    const std::vector<std::string> &generic_names,
                    std::vector<llvm::Type *> &env, std::string &error) {
    // _cur must be the impl's unit. Binds impl generic params by unifying
    // the impl target against the concrete receiver instantiation.
    if (_cur.tree->tag(target) == node_tag::type_name) {
      return spelling(_cur.tree->main_token(target)) ==
             struct_name_of(receiver);
    }
    if (_cur.tree->tag(target) != node_tag::type_generic)
      return false;
    const node_id base = _cur.tree->lhs(target);
    if (_cur.tree->tag(base) != node_tag::type_name)
      return false;
    if (spelling(_cur.tree->main_token(base)) != struct_name_of(receiver))
      return false;
    const auto args_range =
        _cur.tree->range<node_id>(_cur.tree->data_range(_cur.tree->rhs(target)));
    std::vector<node_id> arg_nodes;
    for (node_id a : args_range)
      arg_nodes.push_back(a);
    if (arg_nodes.size() != receiver_args.size())
      return false;
    for (std::size_t i = 0; i < arg_nodes.size(); ++i) {
      const node_id a = arg_nodes[i];
      if (_cur.tree->tag(a) == node_tag::type_name) {
        const std::string name(spelling(_cur.tree->main_token(a)));
        bool is_param = false;
        for (std::size_t j = 0; j < generic_names.size(); ++j) {
          if (generic_names[j] != name)
            continue;
          is_param = true;
          if (env[j] != nullptr && env[j] != receiver_args[i]) {
            error = "conflicting generic arguments for method";
            return false;
          }
          env[j] = receiver_args[i];
        }
        if (is_param)
          continue;
      }
      // Concrete argument: must equal the receiver's type exactly.
      llvm::Type *concrete =
          lower_type_node(a, generic_names, env, error);
      if (concrete == nullptr)
        return false;
      if (concrete != receiver_args[i])
        return false;
    }
    return true;
  }

  method_callee get_or_declare_method(llvm::StructType *receiver,
                                          const std::string &method_name,
                                          std::string &error) {
    _err_node = node_id::none;
    const auto identity = _struct_layouts.find(receiver);
    if (identity == _struct_layouts.end()) {
      error = "internal error: unknown struct layout";
      return method_callee{};
    }
    const struct_entry entry = identity->second.entry;
    const std::vector<llvm::Type *> receiver_args = identity->second.args;
    const std::string struct_name = struct_name_of(entry);
    const std::string fn_name =
        receiver->getName().str() + "." + method_name;

    const auto memo = _methods.find(fn_name);
    if (memo != _methods.end())
      return method_callee{memo->second.fn, memo->second.takes_receiver};

    const auto impls = _impls.find(struct_name);
    if (impls == _impls.end()) {
      error = "unknown method '" + method_name + "' for struct '" + struct_name +
              "'";
      return method_callee{};
    }

    for (const impl_entry &impl : impls->second) {
      unit_guard guard(*this, impl.unit);
      const ast::tree *tree = _cur.tree;
      const auto extra = tree->extra<ast::impl_extra>(tree->lhs_extra(impl.decl));
      node_id method = node_id::none;
      for (node_id m : tree->range<node_id>(extra.methods)) {
        if (tree->tag(m) == node_tag::fn_decl &&
            spelling(tree->main_token(m)) == method_name) {
          method = m;
          break;
        }
      }
      if (method == node_id::none)
        continue;

      const auto fe = tree->extra<ast::fn_extra>(tree->lhs_extra(method));
      if (!tree->range<node_id>(fe.generic_params).empty()) {
        error = "generic methods are not supported yet";
        return method_callee{};
      }

      std::vector<llvm::Type *> env(impl.generic_names.size(), nullptr);
      if (!match_target(extra.target_type, entry, receiver_args,
                        impl.generic_names, env, error))
        continue;
      for (llvm::Type *bound : env) {
        if (bound == nullptr) {
          error = "cannot infer generic arguments for method '" + method_name +
                  "'";
          return method_callee{};
        }
      }

      // A leading bare `self` or a first parameter named `self` takes
      // the receiver; anything else is an associated function.
      bool takes_receiver = false;
      {
        bool first = true;
        for (node_id pm : tree->range<node_id>(fe.params)) {
          if (first &&
              (tree->tag(pm) == node_tag::self_param ||
               spelling(tree->main_token(pm)) == "self"))
            takes_receiver = true;
          first = false;
        }
      }

      std::vector<llvm::Type *> param_types;
      bool first = true;
      for (node_id pm : tree->range<node_id>(fe.params)) {
        if (first && tree->tag(pm) == node_tag::self_param) {
          param_types.push_back(receiver);
        } else {
          llvm::Type *pt =
              lower_type_node(tree->lhs(pm), impl.generic_names, env, error);
          if (pt == nullptr)
            return method_callee{};
          param_types.push_back(pt);
        }
        first = false;
      }

      llvm::Type *ret = llvm::Type::getVoidTy(_ctx);
      if (fe.return_type != node_id::none) {
        ret = lower_type_node(fe.return_type, impl.generic_names, env, error);
        if (ret == nullptr)
          return method_callee{};
      }

      llvm::FunctionType *fn_ty =
          llvm::FunctionType::get(ret, param_types, /*isVarArg=*/false);
      llvm::Function *fn = llvm::Function::Create(
          fn_ty, llvm::Function::ExternalLinkage, fn_name, _mod);
      _methods[fn_name] = method_entry{fn, takes_receiver};
      _method_queue.push_back(method_job{fn, impl.unit, method,
                                         impl.generic_names, env});
      return method_callee{fn, takes_receiver};
    }

    error = "unknown method '" + method_name + "' for struct '" + struct_name +
            "'";
    return method_callee{};
  }

  llvm::Value *emit_arg_value(node_id arg, llvm::Function *fn, std::size_t i,
                             const std::string &name, llvm::IRBuilder<> &builder,
                             std::string &error) {
    _err_node = arg;
    llvm::Type *param_ty = fn->getFunctionType()->getParamType(
        static_cast<std::uint32_t>(i));
    if (_cur.tree->tag(arg) == node_tag::none_literal) {
      llvm::Value *v = emit_none(arg, param_ty, builder, error);
      if (v == nullptr)
        return nullptr;
      return v;
    }
    if (_cur.tree->tag(arg) == node_tag::error_value) {
      llvm::Value *v = emit_error_value(arg, param_ty, builder, error);
      if (v == nullptr)
        return nullptr;
      return v;
    }
    if (_cur.tree->tag(arg) == node_tag::string_literal &&
        is_u8_slice(param_ty)) {
      return emit_string_slice(arg, param_ty, builder, error);
    }
    llvm::Value *v = emit_value(arg, builder, error);
    if (v == nullptr)
      return nullptr;
    v = cast_int(v, param_ty, error);
    if (v == nullptr) {
      error += " in argument " + std::to_string(i) + " of '" + name + "'";
      return nullptr;
    }
    return v;
  }

  llvm::Value *emit_static_call(node_id n, node_id callee,
                                llvm::StructType *struct_type,
                                llvm::IRBuilder<> &builder,
                                std::string &error) {
    _err_node = n;
    const std::string method(spelling(_cur.tree->main_token(callee)));
    const method_callee found =
        get_or_declare_method(struct_type, method, error);
    if (found.fn == nullptr)
      return nullptr;
    if (found.takes_receiver) {
      error = "method '" + method + "' needs a receiver value";
      return nullptr;
    }

    const auto arg_range =
        _cur.tree->range<node_id>(_cur.tree->extra<ast::call_extra>(
                                              _cur.tree->rhs_extra(n)).args);
    std::vector<node_id> arg_nodes;
    for (node_id a : arg_range)
      arg_nodes.push_back(a);
    if (arg_nodes.size() != found.fn->arg_size()) {
      error = "wrong number of arguments in call to '" + method + "'";
      return nullptr;
    }
    std::vector<llvm::Value *> call_args;
    for (std::size_t i = 0; i < arg_nodes.size(); ++i) {
      llvm::Value *v =
          emit_arg_value(arg_nodes[i], found.fn, i, method, builder, error);
      if (v == nullptr)
        return nullptr;
      call_args.push_back(v);
    }
    return builder.CreateCall(found.fn, call_args);
  }

  llvm::Value *emit_method_call(node_id n, node_id callee,
                                llvm::IRBuilder<> &builder,
                                std::string &error) {
    _err_node = n;
    const node_id base_node = _cur.tree->lhs(callee);
    const auto base_tag = _cur.tree->tag(base_node);
    // Associated function on an explicit type: `Type.m()` / `V<T>.m()`.
    if (base_tag == node_tag::type_name || base_tag == node_tag::type_generic) {
      llvm::Type *resolved = lower_type_node(base_node, {}, {}, error);
      if (resolved == nullptr)
        return nullptr;
      auto *struct_type =
          llvm::dyn_cast<llvm::StructType>(resolved);
      if (struct_type == nullptr) {
        error = "cannot call an associated function on a non-struct type";
        return nullptr;
      }
      return emit_static_call(n, callee, struct_type, builder, error);
    }
    // Bare `Name.m()`: a value if a local is in scope, else a static call.
    if (base_tag == node_tag::identifier) {
      const std::string base_name(spelling(_cur.tree->main_token(base_node)));
      if (lookup(base_name) == nullptr) {
        const auto found_struct = _structs.find(base_name);
        if (found_struct != _structs.end()) {
          if (generic_count_of(found_struct->second) != 0) {
            error = "generic struct '" + base_name + "' needs arguments";
            return nullptr;
          }
          llvm::StructType *struct_type =
              instantiate_struct(found_struct->second, {}, error);
          if (struct_type == nullptr)
            return nullptr;
          return emit_static_call(n, callee, struct_type, builder, error);
        }
      }
    }
    address receiver;
    if (!emit_address(_cur.tree->lhs(callee), builder, error, receiver))
      return nullptr;
    auto *struct_type = llvm::dyn_cast<llvm::StructType>(receiver.pointee);
    if (struct_type == nullptr) {
      error = "cannot call method on non-struct value";
      return nullptr;
    }
    const std::string method(spelling(_cur.tree->main_token(callee)));
    const method_callee resolved =
        get_or_declare_method(struct_type, method, error);
    llvm::Function *fn = resolved.fn;
    if (fn == nullptr)
      return nullptr;
    if (!resolved.takes_receiver) {
      error = "cannot call associated function '" + method +
              "' on a value; use Type." + method + "()";
      return nullptr;
    }
    if (fn->arg_size() == 0) {
      error = "internal error: method has no receiver";
      return nullptr;
    }

    const auto arg_range =
        _cur.tree->range<node_id>(_cur.tree->extra<ast::call_extra>(
                                              _cur.tree->rhs_extra(n)).args);
    std::vector<node_id> arg_nodes;
    for (node_id a : arg_range)
      arg_nodes.push_back(a);
    if (arg_nodes.size() + 1 != fn->arg_size()) {
      error = "wrong number of arguments in method call";
      return nullptr;
    }

    std::vector<llvm::Value *> call_args;
    llvm::Type *first_ty = fn->getFunctionType()->getParamType(0);
    if (first_ty->isPointerTy()) {
      call_args.push_back(receiver.ptr);
    } else {
      call_args.push_back(builder.CreateLoad(receiver.pointee, receiver.ptr));
    }
    for (std::size_t i = 0; i < arg_nodes.size(); ++i) {
      llvm::Value *v =
          emit_arg_value(arg_nodes[i], fn, i + 1, method, builder, error);
      if (v == nullptr)
        return nullptr;
      call_args.push_back(v);
    }
    return builder.CreateCall(fn, call_args);
  }

  bool emit_method_body(const method_job &job, std::string &error) {
    unit_guard guard(*this, job.impl_unit);
    env_guard env(*this, job.env_names, job.env_types);
    const ast::tree *tree = _cur.tree;
    const auto fe = tree->extra<ast::fn_extra>(tree->lhs_extra(job.method));
    const std::string name(spelling(tree->main_token(job.method)));

    llvm::BasicBlock *entry =
        llvm::BasicBlock::Create(_ctx, "entry", job.fn);
    llvm::IRBuilder<> builder(entry);
    _builder_ptr = &builder;
    _cur_ret_ty = job.fn->getReturnType();
    _cur_fn_name = name;
    scope_frame function_scope(*this);

    std::uint32_t i = 0;
    for (node_id pm : tree->range<node_id>(fe.params)) {
      const std::string pname(spelling(tree->main_token(pm)));
      llvm::Type *pt = job.fn->getFunctionType()->getParamType(i);
      llvm::AllocaInst *slot = builder.CreateAlloca(pt, nullptr, pname);
      builder.CreateStore(job.fn->getArg(i), slot);
      if (!declare(pname, slot, tree->lhs(pm),
                   llvm::dyn_cast<llvm::StructType>(pt), error))
        return false;
      ++i;
    }

    const auto body = tree->rhs(job.method);
    llvm::Type *ret_ty = job.fn->getReturnType();
    _defer_stack.clear();
    if (!emit_block(body, builder, ret_ty, name, error))
      return false;

    if (builder.GetInsertBlock()->getTerminator() == nullptr) {
      llvm::Type *payload = nullptr;
      if (ret_ty->isVoidTy() ||
          (error_union_payload(ret_ty, payload) && payload->isVoidTy())) {
        if (!emit_deferred(builder, false, error))
          return false;
        if (ret_ty->isVoidTy()) {
          builder.CreateRetVoid();
        } else {
          llvm::Value *ok = emit_null_union(ret_ty, builder, error);
          if (ok == nullptr)
            return false;
          builder.CreateRet(ok);
        }
      } else if (llvm::pred_empty(builder.GetInsertBlock())) {
        builder.CreateUnreachable();
      } else {
        error = "function '" + name + "' is missing a return value";
        return false;
      }
    }
    _builder_ptr = nullptr;
    return true;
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
      for (std::size_t i = 0; i < _env_names.size(); ++i) {
        if (_env_names[i] == name)
          return _env_types[i];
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
    case node_tag::type_error_union: {
      llvm::Type *elem =
          lower_type_node(_cur.tree->lhs(n), param_names, param_args, error);
      if (elem == nullptr)
        return nullptr;
      const auto hit = _error_union_types.find(elem);
      if (hit != _error_union_types.end())
        return hit->second;
      llvm::StructType *type;
      if (elem->isVoidTy()) {
        type = llvm::StructType::create(
            _ctx, {llvm::Type::getInt1Ty(_ctx), llvm::Type::getInt32Ty(_ctx)},
            "pit.result.void");
      } else {
        type = llvm::StructType::create(
            _ctx,
            {llvm::Type::getInt1Ty(_ctx), elem, llvm::Type::getInt32Ty(_ctx)},
            "pit.result");
      }
      _error_union_types[elem] = type;
      _error_union_elem[type] = elem;
      return type;
    }
    case node_tag::type_optional: {
      llvm::Type *elem =
          lower_type_node(_cur.tree->lhs(n), param_names, param_args, error);
      if (elem == nullptr)
        return nullptr;
      if (elem->isVoidTy()) {
        error = "optional void is not a type";
        return nullptr;
      }
      const auto hit = _optional_types.find(elem);
      if (hit != _optional_types.end())
        return hit->second;
      llvm::StructType *type = llvm::StructType::create(
          _ctx, {llvm::Type::getInt1Ty(_ctx), elem}, "pit.optional");
      _optional_types[elem] = type;
      _optional_elem[type] = elem;
      return type;
    }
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
  llvm::Value *emit_none(node_id n, llvm::Type *ty, llvm::IRBuilder<> &builder,
                         std::string &error) {
    _err_node = n;
    auto *struct_type = llvm::dyn_cast<llvm::StructType>(ty);
    const auto found = struct_type == nullptr
                           ? _optional_elem.end()
                           : _optional_elem.find(struct_type);
    if (struct_type == nullptr || found == _optional_elem.end()) {
      error = "none needs an optional type";
      return nullptr;
    }
    llvm::Value *slot =
        builder.CreateAlloca(struct_type, nullptr, "none.lit");
    builder.CreateStore(llvm::ConstantInt::getFalse(_ctx),
                        builder.CreateStructGEP(struct_type, slot, 0));
    builder.CreateStore(llvm::UndefValue::get(found->second),
                        builder.CreateStructGEP(struct_type, slot, 1));
    return builder.CreateLoad(struct_type, slot, "none.val");
  }

  llvm::Value *cast_value(llvm::Value *v, llvm::Type *ty,
                          std::string &error) {
    if (v->getType() == ty)
      return v;
    if (auto *struct_type = llvm::dyn_cast<llvm::StructType>(ty)) {
      const auto efound = _error_union_elem.find(struct_type);
      if (efound != _error_union_elem.end()) {
        llvm::Value *payload = v;
        if (!efound->second->isVoidTy()) {
          payload = cast_value(v, efound->second, error);
          if (payload == nullptr)
            return nullptr;
        }
        llvm::Value *slot =
            _builder().CreateAlloca(struct_type, nullptr, "ok.lit");
        _builder().CreateStore(llvm::ConstantInt::getFalse(_ctx),
                               _builder().CreateStructGEP(struct_type, slot, 0));
        if (!efound->second->isVoidTy()) {
          _builder().CreateStore(
              payload, _builder().CreateStructGEP(struct_type, slot, 1));
        }
        _builder().CreateStore(
            llvm::ConstantInt::get(_ctx, llvm::APInt(32, 0)),
            _builder().CreateStructGEP(
                struct_type, slot,
                efound->second->isVoidTy() ? 1u : 2u));
        return _builder().CreateLoad(struct_type, slot, "ok.val");
      }
      const auto found = _optional_elem.find(struct_type);
      if (found != _optional_elem.end()) {
        llvm::Value *payload = cast_value(v, found->second, error);
        if (payload == nullptr)
          return nullptr;
        llvm::Value *slot =
            _builder().CreateAlloca(struct_type, nullptr, "some.lit");
        _builder().CreateStore(llvm::ConstantInt::getTrue(_ctx),
                               _builder().CreateStructGEP(struct_type, slot, 0));
        _builder().CreateStore(payload,
                               _builder().CreateStructGEP(struct_type, slot, 1));
        return _builder().CreateLoad(struct_type, slot, "some.val");
      }
    }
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
    _cur_ret_ty = llvm_fn->getReturnType();
    _cur_fn_name = name;
    scope_frame function_scope(*this);

    // Parameters become allocas so identifiers uniformly load from slots.
    std::uint32_t i = 0;
    for (node_id p : _cur.tree->range<node_id>(extra.params)) {
      const std::string pname(spelling_of(p));
      llvm::Type *pt = llvm_fn->getFunctionType()->getParamType(i);
      llvm::AllocaInst *slot = builder.CreateAlloca(pt, nullptr, pname);
      builder.CreateStore(llvm_fn->getArg(i), slot);
      if (!declare(pname, slot, _cur.tree->lhs(p),
                   llvm::dyn_cast<llvm::StructType>(pt), error))
        return false;
      ++i;
    }

    const auto body = _cur.tree->rhs(fn);
    llvm::Type *ret_ty = llvm_fn->getReturnType();
    _defer_stack.clear();
    if (!emit_block(body, builder, ret_ty, name, error))
      return false;

    if (builder.GetInsertBlock()->getTerminator() == nullptr) {
      llvm::Type *payload = nullptr;
      if (ret_ty->isVoidTy() ||
          (error_union_payload(ret_ty, payload) && payload->isVoidTy())) {
        if (!emit_deferred(builder, false, error))
          return false;
        if (ret_ty->isVoidTy()) {
          builder.CreateRetVoid();
        } else {
          llvm::Value *ok = emit_null_union(ret_ty, builder, error);
          if (ok == nullptr)
            return false;
          builder.CreateRet(ok);
        }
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
      llvm::Type *ret_payload = nullptr;
      const bool ret_is_eu = error_union_payload(ret_ty, ret_payload);
      if (ret_ty->isVoidTy()) {
        if (value != node_id::none) {
          error = "void function '" + fn_name +
                  "' cannot return a value";
          return false;
        }
        if (!_defer_stack.empty() &&
            !emit_deferred(builder, false, error))
          return false;
        builder.CreateRetVoid();
        return true;
      }
      if (value == node_id::none) {
        if (!ret_is_eu || !ret_payload->isVoidTy()) {
          error = "function '" + fn_name + "' must return a value";
          return false;
        }
        // Bare `return;` is success for `!void`.
        if (!_defer_stack.empty() &&
            !emit_deferred(builder, false, error))
          return false;
        llvm::Value *ok = emit_null_union(ret_ty, builder, error);
        if (ok == nullptr)
          return false;
        builder.CreateRet(ok);
        return true;
      }
      if (_cur.tree->tag(value) == node_tag::none_literal) {
        llvm::Value *nv = emit_none(value, ret_ty, builder, error);
        if (nv == nullptr)
          return false;
        if (!_defer_stack.empty() &&
            !emit_deferred(builder, false, error))
          return false;
        builder.CreateRet(nv);
        return true;
      }
      if (_cur.tree->tag(value) == node_tag::error_value) {
        llvm::Value *ev = emit_error_value(value, ret_ty, builder, error);
        if (ev == nullptr)
          return false;
        if (!emit_deferred(builder, true, error))
          return false;
        builder.CreateRet(ev);
        return true;
      }
      if (_cur.tree->tag(value) == node_tag::string_literal &&
          is_u8_slice(ret_ty)) {
        llvm::Value *sv = emit_string_slice(value, ret_ty, builder, error);
        if (sv == nullptr)
          return false;
        if (!_defer_stack.empty() && !emit_deferred(builder, false, error))
          return false;
        builder.CreateRet(sv);
        return true;
      }
      if (_cur.tree->tag(value) == node_tag::try_expr && ret_is_eu &&
          ret_payload->isVoidTy()) {
        // `return try f();` in a `!void` function: propagate or succeed.
        if (emit_value(value, builder, error) == nullptr)
          return false;
        if (!_defer_stack.empty() &&
            !emit_deferred(builder, false, error))
          return false;
        llvm::Value *ok = emit_null_union(ret_ty, builder, error);
        if (ok == nullptr)
          return false;
        builder.CreateRet(ok);
        return true;
      }
      llvm::Value *v = emit_value(value, builder, error);
      if (v == nullptr)
        return false;
      v = cast_int(v, ret_ty, error);
      if (v == nullptr) {
        error += " in return of '" + fn_name + "'";
        return false;
      }
      if (ret_is_eu && !_defer_stack.empty()) {
        llvm::Value *has = builder.CreateExtractValue(v, 0);
        llvm::Function *fn = builder.GetInsertBlock()->getParent();
        llvm::BasicBlock *err_bb =
            llvm::BasicBlock::Create(_ctx, "ret.err", fn);
        llvm::BasicBlock *ok_bb =
            llvm::BasicBlock::Create(_ctx, "ret.ok", fn);
        builder.CreateCondBr(has, err_bb, ok_bb);
        builder.SetInsertPoint(err_bb);
        if (!emit_deferred(builder, true, error))
          return false;
        builder.CreateRet(v);
        builder.SetInsertPoint(ok_bb);
        if (!emit_deferred(builder, false, error))
          return false;
        builder.CreateRet(v);
        return true;
      }
      if (!_defer_stack.empty() && !emit_deferred(builder, false, error))
        return false;
      builder.CreateRet(v);
      return true;
    }
    case node_tag::expr_stmt: {
      const auto value = _cur.tree->lhs(stmt);
      return emit_value(value, builder, error) != nullptr;
    }
    case node_tag::const_decl:
    case node_tag::var_decl:
    case node_tag::let_decl: {
      const std::string name(spelling_of(stmt));
      const auto init = _cur.tree->rhs(stmt);
      if (init == node_id::none && _cur.tree->tag(stmt) != node_tag::let_decl) {
        error = "local '" + name + "' is missing an initializer";
        return false;
      }
      if (init == node_id::none) {
        llvm::Type *uty = resolve_type(_cur.tree->lhs(stmt), error);
        if (uty == nullptr || uty->isVoidTy()) {
          error = "unsupported local type for '" + name + "'";
          return false;
        }
        llvm::AllocaInst *uslot = builder.CreateAlloca(uty, nullptr, name);
        if (!declare(name, uslot, _cur.tree->lhs(stmt),
                     llvm::dyn_cast<llvm::StructType>(uty), error))
          return false;
        return true;
      }
      // Untyped bindings infer the type from the initializer.
      llvm::Type *ty = nullptr;
      if (_cur.tree->lhs(stmt) == node_id::none) {
        llvm::Value *probe = emit_value(init, builder, error);
        if (probe == nullptr)
          return false;
        ty = probe->getType();
        llvm::AllocaInst *slot = builder.CreateAlloca(ty, nullptr, name);
        builder.CreateStore(probe, slot);
        if (!declare(name, slot, node_id::none,
                     llvm::dyn_cast<llvm::StructType>(ty), error))
          return false;
        return true;
      }
      ty = resolve_type(_cur.tree->lhs(stmt), error);
      if (ty == nullptr || ty->isVoidTy()) {
        error = "unsupported local type for '" + name + "'";
        return false;
      }
      if (_cur.tree->tag(init) == node_tag::none_literal) {
        llvm::Value *v = emit_none(init, ty, builder, error);
        if (v == nullptr)
          return false;
        llvm::AllocaInst *slot = builder.CreateAlloca(ty, nullptr, name);
        builder.CreateStore(v, slot);
        if (!declare(name, slot, _cur.tree->lhs(stmt),
                     llvm::dyn_cast<llvm::StructType>(ty), error))
          return false;
        return true;
      }
      if (_cur.tree->tag(init) == node_tag::string_literal &&
          is_u8_slice(ty)) {
        llvm::Value *v = emit_string_slice(init, ty, builder, error);
        if (v == nullptr)
          return false;
        llvm::AllocaInst *slot = builder.CreateAlloca(ty, nullptr, name);
        builder.CreateStore(v, slot);
        if (!declare(name, slot, _cur.tree->lhs(stmt),
                     llvm::dyn_cast<llvm::StructType>(ty), error))
          return false;
        return true;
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
      if (!declare(name, slot, _cur.tree->lhs(stmt),
                   llvm::dyn_cast<llvm::StructType>(ty), error))
        return false;
      return true;
    }
    case node_tag::assign: {
      const auto target = _cur.tree->lhs(stmt);
      const auto value = _cur.tree->rhs(stmt);
      if (_cur.tree->tag(target) == node_tag::field_access ||
          _cur.tree->tag(target) == node_tag::index ||
          _cur.tree->tag(target) == node_tag::deref) {
        address addr;
        if (!emit_address(target, builder, error, addr))
          return false;
        if (_cur.tree->tag(value) == node_tag::none_literal) {
          llvm::Value *nv = emit_none(value, addr.pointee, builder, error);
          if (nv == nullptr)
            return false;
          builder.CreateStore(nv, addr.ptr);
          return true;
        }
        if (_cur.tree->tag(value) == node_tag::error_value) {
          llvm::Value *ev = emit_error_value(value, addr.pointee, builder, error);
          if (ev == nullptr)
            return false;
          builder.CreateStore(ev, addr.ptr);
          return true;
        }
        if (_cur.tree->tag(value) == node_tag::string_literal &&
            is_u8_slice(addr.pointee)) {
          llvm::Value *sv =
              emit_string_slice(value, addr.pointee, builder, error);
          if (sv == nullptr)
            return false;
          builder.CreateStore(sv, addr.ptr);
          return true;
        }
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
      if (_cur.tree->tag(value) == node_tag::none_literal) {
        llvm::Value *nv =
            emit_none(value, slot->slot->getAllocatedType(), builder, error);
        if (nv == nullptr)
          return false;
        builder.CreateStore(nv, slot->slot);
        return true;
      }
      if (_cur.tree->tag(value) == node_tag::error_value) {
        llvm::Value *ev =
            emit_error_value(value, slot->slot->getAllocatedType(), builder, error);
        if (ev == nullptr)
          return false;
        builder.CreateStore(ev, slot->slot);
        return true;
      }
      if (_cur.tree->tag(value) == node_tag::string_literal &&
          is_u8_slice(slot->slot->getAllocatedType())) {
        llvm::Value *sv = emit_string_slice(
            value, slot->slot->getAllocatedType(), builder, error);
        if (sv == nullptr)
          return false;
        builder.CreateStore(sv, slot->slot);
        return true;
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
      if (extra.capture != ast::token_id::none)
        return emit_if_let(stmt, extra, builder, ret_ty, fn_name, error);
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
    case node_tag::defer_stmt: {
      _defer_stack.push_back(deferred_action{_cur.tree->lhs(stmt), false});
      return true;
    }
    case node_tag::errdefer_stmt: {
      _defer_stack.push_back(deferred_action{_cur.tree->lhs(stmt), true});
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

  bool is_u8_slice(llvm::Type *type) {
    auto *struct_type = llvm::dyn_cast<llvm::StructType>(type);
    if (struct_type == nullptr)
      return false;
    const auto found = _struct_layouts.find(struct_type);
    if (found == _struct_layouts.end() || found->second.args.size() != 1)
      return false;
    if (found->second.args[0] != llvm::Type::getInt8Ty(_ctx))
      return false;
    return struct_name_of(found->second.entry) == "slice";
  }

  llvm::Type *static_llvm_type(node_id n) {
    const auto tag = _cur.tree->tag(n);
    if (tag == node_tag::identifier) {
      const std::string name(spelling_of(n));
      const scope_entry *slot = lookup(name);
      if (slot == nullptr || slot->type_node == node_id::none)
        return nullptr;
      std::string error;
      return lower_type_node(slot->type_node, _env_names, _env_types, error);
    }
    if (tag == node_tag::field_access) {
      llvm::StructType *base = static_struct_of(_cur.tree->lhs(n));
      if (base == nullptr)
        return nullptr;
      const auto layout = _struct_layouts.find(base);
      if (layout == _struct_layouts.end())
        return nullptr;
      std::uint32_t index = 0;
      std::string error;
      if (!field_index(base, spelling_of(n), index, error))
        return nullptr;
      return base->getElementType(index);
    }
    return nullptr;
  }

  llvm::StructType *static_struct_of(node_id n) {
    const auto tag = _cur.tree->tag(n);
    if (tag == node_tag::identifier) {
      const std::string name(spelling_of(n));
      const scope_entry *slot = lookup(name);
      if (slot == nullptr || slot->type_node == node_id::none)
        return nullptr;
      std::string error;
      llvm::Type *ty =
          lower_type_node(slot->type_node, _env_names, _env_types, error);
      if (ty == nullptr)
        return nullptr;
      if (auto *st = llvm::dyn_cast<llvm::StructType>(ty))
        return st;
      if (!ty->isPointerTy())
        return nullptr;
      std::string error2;
      llvm::Type *elem = lower_type_node(_cur.tree->lhs(slot->type_node),
                                         _env_names, _env_types, error2);
      return llvm::dyn_cast<llvm::StructType>(elem);
    }
    if (tag == node_tag::field_access) {
      llvm::StructType *base = static_struct_of(_cur.tree->lhs(n));
      if (base == nullptr)
        return nullptr;
      const auto layout = _struct_layouts.find(base);
      if (layout == _struct_layouts.end())
        return nullptr;
      std::uint32_t index = 0;
      std::string error;
      if (!field_index(base, spelling_of(n), index, error))
        return nullptr;
      llvm::Type *ft = base->getElementType(index);
      if (auto *st = llvm::dyn_cast<llvm::StructType>(ft))
        return st;
      return nullptr;
    }
    return nullptr;
  }

  llvm::Type *static_pointee_of(node_id n) {
    const auto tag = _cur.tree->tag(n);
    if (tag == node_tag::identifier) {
      const std::string name(spelling_of(n));
      const scope_entry *slot = lookup(name);
      if (slot == nullptr)
        return nullptr;
      if (_cur.tree->tag(slot->type_node) != node_tag::type_pointer)
        return nullptr;
      std::string error;
      return lower_type_node(_cur.tree->lhs(slot->type_node), _env_names,
                             _env_types, error);
    }
    if (tag == node_tag::field_access) {
      llvm::StructType *base = static_struct_of(_cur.tree->lhs(n));
      if (base == nullptr)
        return nullptr;
      const auto layout = _struct_layouts.find(base);
      if (layout == _struct_layouts.end())
        return nullptr;
      std::uint32_t index = 0;
      std::string error;
      if (!field_index(base, spelling_of(n), index, error))
        return nullptr;
      const node_id fnode =
          layout->second.field_type_nodes[static_cast<std::size_t>(index)];
      unit_guard guard(*this, layout->second.entry.unit);
      if (_cur.tree->tag(fnode) != node_tag::type_pointer)
        return nullptr;
      return lower_type_node(_cur.tree->lhs(fnode),
                             layout->second.generic_names,
                             layout->second.args, error);
    }
    if (tag == node_tag::add || tag == node_tag::sub) {
      if (llvm::Type *elem = static_pointee_of(_cur.tree->lhs(n)))
        return elem;
      return static_pointee_of(_cur.tree->rhs(n));
    }
    return nullptr;
  }

  // Pointer arithmetic value: returns the advanced pointer and the
  // static element type. Operands must be identifier/field pointers
  // (or nested arithmetic); anything else must be bound first.
  bool emit_ptr_arith(node_id n, llvm::IRBuilder<> &builder, std::string &error,
                      llvm::Value *&ptr, llvm::Type *&elem) {
    _err_node = n;
    llvm::Value *lhs = emit_value(_cur.tree->lhs(n), builder, error);
    if (lhs == nullptr)
      return false;
    llvm::Value *rhs = emit_value(_cur.tree->rhs(n), builder, error);
    if (rhs == nullptr)
      return false;
    const bool lhs_ptr = lhs->getType()->isPointerTy();
    const bool rhs_ptr = rhs->getType()->isPointerTy();
    llvm::Value *base = nullptr;
    llvm::Value *index = nullptr;
    node_id base_node = node_id::none;
    bool negate = false;
    if (lhs_ptr && !rhs_ptr) {
      base = lhs;
      index = rhs;
      base_node = _cur.tree->lhs(n);
      negate = _cur.tree->tag(n) != node_tag::add;
    } else if (!lhs_ptr && rhs_ptr && _cur.tree->tag(n) == node_tag::add) {
      base = rhs;
      index = lhs;
      base_node = _cur.tree->rhs(n);
    } else {
      error = "pointer arithmetic needs + or - with an integer offset";
      return false;
    }
    elem = static_pointee_of(base_node);
    if (elem == nullptr) {
      error = "cannot determine the element type here; bind the pointer first";
      return false;
    }
    if (!index->getType()->isIntegerTy()) {
      error = "pointer offset must be an integer";
      return false;
    }
    if (negate) {
      llvm::Value *zero =
          llvm::ConstantInt::get(index->getType(), 0, /*isSigned=*/true);
      index = builder.CreateSub(zero, index);
    }
    ptr = builder.CreateInBoundsGEP(elem, base, index);
    return true;
  }

  bool field_index(llvm::StructType *type, std::string_view name,
                     std::uint32_t &index, std::string &error) {
    const auto found = _struct_layouts.find(type);
    if (found == _struct_layouts.end()) {
      error = "internal error: unknown struct layout";
      return false;
    }
    for (std::size_t i = 0; i < found->second.field_names.size(); ++i) {
      if (found->second.field_names[i] == name) {
        index = static_cast<std::uint32_t>(i);
        return true;
      }
    }
    error = "unknown field '" + std::string(name) + "'";
    return false;
  }

  // Lower the pointee of a `*T` type node. The caller guarantees the
  // node is a pointer; a null return always carries an error, except when
  // the pointee lowers to a non-struct (which is a user error too).
  // Lower the element of a `*T` type node (no struct requirement).
  llvm::Type *lower_pointee(node_id type_node,
                            const std::vector<std::string> &names,
                            const std::vector<llvm::Type *> &args,
                            std::string &error) {
    _err_node = type_node;
    return lower_type_node(_cur.tree->lhs(type_node), names, args, error);
  }

  llvm::StructType *struct_behind_pointer(node_id type_node,
                                          const std::vector<std::string> &names,
                                          const std::vector<llvm::Type *> &args,
                                          std::string &error) {
    llvm::Type *elem =
        lower_type_node(_cur.tree->lhs(type_node), names, args, error);
    if (elem == nullptr)
      return nullptr;
    auto *struct_type = llvm::dyn_cast<llvm::StructType>(elem);
    if (struct_type == nullptr) {
      error = "field access on non-struct value";
      return nullptr;
    }
    return struct_type;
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
      llvm::Type *pointee = slot->slot->getAllocatedType();
      llvm::StructType *as_struct = slot->known_struct;
      if (as_struct == nullptr)
        as_struct = llvm::dyn_cast<llvm::StructType>(pointee);
      llvm::Value *ptr = slot->slot;
      // Auto-deref: a `*S` local behaves like `S` for field navigation.
      // Other pointers (e.g. `*u8`) stay untouched for indexing/arithmetic.
      if (as_struct == nullptr && pointee->isPointerTy() &&
          _cur.tree->tag(slot->type_node) == node_tag::type_pointer) {
        llvm::Type *elem = lower_pointee(slot->type_node, _env_names,
                                         _env_types, error);
        if (elem == nullptr)
          return false;
        if (auto *struct_elem = llvm::dyn_cast<llvm::StructType>(elem)) {
          as_struct = struct_elem;
          ptr = builder.CreateLoad(pointee, slot->slot);
          pointee = as_struct;
        }
      }
      out = address{ptr, pointee, as_struct};
      return true;
    }
    case node_tag::field_access: {
      address base;
      if (!emit_address(_cur.tree->lhs(n), builder, error, base))
        return false;
      auto *struct_type = base.as_struct;
      if (struct_type == nullptr) {
        error = "field access on non-struct value";
        return false;
      }
      std::uint32_t index = 0;
      if (!field_index(struct_type, spelling_of(n), index, error))
        return false;
      llvm::Value *ptr = builder.CreateStructGEP(struct_type, base.ptr, index);
      llvm::Type *field_type = struct_type->getElementType(index);
      llvm::StructType *field_struct =
          llvm::dyn_cast<llvm::StructType>(field_type);
      // Auto-deref through pointer fields using the field's declared type.
      if (field_struct == nullptr && field_type->isPointerTy()) {
        const auto layout = _struct_layouts.find(struct_type);
        if (layout != _struct_layouts.end()) {
          const node_id fnode =
              layout->second.field_type_nodes[static_cast<std::size_t>(index)];
          if (layout->second.entry.unit < _units.size()) {
            unit_guard guard(*this, layout->second.entry.unit);
            if (_cur.tree->tag(fnode) == node_tag::type_pointer) {
              llvm::Type *elem = lower_pointee(
                  fnode, layout->second.generic_names, layout->second.args,
                  error);
              if (elem == nullptr)
                return false;
              if (auto *struct_elem = llvm::dyn_cast<llvm::StructType>(elem)) {
                field_struct = struct_elem;
                ptr = builder.CreateLoad(field_type, ptr);
                field_type = field_struct;
              }
            }
          }
        }
      }
      out = address{ptr, field_type, field_struct};
      return true;
    }
    case node_tag::index: {
      const node_id base_node = _cur.tree->lhs(n);
      llvm::Value *index_value = emit_value(_cur.tree->rhs(n), builder, error);
      if (index_value == nullptr)
        return false;
      if (!index_value->getType()->isIntegerTy()) {
        error = "array index must be an integer";
        return false;
      }
      address base;
      if (!emit_address(base_node, builder, error, base))
        return false;
      if (auto *array_type = llvm::dyn_cast<llvm::ArrayType>(base.pointee)) {
        llvm::Type *elem = array_type->getElementType();
        llvm::Value *zero =
            llvm::ConstantInt::get(llvm::Type::getInt32Ty(_ctx), 0);
        llvm::Value *ptr = builder.CreateInBoundsGEP(
            array_type, base.ptr, {zero, index_value});
        out = address{ptr, elem, llvm::dyn_cast<llvm::StructType>(elem)};
        return true;
      }
      if (base.as_struct != nullptr) {
        llvm::Value *ptr =
            builder.CreateInBoundsGEP(base.as_struct, base.ptr, index_value);
        out = address{ptr, base.as_struct, base.as_struct};
        return true;
      }
      if (base.pointee->isPointerTy()) {
        llvm::Type *elem = static_pointee_of(base_node);
        if (elem == nullptr) {
          error = "cannot index here; bind the pointer first";
          return false;
        }
        llvm::Value *ptr = builder.CreateLoad(base.pointee, base.ptr);
        llvm::Value *at = builder.CreateInBoundsGEP(elem, ptr, index_value);
        out = address{at, elem, llvm::dyn_cast<llvm::StructType>(elem)};
        return true;
      }
      error = "cannot index a non-array value";
      return false;
    }
    case node_tag::deref: {
      const node_id target = _cur.tree->lhs(n);
      const auto tag = _cur.tree->tag(target);
      llvm::Value *ptr = nullptr;
      llvm::Type *elem = nullptr;
      if (tag == node_tag::identifier || tag == node_tag::field_access) {
        address base;
        if (!emit_address(target, builder, error, base))
          return false;
        ptr = builder.CreateLoad(base.pointee, base.ptr);
        elem = static_pointee_of(target);
        if (elem == nullptr) {
          error = "cannot dereference here; bind the pointer first";
          return false;
        }
      } else if (tag == node_tag::add || tag == node_tag::sub) {
        if (!emit_ptr_arith(target, builder, error, ptr, elem))
          return false;
      } else {
        error = "cannot dereference this expression";
        return false;
      }
      out = address{ptr, elem, llvm::dyn_cast<llvm::StructType>(elem)};
      return true;
    }
    default:
      error = "cannot take the address of this expression";
      return false;
    }
  }

  bool emit_if_let(node_id stmt, const ast::if_extra &extra,
                     llvm::IRBuilder<> &builder, llvm::Type *ret_ty,
                     const std::string &fn_name, std::string &error) {
    _err_node = stmt;
    llvm::Value *cond = emit_value(_cur.tree->lhs(stmt), builder, error);
    if (cond == nullptr)
      return false;
    auto *opt_type = llvm::dyn_cast<llvm::StructType>(cond->getType());
    const auto found = opt_type == nullptr
                           ? _optional_elem.end()
                           : _optional_elem.find(opt_type);
    if (opt_type == nullptr || found == _optional_elem.end()) {
      error = "if-let needs an optional condition";
      return false;
    }
    llvm::Type *elem_ty = found->second;
    llvm::Value *has = builder.CreateExtractValue(cond, 0);
    llvm::Value *payload = builder.CreateExtractValue(cond, 1);
    llvm::AllocaInst *slot =
        builder.CreateAlloca(elem_ty, nullptr, "capture");
    builder.CreateStore(payload, slot);

    llvm::Function *fn = builder.GetInsertBlock()->getParent();
    llvm::BasicBlock *then_bb =
        llvm::BasicBlock::Create(_ctx, "iflet.then", fn);
    llvm::BasicBlock *merge_bb =
        llvm::BasicBlock::Create(_ctx, "iflet.end", fn);
    const bool has_else = extra.else_block != node_id::none;
    llvm::BasicBlock *else_bb =
        has_else ? llvm::BasicBlock::Create(_ctx, "iflet.else", fn)
                 : merge_bb;
    builder.CreateCondBr(has, then_bb, else_bb);
    builder.SetInsertPoint(then_bb);
    {
      scope_frame capture_scope(*this);
      const std::string name(spelling(extra.capture));
      if (!declare(name, slot, node_id::none,
                   llvm::dyn_cast<llvm::StructType>(elem_ty), error))
        return false;
      if (!emit_block(extra.then_block, builder, ret_ty, fn_name, error))
        return false;
      if (builder.GetInsertBlock()->getTerminator() == nullptr)
        builder.CreateBr(merge_bb);
    }
    if (has_else) {
      builder.SetInsertPoint(else_bb);
      if (_cur.tree->tag(extra.else_block) == node_tag::block) {
        if (!emit_block(extra.else_block, builder, ret_ty, fn_name, error))
          return false;
      } else if (!emit_stmt(extra.else_block, builder, ret_ty, fn_name,
                             error)) {
        return false;
      }
      if (builder.GetInsertBlock()->getTerminator() == nullptr)
        builder.CreateBr(merge_bb);
    }
    builder.SetInsertPoint(merge_bb);
    return true;
  }

  llvm::Value *emit_error_value(node_id n, llvm::Type *ty,
                                   llvm::IRBuilder<> &builder,
                                   std::string &error) {
    _err_node = n;
    auto *struct_type = llvm::dyn_cast<llvm::StructType>(ty);
    const auto found = struct_type == nullptr
                           ? _error_union_elem.end()
                           : _error_union_elem.find(struct_type);
    if (struct_type == nullptr || found == _error_union_elem.end()) {
      error = "error values need an error-union type";
      return nullptr;
    }
    const std::string name(spelling(_cur.tree->main_token(n)));
    const auto code = _error_codes.find(name);
    if (code == _error_codes.end()) {
      error = "unknown error '" + name + "'";
      return nullptr;
    }
    const bool has_payload = !found->second->isVoidTy();
    llvm::Value *slot =
        builder.CreateAlloca(struct_type, nullptr, "err.lit");
    builder.CreateStore(llvm::ConstantInt::getTrue(_ctx),
                        builder.CreateStructGEP(struct_type, slot, 0));
    if (has_payload) {
      builder.CreateStore(llvm::UndefValue::get(found->second),
                          builder.CreateStructGEP(struct_type, slot, 1));
    }
    builder.CreateStore(
        llvm::ConstantInt::get(_ctx, llvm::APInt(32, code->second)),
        builder.CreateStructGEP(struct_type, slot, has_payload ? 2u : 1u));
    return builder.CreateLoad(struct_type, slot, "err.val");
  }

  bool error_union_payload(llvm::Type *ty, llvm::Type *&payload) {
    auto *struct_type = llvm::dyn_cast<llvm::StructType>(ty);
    if (struct_type == nullptr)
      return false;
    const auto found = _error_union_elem.find(struct_type);
    if (found == _error_union_elem.end())
      return false;
    payload = found->second;
    return true;
  }

  bool emit_coalesce_control(node_id rhs, llvm::IRBuilder<> &builder,
                               std::string &error) {
    const auto tag = _cur.tree->tag(rhs);
    if (tag != node_tag::return_stmt && tag != node_tag::break_stmt &&
        tag != node_tag::continue_stmt)
      return false;
    if (_cur_ret_ty == nullptr) {
      error = "cannot determine the enclosing function";
      return false;
    }
    return emit_stmt(rhs, builder, _cur_ret_ty, _cur_fn_name, error);
  }

  llvm::Value *emit_null_union(llvm::Type *ty, llvm::IRBuilder<> &builder,
                               std::string &error) {
    _err_node = node_id::none;
    llvm::Type *payload = nullptr;
    if (!error_union_payload(ty, payload)) {
      error = "internal error: not an error union";
      return nullptr;
    }
    const bool has_payload = !payload->isVoidTy();
    llvm::Value *slot =
        builder.CreateAlloca(llvm::cast<llvm::StructType>(ty), nullptr,
                             "ok.lit");
    auto *struct_type = llvm::cast<llvm::StructType>(ty);
    builder.CreateStore(llvm::ConstantInt::getFalse(_ctx),
                        builder.CreateStructGEP(struct_type, slot, 0));
    if (has_payload) {
      builder.CreateStore(llvm::UndefValue::get(payload),
                          builder.CreateStructGEP(struct_type, slot, 1));
    }
    builder.CreateStore(llvm::ConstantInt::get(_ctx, llvm::APInt(32, 0)),
                        builder.CreateStructGEP(
                            struct_type, slot, has_payload ? 2u : 1u));
    return builder.CreateLoad(struct_type, slot, "ok.val");
  }

  bool emit_deferred(llvm::IRBuilder<> &builder, bool on_error,
                     std::string &error) {
    for (auto it = _defer_stack.rbegin(); it != _defer_stack.rend(); ++it) {
      if (it->on_error && !on_error)
        continue;
      if (emit_value(it->expr, builder, error) == nullptr)
        return false;
    }
    return true;
  }

  llvm::Value *emit_try(node_id n, llvm::IRBuilder<> &builder,
                       std::string &error) {
    _err_node = n;
    llvm::Function *fn = builder.GetInsertBlock()->getParent();
    llvm::Type *ret_ty = fn->getReturnType();
    auto *ret_union = llvm::dyn_cast<llvm::StructType>(ret_ty);
    const auto ret_found = ret_union == nullptr
                               ? _error_union_elem.end()
                               : _error_union_elem.find(ret_union);
    if (ret_union == nullptr || ret_found == _error_union_elem.end()) {
      error = "cannot propagate an error from a non-error-union function";
      return nullptr;
    }
    llvm::Value *v = nullptr;
    const node_id operand = _cur.tree->lhs(n);
    if (_cur.tree->tag(operand) == node_tag::error_value) {
      v = emit_error_value(operand, ret_ty, builder, error);
      if (v == nullptr)
        return nullptr;
      if (!emit_deferred(builder, true, error))
        return nullptr;
      builder.CreateRet(v);
      if (ret_found->second->isVoidTy())
        return llvm::UndefValue::get(llvm::Type::getInt1Ty(_ctx));
      return llvm::UndefValue::get(ret_found->second);
    }
    v = emit_value(operand, builder, error);
    if (v == nullptr)
      return nullptr;
    auto *op_union = llvm::dyn_cast<llvm::StructType>(v->getType());
    const auto op_found = op_union == nullptr
                              ? _error_union_elem.end()
                              : _error_union_elem.find(op_union);
    if (op_union == nullptr || op_found == _error_union_elem.end()) {
      error = "try needs an error union";
      return nullptr;
    }
    // NOTE: the payload is extracted from the *operand* union. Converting
    // to the enclosing return type first would drop it (e.g. `!i32` into
    // `!void`); conversion happens on the error path only.
    const bool op_void = _error_union_elem[op_union]->isVoidTy();
    llvm::Value *has = builder.CreateExtractValue(v, 0);
    llvm::Function *cur = builder.GetInsertBlock()->getParent();
    llvm::BasicBlock *err_bb =
        llvm::BasicBlock::Create(_ctx, "try.err", cur);
    llvm::BasicBlock *ok_bb = llvm::BasicBlock::Create(_ctx, "try.ok", cur);
    builder.CreateCondBr(has, err_bb, ok_bb);
    builder.SetInsertPoint(err_bb);
    llvm::Value *code = builder.CreateExtractValue(
        v, static_cast<std::uint32_t>(op_void ? 1 : 2));
    llvm::Value *err_slot = builder.CreateAlloca(ret_ty, nullptr, "err.throw");
    auto *ret_struct = llvm::cast<llvm::StructType>(ret_ty);
    builder.CreateStore(llvm::ConstantInt::getTrue(_ctx),
                        builder.CreateStructGEP(ret_struct, err_slot, 0));
    {
      llvm::Type *elem = nullptr;
      if (!error_union_payload(ret_ty, elem))
        return nullptr;
      if (!elem->isVoidTy()) {
        builder.CreateStore(llvm::UndefValue::get(elem),
                            builder.CreateStructGEP(ret_struct, err_slot, 1));
      }
      builder.CreateStore(
          code, builder.CreateStructGEP(
                    ret_struct, err_slot,
                    static_cast<std::uint32_t>(elem->isVoidTy() ? 1 : 2)));
    }
    llvm::Value *ev = builder.CreateLoad(ret_struct, err_slot, "err.val");
    if (!emit_deferred(builder, true, error))
      return nullptr;
    builder.CreateRet(ev);
    builder.SetInsertPoint(ok_bb);
    if (op_void)
      return llvm::UndefValue::get(llvm::Type::getInt1Ty(_ctx));
    return builder.CreateExtractValue(v, 1);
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
      if (_cur.tree->tag(_cur.tree->lhs(init)) == node_tag::error_value) {
        std::uint32_t index = 0;
        if (!field_index(struct_type, name, index, error))
          return nullptr;
        llvm::Value *ev = emit_error_value(
            _cur.tree->lhs(init), struct_type->getElementType(index), builder,
            error);
        if (ev == nullptr)
          return nullptr;
        builder.CreateStore(
            ev, builder.CreateStructGEP(struct_type, slot, index));
        continue;
      }
      std::uint32_t index = 0;
      if (!field_index(struct_type, name, index, error))
        return nullptr;
      llvm::Type *field_ty = struct_type->getElementType(index);
      llvm::Value *value = nullptr;
      if (_cur.tree->tag(_cur.tree->lhs(init)) == node_tag::none_literal) {
        value = emit_none(_cur.tree->lhs(init), field_ty, builder, error);
      } else if (_cur.tree->tag(_cur.tree->lhs(init)) == node_tag::string_literal &&
                 is_u8_slice(field_ty)) {
        value = emit_string_slice(_cur.tree->lhs(init), field_ty, builder, error);
      } else {
        value = emit_value(_cur.tree->lhs(init), builder, error);
      }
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
    case node_tag::cast: {
      llvm::Value *v = emit_value(_cur.tree->lhs(n), builder, error);
      if (v == nullptr)
        return nullptr;
      llvm::Type *to = lower_type_node(_cur.tree->rhs(n), {}, {}, error);
      if (to == nullptr)
        return nullptr;
      if (v->getType() == to)
        return v;
      if (is_numeric_type(v->getType()) && is_numeric_type(to))
        return cast_value(v, to, error);
      if (v->getType()->isPointerTy() && to->isPointerTy())
        return builder.CreateBitCast(v, to);
      if (is_int_type(v->getType()) && to->isPointerTy())
        return builder.CreateIntToPtr(v, to);
      if (v->getType()->isPointerTy() && is_int_type(to))
        return builder.CreatePtrToInt(v, to);
      error = "cannot cast here";
      return nullptr;
    }
    case node_tag::address_of: {
      address addr;
      if (!emit_address(_cur.tree->lhs(n), builder, error, addr))
        return nullptr;
      return addr.ptr;
    }
    case node_tag::deref: {
      address addr;
      if (!emit_address(n, builder, error, addr))
        return nullptr;
      return builder.CreateLoad(addr.pointee, addr.ptr);
    }
    case node_tag::index: {
      address addr;
      if (!emit_address(n, builder, error, addr))
        return nullptr;
      return builder.CreateLoad(addr.pointee, addr.ptr);
    }
    case node_tag::try_expr:
      return emit_try(n, builder, error);
    case node_tag::error_value:
      error = "error values need an error-union context";
      return nullptr;
    case node_tag::none_literal:
      error = "cannot infer the type of 'none' here";
      return nullptr;
    case node_tag::coalesce: {
      llvm::Value *lhs = emit_value(_cur.tree->lhs(n), builder, error);
      if (lhs == nullptr)
        return nullptr;
      auto *opt_type = llvm::dyn_cast<llvm::StructType>(lhs->getType());
      const auto found = opt_type == nullptr
                             ? _optional_elem.end()
                             : _optional_elem.find(opt_type);
      if (opt_type == nullptr || found == _optional_elem.end()) {
        error = "left of ?? must be an optional";
        return nullptr;
      }
      llvm::Type *elem_ty = found->second;
      llvm::Function *fn = builder.GetInsertBlock()->getParent();
      llvm::BasicBlock *rhs_bb =
          llvm::BasicBlock::Create(_ctx, "coalesce.rhs", fn);
      llvm::BasicBlock *merge_bb =
          llvm::BasicBlock::Create(_ctx, "coalesce.end", fn);
      llvm::Value *has = builder.CreateExtractValue(lhs, 0);
      llvm::Value *payload = builder.CreateExtractValue(lhs, 1);
      payload = cast_value(payload, elem_ty, error);
      if (payload == nullptr)
        return nullptr;
      llvm::BasicBlock *lhs_bb = builder.GetInsertBlock();
      builder.CreateCondBr(has, merge_bb, rhs_bb);
      builder.SetInsertPoint(rhs_bb);
      const auto rhs_tag = _cur.tree->tag(_cur.tree->rhs(n));
      if (rhs_tag == node_tag::return_stmt ||
          rhs_tag == node_tag::break_stmt ||
          rhs_tag == node_tag::continue_stmt) {
        if (!emit_coalesce_control(_cur.tree->rhs(n), builder, error))
          return nullptr;
        builder.SetInsertPoint(merge_bb);
        return payload;
      }
      llvm::Value *rhs = emit_value(_cur.tree->rhs(n), builder, error);
      if (rhs == nullptr)
        return nullptr;
      rhs = cast_value(rhs, elem_ty, error);
      if (rhs == nullptr)
        return nullptr;
      llvm::BasicBlock *rhs_end = builder.GetInsertBlock();
      builder.CreateBr(merge_bb);
      builder.SetInsertPoint(merge_bb);
      llvm::PHINode *phi = builder.CreatePHI(elem_ty, 2);
      phi->addIncoming(payload, lhs_bb);
      phi->addIncoming(rhs, rhs_end);
      return phi;
    }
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
      const bool tag_is_add = _cur.tree->tag(n) == node_tag::add;
      const bool tag_is_sub = _cur.tree->tag(n) == node_tag::sub;
      const bool lhs_ptr = lhs->getType()->isPointerTy();
      const bool rhs_ptr = rhs->getType()->isPointerTy();
      if (lhs_ptr || rhs_ptr) {
        node_id pnode = node_id::none;
        llvm::Value *base = nullptr;
        llvm::Value *index = nullptr;
        bool negate = false;
        if (lhs_ptr && !rhs_ptr && (tag_is_add || tag_is_sub)) {
          base = lhs;
          index = rhs;
          pnode = _cur.tree->lhs(n);
          negate = tag_is_sub;
        } else if (!lhs_ptr && rhs_ptr && tag_is_add) {
          base = rhs;
          index = lhs;
          pnode = _cur.tree->rhs(n);
        } else {
          error = "pointer arithmetic needs + or - with an integer offset";
          return nullptr;
        }
        if (!index->getType()->isIntegerTy()) {
          error = "pointer offset must be an integer";
          return nullptr;
        }
        llvm::Type *elem = static_pointee_of(pnode);
        if (elem == nullptr) {
          error = "cannot determine the element type here; bind the pointer first";
          return nullptr;
        }
        if (negate) {
          llvm::Value *zero =
              llvm::ConstantInt::get(index->getType(), 0, true);
          index = builder.CreateSub(zero, index);
        }
        return builder.CreateInBoundsGEP(elem, base, index);
      }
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

  llvm::Value *emit_string_slice(node_id n, llvm::Type *slice_ty,
                                 llvm::IRBuilder<> &builder,
                                 std::string &error) {
    _err_node = n;
    auto *struct_type = llvm::dyn_cast<llvm::StructType>(slice_ty);
    if (struct_type == nullptr || !is_u8_slice(struct_type)) {
      error = "string literals need a u8 slice type";
      return nullptr;
    }
    const auto raw = spelling(_cur.tree->main_token(n));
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
        llvm::ConstantDataArray::getString(_ctx, cooked, true);
    const std::string global_name =
        "__str_" + std::to_string(_string_counter++);
    auto *global = new llvm::GlobalVariable(
        *_mod, data->getType(), true, llvm::GlobalValue::PrivateLinkage, data,
        global_name);
    global->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
    global->setAlignment(llvm::Align(1));
    llvm::Value *zero = llvm::ConstantInt::get(llvm::Type::getInt32Ty(_ctx), 0);
    llvm::Value *ptr = builder.CreateInBoundsGEP(global->getValueType(), global,
                                                 {zero, zero});
    llvm::Type *len_ty = struct_type->getElementType(1);
    llvm::Value *len =
        llvm::ConstantInt::get(len_ty, static_cast<std::uint64_t>(cooked.size()));
    llvm::Value *slot = builder.CreateAlloca(struct_type, nullptr, "str.slice");
    builder.CreateStore(ptr, builder.CreateStructGEP(struct_type, slot, 0u));
    builder.CreateStore(len, builder.CreateStructGEP(struct_type, slot, 1u));
    return builder.CreateLoad(struct_type, slot, "str.slice.val");
  }

  llvm::Value *emit_call(node_id n, llvm::IRBuilder<> &builder,
                         std::string &error) {
    const auto callee_node = _cur.tree->lhs(n);
    if (_cur.tree->tag(callee_node) == node_tag::field_access)
      return emit_method_call(n, callee_node, builder, error);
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
      llvm::Value *v = nullptr;
      if (_cur.tree->tag(a) == node_tag::none_literal) {
        v = emit_none(a, callee->getFunctionType()->getParamType(i), builder,
                      error);
        if (v == nullptr)
          return nullptr;
        args.push_back(v);
        ++i;
        continue;
      }
      if (_cur.tree->tag(a) == node_tag::error_value) {
        v = emit_error_value(a, callee->getFunctionType()->getParamType(i),
                             builder, error);
        if (v == nullptr)
          return nullptr;
        args.push_back(v);
        ++i;
        continue;
      }
      if (_cur.tree->tag(a) == node_tag::string_literal) {
        llvm::Type *pty = callee->getFunctionType()->getParamType(i);
        if (auto *pst = llvm::dyn_cast<llvm::StructType>(pty);
            pst != nullptr && is_u8_slice(pst)) {
          v = emit_string_slice(a, pty, builder, error);
          if (v == nullptr)
            return nullptr;
          args.push_back(v);
          ++i;
          continue;
        }
      }
      v = emit_value(a, builder, error);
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
