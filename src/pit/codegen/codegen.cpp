#include <pit/ast/extra.hpp>
#include <pit/ast/node_tag.hpp>
#include <pit/codegen/codegen.hpp>
#include <pit/lex/token_type.hpp>
#include <pit/sema/literal.hpp>

#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <llvm/Config/llvm-config.h>
#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Type.h>
#include <llvm/IR/Verifier.h>
#include <llvm/IR/CFG.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/Target/TargetOptions.h>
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
  // Signedness of the declared/inferred value type, recorded at the
  // declaration site (where the Pit type node and generic environment
  // are still in scope). nullopt = unknown (treated as signed).
  std::optional<bool> inferred_unsigned{};
  // Signedness of the pointee when the slot holds a pointer, likewise
  // recorded at declaration so derefs/indexing know the element type.
  std::optional<bool> pointee_unsigned{};
  // LLVM pointee type when the slot holds a pointer and the element
  // type is known at declaration (declared `*T`, or inferred from the
  // initializer). nullopt-equivalent nullptr = unknown (opaque ptr).
  llvm::Type *pointee{nullptr};
};

struct struct_entry {
  std::uint32_t unit{0};
  node_id decl{node_id::none};
};

struct struct_key {
  std::uint32_t unit{0};
  std::uint32_t decl{0};
  std::vector<llvm::Type *> args;
  // Parallel to `args`: Pit signedness and mangling label of each type
  // argument. LLVM types erase signedness (i16 and u16 are the same
  // LLVM type), so neither may be omitted from the cache key.
  std::vector<std::optional<bool>> arg_unsigneds;
  std::vector<std::string> arg_labels;

  bool operator==(const struct_key &other) const {
    return unit == other.unit && decl == other.decl && args == other.args &&
           arg_unsigneds == other.arg_unsigneds &&
           arg_labels == other.arg_labels;
  }
};

struct struct_key_hash {
  std::size_t operator()(const struct_key &key) const noexcept {
    std::size_t h = std::hash<std::uint32_t>{}(key.unit * 31u + key.decl);
    for (llvm::Type *arg : key.args)
      h = h * 31u + std::hash<const void *>{}(arg);
    for (const auto &u : key.arg_unsigneds)
      h = h * 31u +
          std::hash<std::uint32_t>{}(u.has_value() ? (*u ? 1u : 0u) : 2u);
    for (const std::string &label : key.arg_labels)
      h = h * 31u + std::hash<std::string>{}(label);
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
  std::vector<std::optional<bool>> env_unsigneds;
};

struct generic_fn_entry {
  std::uint32_t unit{0};
  node_id decl{node_id::none};
  std::vector<std::string> generic_names;
};

struct generic_job {
  llvm::Function *fn{nullptr};
  std::uint32_t unit{0};
  node_id decl{node_id::none};
  std::vector<std::string> env_names;
  std::vector<llvm::Type *> env_types;
  std::vector<std::optional<bool>> env_unsigneds;
};

struct loop_info {
  llvm::BasicBlock *cond;
  llvm::BasicBlock *step;
  llvm::BasicBlock *exit;
  // Index of the loop body's defer frame: break/continue drain all
  // frames from here up before branching.
  std::size_t defer_depth{0};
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
        if (tag == node_tag::type_alias) {
          const std::string name(spelling_of(root));
          if (name.empty()) {
            error = "type alias is missing a name";
            return false;
          }
          if (_aliases.contains(name)) {
            error = "duplicate type alias '" + name + "'";
            return false;
          }
          _aliases[name] = type_alias_entry{_err_unit, root};
          continue;
        }
        if (tag == node_tag::const_decl || tag == node_tag::static_decl) {
          if (!declare_global(root, error))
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
            tag == node_tag::error_decl || tag == node_tag::type_alias ||
            tag == node_tag::const_decl || tag == node_tag::static_decl ||
            tag == node_tag::import)
          continue;
        if (tag != node_tag::fn_decl && tag != node_tag::extern_fn) {
          error = "only functions, structs, impls, errors, aliases, const/static, and imports are supported at top level";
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
    // Pass 2: emit bodies (non-generic only; generics instantiate lazily).
    ui = 0;
    for (const auto &unit : units) {
      set_unit(unit, ui++);
      for (node_id root : _cur.tree->items()) {
        _err_node = root;
        if (_cur.tree->tag(root) == node_tag::fn_decl) {
          const std::string fname(spelling_of(root));
          if (_generic_fns.contains(fname))
            continue;
          if (!emit_body(root, error))
            return false;
        }
      }
    }
    // Pass 3: emit lazily-declared method bodies. The queue can grow
    // while emitting (mutual recursion), so index instead of iterating.
    for (std::size_t i = 0; i < _method_queue.size(); ++i) {
      const method_job job = _method_queue[i];
      _err_unit = job.impl_unit;
      _err_node = job.method;
      if (!emit_method_body(job, error))
        return false;
    }
    // Pass 4: emit lazily-instantiated generic functions.
    for (std::size_t i = 0; i < _generic_queue.size(); ++i) {
      const generic_job job = _generic_queue[i];
      _err_unit = job.unit;
      _err_node = job.decl;
      if (!emit_generic_body(job, error))
        return false;
    }
    return true;
  }

private:
  llvm::LLVMContext &_ctx;
  llvm::Module *_mod;
  unit_view _cur;
  std::unordered_map<std::string, llvm::Function *> _functions;
  std::unordered_set<std::string> _error_returning_fns;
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
    // Parallel to `args`: signedness of each generic type argument.
    std::vector<std::optional<bool>> arg_unsigneds;
  };
  std::unordered_map<llvm::StructType *, struct_layout> _struct_layouts;
  std::unordered_map<llvm::StructType *, llvm::Type *> _optional_elem;
  std::unordered_map<llvm::Type *, llvm::StructType *> _optional_types;
  std::unordered_map<std::string, std::uint32_t> _error_codes;
  std::unordered_map<llvm::StructType *, llvm::Type *> _error_union_elem;
  std::unordered_map<llvm::Type *, llvm::StructType *> _error_union_types;
  std::vector<std::string> _env_names;
  std::vector<llvm::Type *> _env_types;
  // Parallel to _env_names: signedness of each generic type argument
  // when known from the call-site type node (nullopt = unknown).
  std::vector<std::optional<bool>> _env_unsigneds;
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
  std::unordered_map<std::string, std::uint64_t> _const_ints;
  struct const_type_info {
    std::uint32_t unit{0};
    node_id type_node{node_id::none};
  };
  std::unordered_map<std::string, const_type_info> _const_types;
  struct fn_decl_info {
    std::uint32_t unit{0};
    node_id decl{node_id::none};
  };
  // Free-function declarations by name (for return-type signedness).
  std::unordered_map<std::string, fn_decl_info> _fn_decl_nodes;
  // Per-parameter signedness by LLVM function (nullopt = unknown).
  std::unordered_map<llvm::Function *, std::vector<std::optional<bool>>>
      _param_unsigned;
  std::unordered_map<std::string, llvm::GlobalVariable *> _globals;
  struct global_type_info {
    std::uint32_t unit{0};
    node_id type_node{node_id::none};
  };
  std::unordered_map<std::string, global_type_info> _global_types;
  struct type_alias_entry {
    std::uint32_t unit{0};
    node_id node{node_id::none};
  };
  std::unordered_map<std::string, type_alias_entry> _aliases;
  std::vector<std::string> _alias_stack;
  std::vector<method_job> _method_queue;
  std::unordered_map<std::string, generic_fn_entry> _generic_fns;
  std::unordered_map<std::string, llvm::Function *> _generic_instances;
  std::vector<generic_job> _generic_queue;

  struct env_guard {
    generator &gen;
    std::vector<std::string> saved_names;
    std::vector<llvm::Type *> saved_types;
    std::vector<std::optional<bool>> saved_unsigneds;

    env_guard(generator &g, std::vector<std::string> names,
              std::vector<llvm::Type *> types,
              std::vector<std::optional<bool>> unsigneds = {})
        : gen(g), saved_names(std::move(gen._env_names)),
          saved_types(std::move(gen._env_types)),
          saved_unsigneds(std::move(gen._env_unsigneds)) {
      gen._env_names = std::move(names);
      gen._env_types = std::move(types);
      gen._env_unsigneds = std::move(unsigneds);
      gen._env_unsigneds.resize(gen._env_names.size());
    }
    ~env_guard() {
      gen._env_names = std::move(saved_names);
      gen._env_types = std::move(saved_types);
      gen._env_unsigneds = std::move(saved_unsigneds);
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
               std::string &error,
               std::optional<bool> inferred_unsigned = std::nullopt,
               std::optional<bool> pointee_unsigned = std::nullopt,
               llvm::Type *pointee = nullptr) {
    auto &top = _scopes.back();
    if (name.empty() || top.contains(name)) {
      error = "invalid or duplicate local '" + name + "'";
      return false;
    }
    if (!pointee_unsigned.has_value() && type_node != node_id::none &&
        _cur.tree->tag(type_node) == node_tag::type_pointer) {
      pointee_unsigned = type_node_unsigned(_cur.tree->lhs(type_node));
    }
    // Record the pointee type at declaration: from a declared `*T`
    // type node, or supplied by the caller for inferred bindings
    // (e.g. `let p = malloc(4)` infers `*u8` from malloc's return).
    if (pointee == nullptr && type_node != node_id::none &&
        _cur.tree->tag(type_node) == node_tag::type_pointer) {
      std::string dummy;
      pointee = lower_type_node(_cur.tree->lhs(type_node), _env_names,
                                _env_types, dummy);
    }
    top[name] = scope_entry{slot, type_node, known_struct, inferred_unsigned,
                            pointee_unsigned, pointee};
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
  // Per-block defer frames (Task 14): index 0 is the outermost
  // (function body) frame; emit_block pushes/pops a frame per block.
  // Frames drain at block exit (plain defers), break/continue (down
  // to the loop body frame), function return (all frames), and error
  // propagation (all frames, errdefers included). Deferred
  // expressions read locals at drain time.
  std::vector<std::vector<deferred_action>> _defer_frames;

  bool has_deferred() const {
    for (const auto &frame : _defer_frames)
      if (!frame.empty())
        return true;
    return false;
  }
  std::vector<loop_info> _loops;
  llvm::Type *_cur_ret_ty{nullptr};
  // Signedness of the enclosing function's return type (if known).
  std::optional<bool> _cur_ret_unsigned{};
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

  // Integer literals parse through pit::sema::parse_unsigned_literal,
  // the one shared parser (decimal/0x, '_' separators, uint64 range);
  // signedness/range validation happens at each use site against the
  // target Pit type.

  bool declare_global(node_id root, std::string &error) {
    _err_node = root;
    const std::string name(spelling_of(root));
    if (name.empty()) {
      error = "global is missing a name";
      return false;
    }
    const bool is_const = _cur.tree->tag(root) == node_tag::const_decl;
    llvm::Type *ty = nullptr;
    if (_cur.tree->lhs(root) != node_id::none) {
      ty = lower_type_node(_cur.tree->lhs(root), {}, {}, error);
      if (ty == nullptr || ty->isVoidTy()) {
        error = "unsupported type for global '" + name + "'";
        return false;
      }
    }
    const node_id init = _cur.tree->rhs(root);
    std::optional<std::uint64_t> int_value;
    if (init != node_id::none) {
      node_id int_src = init;
      // `0 as T*` is a null pointer for globals.
      if (_cur.tree->tag(init) == node_tag::cast &&
          _cur.tree->lhs(init) != node_id::none &&
          _cur.tree->tag(_cur.tree->lhs(init)) == node_tag::int_literal)
        int_src = _cur.tree->lhs(init);
      if (_cur.tree->tag(int_src) != node_tag::int_literal) {
        error = "global initializer must be an integer literal for '" + name +
                "'";
        return false;
      }
      int_value = pit::sema::parse_unsigned_literal(spelling_of(int_src));
      if (!int_value.has_value()) {
        error = "bad integer literal for '" + name + "'";
        return false;
      }
      if (ty == nullptr)
        ty = llvm::Type::getInt32Ty(_ctx);
    }
    if (ty == nullptr) {
      error = "global '" + name + "' needs a type";
      return false;
    }
    // Validate the initializer against the declared type: only
    // integer (range-checked by signedness) and null-pointer globals
    // are supported; anything else is a clean user error instead of
    // invalid IR or a silent truncation.
    if (int_value.has_value()) {
      if (ty->isPointerTy()) {
        if (*int_value != 0) {
          error = "pointer global initializer must be 0 for '" + name + "'";
          return false;
        }
      } else if (ty->isIntegerTy()) {
        const std::optional<bool> declared_unsigned =
            _cur.tree->lhs(root) != node_id::none
                ? type_node_unsigned(_cur.tree->lhs(root))
                : std::nullopt;
        const unsigned width = ty->getIntegerBitWidth();
        bool fits = true;
        if (declared_unsigned.value_or(false)) {
          fits = width >= 64 || *int_value < (1ULL << width);
        } else {
          fits = width > 64 ||
                 (width == 64
                      ? *int_value <=
                            static_cast<std::uint64_t>(INT64_MAX)
                      : *int_value < (1ULL << (width - 1)));
        }
        if (!fits) {
          error = "integer literal out of range for global '" + name + "'";
          return false;
        }
      } else {
        error = "unsupported initializer for global '" + name +
                "': only integer and pointer globals are supported";
        return false;
      }
    }
    if (is_const) {
      if (!int_value.has_value()) {
        error = "const '" + name + "' needs an integer value";
        return false;
      }
      if (_const_ints.contains(name)) {
        error = "duplicate definition of '" + name + "'";
        return false;
      }
      _const_ints[name] = *int_value;
      if (_cur.tree->lhs(root) != node_id::none)
        _const_types[name] =
            const_type_info{_err_unit, _cur.tree->lhs(root)};
      return true;
    }
    llvm::Constant *initial = nullptr;
    if (ty->isPointerTy()) {
      initial = llvm::ConstantPointerNull::get(
          llvm::cast<llvm::PointerType>(ty));
    } else {
      initial = llvm::ConstantInt::get(
          ty, static_cast<std::uint64_t>(int_value.value_or(0)),
          /*isSigned=*/true);
    }
    auto *global = new llvm::GlobalVariable(
        *_mod, ty, /*isConstant=*/false, llvm::GlobalValue::InternalLinkage,
        initial, "pit.global." + name);
    global->setAlignment(_mod->getDataLayout().getABITypeAlign(ty));
    if (_globals.contains(name)) {
      error = "duplicate definition of '" + name + "'";
      return false;
    }
    _globals[name] = global;
    if (_cur.tree->lhs(root) != node_id::none)
      _global_types[name] = global_type_info{_err_unit, _cur.tree->lhs(root)};
    return true;
  }

  // Signedness carrier choice (Task 12): widened builtin table keyed by
  // Pit builtin type name. LLVM types erase signedness (i32 and u32 are
  // the same LLVM type), so every signedness decision is derived from
  // the Pit type *name/node* through this table plus the node helpers
  // below (type_node_unsigned / node_unsigned), never from LLVM types.
  struct builtin_info {
    llvm::Type *ty{nullptr};
    bool is_unsigned{false};
  };

  builtin_info builtin_type_info(std::string_view name) {
    if (name == "void")
      return {llvm::Type::getVoidTy(_ctx), false};
    if (name == "i8")
      return {llvm::Type::getInt8Ty(_ctx), false};
    if (name == "u8")
      return {llvm::Type::getInt8Ty(_ctx), true};
    if (name == "i16")
      return {llvm::Type::getInt16Ty(_ctx), false};
    if (name == "u16")
      return {llvm::Type::getInt16Ty(_ctx), true};
    if (name == "i32")
      return {llvm::Type::getInt32Ty(_ctx), false};
    if (name == "u32")
      return {llvm::Type::getInt32Ty(_ctx), true};
    if (name == "i64")
      return {llvm::Type::getInt64Ty(_ctx), false};
    if (name == "u64")
      return {llvm::Type::getInt64Ty(_ctx), true};
    if (name == "i128")
      return {llvm::Type::getInt128Ty(_ctx), false};
    if (name == "u128")
      return {llvm::Type::getInt128Ty(_ctx), true};
    if (name == "isize" || name == "usize") {
      // Pointer-sized: 64 bits natively, 32 bits on wasm32.
      const bool is64 =
          !llvm::Triple(_mod->getTargetTriple()).isArch32Bit();
      llvm::Type *ty = is64 ? llvm::Type::getInt64Ty(_ctx)
                            : llvm::Type::getInt32Ty(_ctx);
      return {ty, name == "usize"};
    }
    if (name == "f32")
      return {llvm::Type::getFloatTy(_ctx), false};
    if (name == "f64")
      return {llvm::Type::getDoubleTy(_ctx), false};
    if (name == "bool")
      return {llvm::Type::getInt1Ty(_ctx), false};
    if (name == "error")
      return {llvm::Type::getInt32Ty(_ctx), false};
    return {nullptr, false};
  }

  llvm::Type *builtin_type(std::string_view name) {
    return builtin_type_info(name).ty;
  }

  // Signedness of a Pit type node in the current unit/environment:
  // true = unsigned, false = signed, nullopt = not determinable here
  // (structs, pointers, unresolved generic parameters). Callers treat
  // nullopt as signed, matching the pre-Task-12 behavior.
  std::optional<bool> type_node_unsigned(node_id n) {
    if (n == node_id::none)
      return std::nullopt;
    switch (_cur.tree->tag(n)) {
    case node_tag::type_name: {
      const std::string name(spelling_of(n));
      for (std::size_t i = 0; i < _env_names.size(); ++i) {
        if (_env_names[i] == name)
          return i < _env_unsigneds.size() ? _env_unsigneds[i] : std::nullopt;
      }
      if (const builtin_info info = builtin_type_info(name);
          info.ty != nullptr)
        return info.is_unsigned;
      const auto alias = _aliases.find(name);
      if (alias == _aliases.end())
        return std::nullopt;
      for (const auto &frame : _alias_stack) {
        if (frame == name)
          return std::nullopt;
      }
      _alias_stack.push_back(name);
      unit_guard guard(*this, alias->second.unit);
      std::optional<bool> resolved =
          type_node_unsigned(_cur.tree->lhs(alias->second.node));
      _alias_stack.pop_back();
      return resolved;
    }
    case node_tag::type_optional:
    case node_tag::type_error_union:
      return type_node_unsigned(_cur.tree->lhs(n));
    default:
      return std::nullopt;
    }
  }

  // Field-type signedness for a struct layout slot, resolving generic
  // parameters against the instantiation's argument signedness.
  std::optional<bool> field_type_unsigned(llvm::StructType *type,
                                          std::size_t index) {
    const auto found = _struct_layouts.find(type);
    if (found == _struct_layouts.end() ||
        index >= found->second.field_type_nodes.size())
      return std::nullopt;
    const struct_layout layout = found->second;
    unit_guard guard(*this, layout.entry.unit);
    std::vector<std::string> saved_names = _env_names;
    std::vector<llvm::Type *> saved_types = _env_types;
    std::vector<std::optional<bool>> saved_unsigneds = _env_unsigneds;
    _env_names = layout.generic_names;
    _env_types = layout.args;
    _env_unsigneds = layout.arg_unsigneds;
    _env_unsigneds.resize(_env_names.size());
    std::optional<bool> result =
        type_node_unsigned(layout.field_type_nodes[index]);
    _env_names = std::move(saved_names);
    _env_types = std::move(saved_types);
    _env_unsigneds = std::move(saved_unsigneds);
    return result;
  }

  llvm::Type *field_type_llvm(llvm::StructType *type, std::size_t index) {
    return type->getElementType(static_cast<std::uint32_t>(index));
  }

  std::optional<bool> global_type_unsigned(const std::string &name) {
    const auto found = _global_types.find(name);
    if (found == _global_types.end() ||
        found->second.type_node == node_id::none)
      return std::nullopt;
    unit_guard guard(*this, found->second.unit);
    return type_node_unsigned(found->second.type_node);
  }

  // Terminator presence, portable across the supported LLVM range:
  // LLVM 23 has hasTerminator() (and getTerminator() asserts when
  // absent); LLVM 22 only has the assert-free getTerminator().
  static bool block_has_terminator(llvm::BasicBlock *block) {
#if LLVM_VERSION_MAJOR >= 23
    return block->hasTerminator();
#else
    return block->getTerminator() != nullptr;
#endif
  }

  // Struct type of a method-call receiver: an explicit type
  // (`Type.m()` / `V<T>.m()`), a value expression of struct type, or a
  // pointer to one. Mirrors emit_method_call's resolution without
  // emitting; nullptr when not statically determinable.
  llvm::StructType *receiver_struct_of(node_id recv) {
    if (recv == node_id::none)
      return nullptr;
    const auto tag = _cur.tree->tag(recv);
    if (tag == node_tag::type_name || tag == node_tag::type_generic) {
      std::string error;
      llvm::Type *ty = lower_type_node(recv, {}, {}, error);
      return ty != nullptr ? llvm::dyn_cast<llvm::StructType>(ty) : nullptr;
    }
    if (llvm::StructType *st = static_struct_of(recv))
      return st;
    if (tag == node_tag::identifier) {
      // Bare `Name.m()` static call: a struct name with no local slot.
      const std::string name(spelling_of(recv));
      if (lookup(name) == nullptr) {
        const auto found_struct = _structs.find(name);
        if (found_struct != _structs.end() &&
            generic_count_of(found_struct->second) == 0) {
          std::string error;
          return instantiate_struct(found_struct->second, {}, error);
        }
      }
    }
    llvm::Type *vt = static_value_type(recv);
    if (vt == nullptr)
      return nullptr;
    if (auto *st = llvm::dyn_cast<llvm::StructType>(vt))
      return st;
    if (vt->isPointerTy())
      return llvm::dyn_cast<llvm::StructType>(static_pointee_of(recv));
    return nullptr;
  }

  struct method_return_info {
    node_id return_type{node_id::none};
    std::uint32_t unit{0};
    struct_layout layout;
  };

  // Return-type node of method `name` on struct `base`, with a copy of
  // the receiver's layout (for generic env resolution). The returned
  // type node belongs to `unit`'s tree; callers guard before reading it.
  std::optional<method_return_info>
  method_return_info_for(llvm::StructType *base, std::string_view name) {
    const auto found_layout = _struct_layouts.find(base);
    if (found_layout == _struct_layouts.end())
      return std::nullopt;
    const struct_layout layout = found_layout->second;
    const std::string struct_name = struct_name_of(layout.entry);
    const auto impls = _impls.find(struct_name);
    if (impls == _impls.end())
      return std::nullopt;
    for (const impl_entry &impl : impls->second) {
      unit_guard guard(*this, impl.unit);
      const ast::tree *tree = _cur.tree;
      const auto extra =
          tree->extra<ast::impl_extra>(tree->lhs_extra(impl.decl));
      for (node_id m : tree->range<node_id>(extra.methods)) {
        if (tree->tag(m) != node_tag::fn_decl ||
            spelling(tree->main_token(m)) != name)
          continue;
        const auto fe = tree->extra<ast::fn_extra>(tree->lhs_extra(m));
        if (!tree->range<node_id>(fe.generic_params).empty())
          continue; // generic methods arrive via generic_call nodes
        return method_return_info{fe.return_type, impl.unit, layout};
      }
    }
    return std::nullopt;
  }

  // Signedness of a method/static call's return type.
  std::optional<bool> method_return_unsigned(llvm::StructType *base,
                                             std::string_view name) {
    auto info = method_return_info_for(base, name);
    if (!info || info->return_type == node_id::none)
      return std::nullopt;
    unit_guard guard(*this, info->unit);
    std::vector<std::string> saved_names = _env_names;
    std::vector<llvm::Type *> saved_types = _env_types;
    std::vector<std::optional<bool>> saved_unsigneds = _env_unsigneds;
    _env_names = info->layout.generic_names;
    _env_types = info->layout.args;
    _env_unsigneds = info->layout.arg_unsigneds;
    _env_unsigneds.resize(_env_names.size());
    std::optional<bool> result = type_node_unsigned(info->return_type);
    _env_names = std::move(saved_names);
    _env_types = std::move(saved_types);
    _env_unsigneds = std::move(saved_unsigneds);
    return result;
  }

  // Signedness of the pointee of a pointer-typed expression node.
  std::optional<bool> pointee_unsigned_of(node_id n) {
    if (n == node_id::none)
      return std::nullopt;
    switch (_cur.tree->tag(n)) {
    case node_tag::identifier: {
      const std::string name(spelling_of(n));
      if (const scope_entry *slot = lookup(name)) {
        if (slot->type_node != node_id::none &&
            _cur.tree->tag(slot->type_node) == node_tag::type_pointer)
          return type_node_unsigned(_cur.tree->lhs(slot->type_node));
        return slot->pointee_unsigned;
      }
      const auto found = _global_types.find(name);
      if (found == _global_types.end() ||
          found->second.type_node == node_id::none ||
          found->second.unit >= _units.size())
        return std::nullopt;
      unit_guard guard(*this, found->second.unit);
      const node_id tn = found->second.type_node;
      if (_cur.tree->tag(tn) != node_tag::type_pointer)
        return std::nullopt;
      return type_node_unsigned(_cur.tree->lhs(tn));
    }
    case node_tag::field_access: {
      llvm::StructType *base = static_struct_of(_cur.tree->lhs(n));
      if (base == nullptr)
        return std::nullopt;
      std::uint32_t index = 0;
      std::string error;
      if (!field_index(base, spelling_of(n), index, error))
        return std::nullopt;
      const auto layout = _struct_layouts.find(base);
      if (layout == _struct_layouts.end() ||
          index >= layout->second.field_type_nodes.size())
        return std::nullopt;
      const struct_layout saved = layout->second;
      {
        unit_guard guard(*this, saved.entry.unit);
        const node_id fnode = saved.field_type_nodes[index];
        if (_cur.tree->tag(fnode) != node_tag::type_pointer)
          return std::nullopt;
        std::vector<std::string> saved_names = _env_names;
        std::vector<llvm::Type *> saved_types = _env_types;
        std::vector<std::optional<bool>> saved_unsigneds = _env_unsigneds;
        _env_names = saved.generic_names;
        _env_types = saved.args;
        _env_unsigneds = saved.arg_unsigneds;
        _env_unsigneds.resize(_env_names.size());
        std::optional<bool> result =
            type_node_unsigned(_cur.tree->lhs(fnode));
        _env_names = std::move(saved_names);
        _env_types = std::move(saved_types);
        _env_unsigneds = std::move(saved_unsigneds);
        return result;
      }
    }
    case node_tag::cast: {
      const node_id tn = _cur.tree->rhs(n);
      if (tn == node_id::none ||
          _cur.tree->tag(tn) != node_tag::type_pointer)
        return std::nullopt;
      return type_node_unsigned(_cur.tree->lhs(tn));
    }
    case node_tag::add:
    case node_tag::sub: {
      if (auto lhs = pointee_unsigned_of(_cur.tree->lhs(n)))
        return lhs;
      return pointee_unsigned_of(_cur.tree->rhs(n));
    }
    case node_tag::address_of:
      return node_unsigned(_cur.tree->lhs(n));
    case node_tag::call: {
      const node_id callee = _cur.tree->lhs(n);
      if (_cur.tree->tag(callee) == node_tag::field_access) {
        llvm::StructType *base = receiver_struct_of(_cur.tree->lhs(callee));
        if (base == nullptr)
          return std::nullopt;
        auto info = method_return_info_for(base, spelling_of(callee));
        if (!info || info->return_type == node_id::none)
          return std::nullopt;
        unit_guard guard(*this, info->unit);
        if (_cur.tree->tag(info->return_type) != node_tag::type_pointer)
          return std::nullopt;
        return type_node_unsigned(_cur.tree->lhs(info->return_type));
      }
      if (_cur.tree->tag(callee) != node_tag::identifier)
        return std::nullopt;
      const std::string name(spelling_of(callee));
      const auto found = _fn_decl_nodes.find(name);
      if (found == _fn_decl_nodes.end())
        return std::nullopt;
      unit_guard guard(*this, found->second.unit);
      const auto fe =
          _cur.tree->extra<ast::fn_extra>(_cur.tree->lhs_extra(found->second.decl));
      const node_id ret = fe.return_type;
      if (ret == node_id::none ||
          _cur.tree->tag(ret) != node_tag::type_pointer)
        return std::nullopt;
      return type_node_unsigned(_cur.tree->lhs(ret));
    }
    default:
      return std::nullopt;
    }
  }

  // Signedness of an array/pointer element expression's element type.
  std::optional<bool> elem_unsigned_of(node_id n) {
    if (n == node_id::none)
      return std::nullopt;
    switch (_cur.tree->tag(n)) {
    case node_tag::identifier: {
      const std::string name(spelling_of(n));
      if (const scope_entry *slot = lookup(name)) {
        if (slot->type_node == node_id::none)
          return std::nullopt;
        const node_id tn = slot->type_node;
        if (_cur.tree->tag(tn) == node_tag::type_array)
          return type_node_unsigned(_cur.tree->lhs(tn));
        if (_cur.tree->tag(tn) == node_tag::type_pointer)
          return pointee_unsigned_of(n);
        return std::nullopt;
      }
      const auto found = _global_types.find(name);
      if (found == _global_types.end() ||
          found->second.type_node == node_id::none ||
          found->second.unit >= _units.size())
        return std::nullopt;
      unit_guard guard(*this, found->second.unit);
      const node_id tn = found->second.type_node;
      if (_cur.tree->tag(tn) == node_tag::type_array)
        return type_node_unsigned(_cur.tree->lhs(tn));
      if (_cur.tree->tag(tn) == node_tag::type_pointer)
        return type_node_unsigned(_cur.tree->lhs(tn));
      return std::nullopt;
    }
    case node_tag::field_access: {
      llvm::StructType *base = static_struct_of(_cur.tree->lhs(n));
      if (base == nullptr)
        return std::nullopt;
      std::uint32_t index = 0;
      std::string error;
      if (!field_index(base, spelling_of(n), index, error))
        return std::nullopt;
      llvm::Type *ft = field_type_llvm(base, index);
      if (ft->isPointerTy())
        return pointee_unsigned_of(n);
      return field_type_unsigned(base, index);
    }
    case node_tag::cast: {
      const node_id tn = _cur.tree->rhs(n);
      if (tn == node_id::none)
        return std::nullopt;
      if (_cur.tree->tag(tn) == node_tag::type_pointer ||
          _cur.tree->tag(tn) == node_tag::type_array)
        return type_node_unsigned(_cur.tree->lhs(tn));
      return std::nullopt;
    }
    case node_tag::deref:
      return pointee_unsigned_of(_cur.tree->lhs(n));
    default:
      if (_cur.tree->tag(n) == node_tag::index)
        return elem_unsigned_of(_cur.tree->lhs(n));
      return std::nullopt;
    }
  }

  // Integer bit width of an expression node when statically known.
  std::optional<std::uint32_t> static_int_width(node_id n) {
    if (n == node_id::none)
      return std::nullopt;
    switch (_cur.tree->tag(n)) {
    case node_tag::identifier: {
      const std::string name(spelling_of(n));
      if (const scope_entry *slot = lookup(name)) {
        llvm::Type *ty = slot->slot->getAllocatedType();
        if (ty->isIntegerTy())
          return ty->getIntegerBitWidth();
        return std::nullopt;
      }
      if (_const_ints.contains(name))
        return 64;
      const auto glob = _globals.find(name);
      if (glob != _globals.end() &&
          glob->second->getValueType()->isIntegerTy())
        return glob->second->getValueType()->getIntegerBitWidth();
      return std::nullopt;
    }
    case node_tag::int_literal: {
      const auto parsed =
          pit::sema::parse_unsigned_literal(spelling_of(n));
      if (!parsed.has_value())
        return std::nullopt;
      return *parsed <= 2147483647ULL ? 32u : 64u;
    }
    case node_tag::char_literal:
      return 8;
    case node_tag::bool_literal:
      return 1;
    case node_tag::cast: {
      const node_id tn = _cur.tree->rhs(n);
      if (tn != node_id::none &&
          _cur.tree->tag(tn) == node_tag::type_name) {
        if (llvm::Type *ty = builtin_type(spelling_of(tn)))
          if (ty->isIntegerTy())
            return ty->getIntegerBitWidth();
      }
      return std::nullopt;
    }
    case node_tag::field_access: {
      if (llvm::Type *ty = static_llvm_type(n))
        if (ty->isIntegerTy())
          return ty->getIntegerBitWidth();
      return std::nullopt;
    }
    case node_tag::add:
    case node_tag::sub:
    case node_tag::mul:
    case node_tag::div:
    case node_tag::rem: {
      auto lw = static_int_width(_cur.tree->lhs(n));
      auto rw = static_int_width(_cur.tree->rhs(n));
      if (lw && rw)
        return std::max(*lw, *rw);
      return lw ? lw : rw;
    }
    case node_tag::neg:
      return static_int_width(_cur.tree->lhs(n));
    case node_tag::size_of: {
      llvm::Type *ty = builtin_type("usize");
      return ty != nullptr ? std::optional<std::uint32_t>(
                                  ty->getIntegerBitWidth())
                           : std::nullopt;
    }
    case node_tag::call: {
      const node_id callee = _cur.tree->lhs(n);
      if (_cur.tree->tag(callee) != node_tag::identifier)
        return std::nullopt;
      if (llvm::Function *fn = _mod->getFunction(spelling_of(callee))) {
        llvm::Type *rt = fn->getReturnType();
        if (rt->isIntegerTy())
          return rt->getIntegerBitWidth();
      }
      return std::nullopt;
    }
    default:
      if (llvm::Type *ty = static_llvm_type(n))
        if (ty->isIntegerTy())
          return ty->getIntegerBitWidth();
      return std::nullopt;
    }
  }

  // Signedness of an expression's value type when determinable from
  // its Pit type node(s). true = unsigned; nullopt = unknown (signed).
  // Method-call results are not tracked (nullopt): resolving them
  // would require declaring the method during a pure query.
  std::optional<bool> node_unsigned(node_id n) {
    if (n == node_id::none)
      return std::nullopt;
    switch (_cur.tree->tag(n)) {
    case node_tag::identifier: {
      const std::string name(spelling_of(n));
      if (const scope_entry *slot = lookup(name)) {
        if (slot->type_node != node_id::none)
          if (auto u = type_node_unsigned(slot->type_node))
            return u;
        return slot->inferred_unsigned;
      }
      if (const auto git = _global_types.find(name);
          git != _global_types.end() && git->second.type_node != node_id::none &&
          git->second.unit < _units.size()) {
        unit_guard guard(*this, git->second.unit);
        return type_node_unsigned(git->second.type_node);
      }
      const auto cit = _const_types.find(name);
      if (cit != _const_types.end() && cit->second.type_node != node_id::none &&
          cit->second.unit < _units.size()) {
        unit_guard guard(*this, cit->second.unit);
        return type_node_unsigned(cit->second.type_node);
      }
      return std::nullopt;
    }
    case node_tag::field_access: {
      llvm::StructType *base = static_struct_of(_cur.tree->lhs(n));
      if (base == nullptr)
        return std::nullopt;
      std::uint32_t index = 0;
      std::string error;
      if (!field_index(base, spelling_of(n), index, error))
        return std::nullopt;
      return field_type_unsigned(base, index);
    }
    case node_tag::cast:
      return type_node_unsigned(_cur.tree->rhs(n));
    case node_tag::deref:
      return pointee_unsigned_of(_cur.tree->lhs(n));
    case node_tag::index:
      return elem_unsigned_of(_cur.tree->lhs(n));
    case node_tag::int_literal:
      return false;
    case node_tag::char_literal:
      return true;
    case node_tag::bool_literal:
      return false;
    case node_tag::neg:
      return node_unsigned(_cur.tree->lhs(n));
    case node_tag::size_of:
      return true;
    case node_tag::add:
    case node_tag::sub:
    case node_tag::mul:
    case node_tag::div:
    case node_tag::rem: {
      auto lu = node_unsigned(_cur.tree->lhs(n));
      auto ru = node_unsigned(_cur.tree->rhs(n));
      auto lw = static_int_width(_cur.tree->lhs(n));
      auto rw = static_int_width(_cur.tree->rhs(n));
      if (lu && ru && lw && rw) {
        if (*lw > *rw)
          return lu;
        if (*rw > *lw)
          return ru;
        return *lu || *ru;
      }
      if (lu && ru)
        return *lu || *ru;
      return lu ? lu : ru;
    }
    case node_tag::call: {
      const node_id callee = _cur.tree->lhs(n);
      if (_cur.tree->tag(callee) == node_tag::field_access) {
        // Method/static call: signedness of the resolved method's
        // return type (method_return_unsigned unwraps ?T/!T payloads).
        llvm::StructType *base = receiver_struct_of(_cur.tree->lhs(callee));
        if (base == nullptr)
          return std::nullopt;
        return method_return_unsigned(base, spelling_of(callee));
      }
      if (_cur.tree->tag(callee) != node_tag::identifier)
        return std::nullopt;
      const std::string name(spelling_of(callee));
      const auto found = _fn_decl_nodes.find(name);
      if (found == _fn_decl_nodes.end())
        return std::nullopt;
      unit_guard guard(*this, found->second.unit);
      const auto fe =
          _cur.tree->extra<ast::fn_extra>(_cur.tree->lhs_extra(found->second.decl));
      if (fe.return_type == node_id::none)
        return std::nullopt;
      return type_node_unsigned(fe.return_type);
    }
    case node_tag::generic_call: {
      const node_id callee = _cur.tree->lhs(n);
      std::string name;
      if (_cur.tree->tag(callee) == node_tag::identifier)
        name = std::string(spelling_of(callee));
      else if (_cur.tree->tag(callee) == node_tag::field_access)
        name = std::string(spelling(_cur.tree->main_token(callee)));
      const auto found = _generic_fns.find(name);
      if (found == _generic_fns.end())
        return std::nullopt;
      const generic_fn_entry entry = found->second;
      const auto extra = _cur.tree->extra<ast::generic_call_extra>(
          _cur.tree->rhs_extra(n));
      const auto arg_nodes = _cur.tree->range<node_id>(extra.type_args);
      node_id ret = node_id::none;
      std::size_t param_index = 0;
      bool is_param = false;
      {
        unit_guard guard(*this, entry.unit);
        const auto fe =
            _cur.tree->extra<ast::fn_extra>(_cur.tree->lhs_extra(entry.decl));
        ret = fe.return_type;
        if (ret != node_id::none &&
            _cur.tree->tag(ret) == node_tag::type_name) {
          const std::string rname(spelling_of(ret));
          for (std::size_t i = 0; i < entry.generic_names.size(); ++i) {
            if (entry.generic_names[i] == rname) {
              is_param = true;
              param_index = i;
            }
          }
        }
        if (!is_param && ret != node_id::none)
          return type_node_unsigned(ret);
      }
      if (is_param && param_index < arg_nodes.size())
        return type_node_unsigned(arg_nodes[param_index]);
      return std::nullopt;
    }
    case node_tag::coalesce: {
      // Payload signedness comes from the optional's element type.
      const node_id lhs = _cur.tree->lhs(n);
      if (_cur.tree->tag(lhs) == node_tag::identifier) {
        const std::string name(spelling_of(lhs));
        if (const scope_entry *slot = lookup(name);
            slot != nullptr && slot->type_node != node_id::none &&
            _cur.tree->tag(slot->type_node) == node_tag::type_optional)
          return type_node_unsigned(_cur.tree->lhs(slot->type_node));
        if (const auto git = _global_types.find(name);
            git != _global_types.end() &&
            git->second.type_node != node_id::none) {
          unit_guard guard(*this, git->second.unit);
          const node_id tn = git->second.type_node;
          if (_cur.tree->tag(tn) == node_tag::type_optional)
            return type_node_unsigned(_cur.tree->lhs(tn));
        }
      }
      // General lhs (call/field/deref/index/cast/try/...): its
      // signedness already unwraps ?T payloads via type_node_unsigned.
      return node_unsigned(lhs);
    }
    case node_tag::try_expr:
      // The result is the payload of the operand's error union;
      // operand signedness unwraps !T to T via type_node_unsigned.
      return node_unsigned(_cur.tree->lhs(n));
    default:
      return std::nullopt;
    }
  }

  // Signedness of an lvalue's stored value (assignment targets).
  std::optional<bool> lvalue_unsigned(node_id target) {
    if (target == node_id::none)
      return std::nullopt;
    switch (_cur.tree->tag(target)) {
    case node_tag::deref:
      return pointee_unsigned_of(_cur.tree->lhs(target));
    case node_tag::index:
      return elem_unsigned_of(_cur.tree->lhs(target));
    case node_tag::field_access:
      return node_unsigned(target);
    case node_tag::identifier:
      return node_unsigned(target);
    default:
      return std::nullopt;
    }
  }

  // Signedness of a type-argument node under an explicit substitution
  // (param_names from lower_type_node): a substituted parameter takes
  // the environment signedness of the same-named env entry, if any.
  std::optional<bool> arg_unsigneds_for(
      node_id a, const std::vector<std::string> &param_names) {
    if (a != node_id::none &&
        _cur.tree->tag(a) == node_tag::type_name) {
      const std::string name(spelling_of(a));
      for (const auto &pn : param_names) {
        if (pn == name) {
          for (std::size_t i = 0; i < _env_names.size(); ++i) {
            if (_env_names[i] == name)
              return i < _env_unsigneds.size() ? _env_unsigneds[i]
                                               : std::nullopt;
          }
          return std::nullopt;
        }
      }
    }
    return type_node_unsigned(a);
  }

  // Generic-parameter signedness for a callee param type node whose
  // generic names are bound to call-site type arguments.
  std::optional<bool> generic_param_unsigned(
      node_id type_node, const std::vector<std::string> &gnames,
      const std::vector<std::optional<bool>> &gargs_unsigned) {
    if (type_node != node_id::none &&
        _cur.tree->tag(type_node) == node_tag::type_name) {
      const std::string name(spelling_of(type_node));
      for (std::size_t i = 0; i < gnames.size(); ++i) {
        if (gnames[i] == name)
          return i < gargs_unsigned.size() ? gargs_unsigned[i] : std::nullopt;
      }
    }
    return type_node_unsigned(type_node);
  }

  std::uint32_t generic_count_of(const struct_entry &entry) {
    unit_guard guard(*this, entry.unit);
    const ast::tree *tree = _cur.tree;
    const auto extra =
        tree->extra<ast::struct_extra>(tree->lhs_extra(entry.decl));
    return static_cast<std::uint32_t>(
        tree->range<node_id>(extra.generic_params).size());
  }

  // Mangling label for an LLVM type. LLVM erases Pit signedness (i32
  // and u32 are the same LLVM type), so integer labels take the
  // call-site signedness hint (nullopt = signed, matching the
  // pre-existing defaults for i32/i64): the label is `i<width>` or
  // `u<width>` with the exact width, so i8/u8, i16/u16, i32/u32,
  // i64/u64, and i128/u128 never share a label. Optional/error-union
  // struct types append their element label (built with the same
  // hint) so ?T/!T instantiations stay distinct.
  std::string type_label(llvm::Type *type,
                         std::optional<bool> unsigned_hint = std::nullopt) {
    if (type->isVoidTy())
      return "void";
    if (type->isIntegerTy(1))
      return "bool";
    if (type->isIntegerTy())
      return (unsigned_hint.value_or(false) ? "u" : "i") +
             std::to_string(type->getIntegerBitWidth());
    if (type->isFloatTy())
      return "f32";
    if (type->isDoubleTy())
      return "f64";
    if (type->isPointerTy())
      return "ptr";
    if (auto *struct_type = llvm::dyn_cast<llvm::StructType>(type)) {
      const std::string name = struct_type->getName().str();
      const auto opt = _optional_elem.find(struct_type);
      if (opt != _optional_elem.end())
        return name + type_label(opt->second, unsigned_hint);
      const auto err = _error_union_elem.find(struct_type);
      if (err != _error_union_elem.end()) {
        if (err->second->isVoidTy())
          return "pit.result.void";
        return name + type_label(err->second, unsigned_hint);
      }
      return name;
    }
    if (type->isArrayTy())
      return "arr" + std::to_string(type->getArrayNumElements()) + "x" +
             type_label(type->getArrayElementType());
    return "t";
  }

  // Mangling label derived from a Pit type-argument node, for call
  // sites where the node is available: exact type spelling (through
  // aliases) where the node is concrete, recursion through
  // pointer/optional/error-union/array/generic wrappers, and a
  // fallback to type_label on the substituted LLVM type (with its
  // signedness hint) for generic parameters bound by the caller.
  // Constructs mirror type_label above (`pit.optional`, `pit.result`,
  // `arr<N>x`, `pit.Name<...>`, `ptr`) so a concrete type argument
  // labels the same whether reached directly or through substitution
  // of plain integer/struct arguments.
  std::string type_node_label(
      node_id n, const std::vector<std::string> &param_names,
      const std::vector<llvm::Type *> &param_args) {
    if (n == node_id::none)
      return "t";
    switch (_cur.tree->tag(n)) {
    case node_tag::type_name: {
      const std::string name(spelling_of(n));
      for (std::size_t i = 0; i < param_names.size(); ++i) {
        if (param_names[i] == name && i < param_args.size())
          return type_label(param_args[i], arg_unsigneds_for(n, param_names));
      }
      for (std::size_t i = 0; i < _env_names.size(); ++i) {
        if (_env_names[i] == name && i < _env_types.size())
          return type_label(_env_types[i],
                            i < _env_unsigneds.size() ? _env_unsigneds[i]
                                                      : std::nullopt);
      }
      if (const builtin_info info = builtin_type_info(name);
          info.ty != nullptr)
        return type_label(info.ty, info.is_unsigned);
      const auto alias = _aliases.find(name);
      if (alias != _aliases.end()) {
        bool cyclic = false;
        for (const auto &frame : _alias_stack)
          cyclic = cyclic || frame == name;
        if (!cyclic) {
          _alias_stack.push_back(name);
          unit_guard guard(*this, alias->second.unit);
          std::string label = type_node_label(
              _cur.tree->lhs(alias->second.node), param_names, param_args);
          _alias_stack.pop_back();
          return label;
        }
        return name;
      }
      if (_structs.contains(name))
        return "pit." + name;
      return name;
    }
    case node_tag::type_pointer:
      return "ptr" + type_node_label(_cur.tree->lhs(n), param_names, param_args);
    case node_tag::type_optional:
      return "pit.optional" +
             type_node_label(_cur.tree->lhs(n), param_names, param_args);
    case node_tag::type_error_union: {
      const std::string inner =
          type_node_label(_cur.tree->lhs(n), param_names, param_args);
      if (inner == "void")
        return "pit.result.void";
      return "pit.result" + inner;
    }
    case node_tag::type_array: {
      std::string len(spelling_of(_cur.tree->rhs(n)));
      std::string digits;
      for (char ch : len) {
        if (ch != '_')
          digits += ch;
      }
      return "arr" + digits + "x" +
             type_node_label(_cur.tree->lhs(n), param_names, param_args);
    }
    case node_tag::type_generic: {
      const node_id base = _cur.tree->lhs(n);
      if (_cur.tree->tag(base) != node_tag::type_name)
        return "t";
      std::string label = "pit." + std::string(spelling_of(base)) + "<";
      const auto args_range =
          _cur.tree->range<node_id>(_cur.tree->data_range(_cur.tree->rhs(n)));
      bool first = true;
      for (node_id a : args_range) {
        if (!first)
          label += ",";
        first = false;
        label += type_node_label(a, param_names, param_args);
      }
      label += ">";
      return label;
    }
    default:
      return "t";
    }
  }

  llvm::StructType *instantiate_struct(
      const struct_entry &entry, const std::vector<llvm::Type *> &args,
      std::string &error,
      const std::vector<std::optional<bool>> &arg_unsigneds = {},
      const std::vector<std::string> &arg_labels = {}) {
    // Canonicalize signedness/labels before keying: callers reach this
    // cache through concrete type nodes (signedness + node labels),
    // generic substitutions (env-bound parameters), or bare LLVM
    // types with hints, and the same Pit instantiation must land on
    // one entry / one LLVM type regardless of path. Effective
    // signedness falls back to an exact integer node label when the
    // caller did not supply it, and integer labels are re-derived
    // from the effective signedness so a default-signed hint cannot
    // split one instantiation (e.g. Box<u16> reached through a
    // generic parameter) into a second entry. Non-integer labels
    // keep the caller's node label where supplied (pointer /
    // optional / array element spelling), else the LLVM label.
    std::vector<std::optional<bool>> eff_unsigneds(args.size());
    std::vector<std::string> eff_labels(args.size());
    for (std::size_t i = 0; i < args.size(); ++i) {
      std::optional<bool> eff =
          i < arg_unsigneds.size() ? arg_unsigneds[i] : std::nullopt;
      const bool have_label =
          arg_labels.size() == args.size() && !arg_labels[i].empty();
      if (!eff.has_value() && have_label && args[i]->isIntegerTy()) {
        const std::string &lab = arg_labels[i];
        const std::string suffix =
            std::to_string(args[i]->getIntegerBitWidth());
        if (lab == "i" + suffix)
          eff = false;
        else if (lab == "u" + suffix)
          eff = true;
      }
      eff_unsigneds[i] = eff;
      if (args[i]->isIntegerTy())
        eff_labels[i] = type_label(args[i], eff);
      else if (have_label)
        eff_labels[i] = arg_labels[i];
      else
        eff_labels[i] = type_label(args[i], eff);
    }
    const struct_key key{entry.unit, static_cast<std::uint32_t>(entry.decl),
                         args, eff_unsigneds, eff_labels};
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
        label += eff_labels[i];
      }
      label += ">";
    }
    llvm::StructType *type = llvm::StructType::create(_ctx, label);
    _struct_types[key] = type;

    std::vector<llvm::Type *> field_types;
    std::vector<std::string> field_names;
    {
      unit_guard guard(*this, entry.unit);
      // Bind this instantiation's parameters as the ambient env so
      // nested generic field types (e.g. vector<entry<K, V>>) take
      // their signedness/labels from these arguments, not the caller.
      env_guard env(*this, param_names, args, eff_unsigneds);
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
                         std::move(field_type_nodes),
                         eff_unsigneds};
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
                    const std::vector<std::optional<bool>> &receiver_unsigneds,
                    const std::vector<std::string> &generic_names,
                    std::vector<llvm::Type *> &env,
                    std::vector<std::optional<bool>> &env_unsigneds,
                    std::string &error) {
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
          if (j < env_unsigneds.size())
            env_unsigneds[j] =
                i < receiver_unsigneds.size() ? receiver_unsigneds[i]
                                              : std::nullopt;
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
    const std::vector<std::optional<bool>> receiver_unsigneds =
        identity->second.arg_unsigneds;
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
      std::vector<std::optional<bool>> env_unsigneds(
          impl.generic_names.size(), std::nullopt);
      if (!match_target(extra.target_type, entry, receiver_args,
                        receiver_unsigneds, impl.generic_names, env,
                        env_unsigneds, error))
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

      // Bind the impl parameters (with the receiver instantiation's
      // signedness) as the ambient env while lowering the signature:
      // generic return/parameter types such as `map<K, V>` must
      // canonicalize to the receiver's concrete instantiation, not
      // to the caller's env. The queued body job carries the same
      // signedness env for the same reason.
      env_guard method_env(*this, impl.generic_names, env, env_unsigneds);
      std::vector<llvm::Type *> param_types;
      std::vector<std::optional<bool>> param_unsigneds;
      bool first = true;
      for (node_id pm : tree->range<node_id>(fe.params)) {
        if (first && tree->tag(pm) == node_tag::self_param) {
          param_types.push_back(receiver);
          param_unsigneds.push_back(std::nullopt);
        } else {
          llvm::Type *pt =
              lower_type_node(tree->lhs(pm), impl.generic_names, env, error);
          if (pt == nullptr)
            return method_callee{};
          param_types.push_back(pt);
          param_unsigneds.push_back(generic_param_unsigned(
              tree->lhs(pm), impl.generic_names, env_unsigneds));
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
      _param_unsigned[fn] = param_unsigneds;
      _method_queue.push_back(method_job{fn, impl.unit, method,
                                         impl.generic_names, env,
                                         env_unsigneds});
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
    std::optional<bool> param_u;
    if (const auto pit = _param_unsigned.find(fn);
        pit != _param_unsigned.end() && i < pit->second.size())
      param_u = pit->second[i];
    v = cast_int(v, param_ty, param_u, node_unsigned(arg), error);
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
    // Module qualifier fallback: `libc.malloc(x)` resolves to global `malloc`.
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
        const std::string method(spelling(_cur.tree->main_token(callee)));
        if (_functions.contains(method) || _generic_fns.contains(method) ||
            _mod->getFunction(method) != nullptr) {
          // Rewrite as a plain call to the global function.
          const auto arg_range =
              _cur.tree->range<node_id>(_cur.tree->extra<ast::call_extra>(
                                                    _cur.tree->rhs_extra(n)).args);
          std::vector<node_id> arg_nodes;
          for (node_id a : arg_range)
            arg_nodes.push_back(a);
          llvm::Function *gfn = _mod->getFunction(method);
          if (gfn == nullptr) {
            error = "call to unknown function '" + method + "'";
            return nullptr;
          }
          if (arg_nodes.size() != gfn->arg_size()) {
            error = "wrong number of arguments in call to '" + method + "'";
            return nullptr;
          }
          std::vector<llvm::Value *> call_args;
          for (std::size_t i = 0; i < arg_nodes.size(); ++i) {
            llvm::Value *v = emit_arg_value(arg_nodes[i], gfn, i, method,
                                            builder, error);
            if (v == nullptr)
              return nullptr;
            call_args.push_back(v);
          }
          return builder.CreateCall(gfn, call_args);
        }
      }
    }
    address receiver;
    std::string addr_err;
    if (!emit_address(_cur.tree->lhs(callee), builder, addr_err, receiver)) {
      // Receiver is an rvalue (e.g. `stdout().write_all(s)`): materialize
      // the value into a temporary so methods can take `self` by value
      // or pointer.
      llvm::Value *rv =
          emit_value(_cur.tree->lhs(callee), builder, error);
      if (rv == nullptr)
        return nullptr;
      llvm::Type *rt = rv->getType();
      llvm::AllocaInst *tmp = builder.CreateAlloca(rt, nullptr, "recv.tmp");
      builder.CreateStore(rv, tmp);
      llvm::StructType *as_struct = llvm::dyn_cast<llvm::StructType>(rt);
      receiver = address{tmp, rt, as_struct};
      (void)addr_err;
    }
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
    env_guard env(*this, job.env_names, job.env_types, job.env_unsigneds);
    const ast::tree *tree = _cur.tree;
    const auto fe = tree->extra<ast::fn_extra>(tree->lhs_extra(job.method));
    const std::string name(spelling(tree->main_token(job.method)));

    llvm::BasicBlock *entry =
        llvm::BasicBlock::Create(_ctx, "entry", job.fn);
    llvm::IRBuilder<> builder(entry);
    _builder_ptr = &builder;
    _cur_ret_ty = job.fn->getReturnType();
    _cur_ret_unsigned = fe.return_type == node_id::none
                            ? std::nullopt
                            : type_node_unsigned(fe.return_type);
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
    _defer_frames.clear();
    if (!emit_block(body, builder, ret_ty, name, error))
      return false;

    if (!block_has_terminator(builder.GetInsertBlock())) {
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
      const auto alias = _aliases.find(name);
      if (alias != _aliases.end()) {
        for (const auto &frame : _alias_stack) {
          if (frame == name) {
            error = "cyclic type alias '" + name + "'";
            return nullptr;
          }
        }
        _alias_stack.push_back(name);
        unit_guard guard(*this, alias->second.unit);
        llvm::Type *resolved = lower_type_node(
            _cur.tree->lhs(alias->second.node), param_names, param_args,
            error);
        _alias_stack.pop_back();
        if (resolved == nullptr)
          return nullptr;
        return resolved;
      }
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
      std::vector<std::optional<bool>> arg_unsigneds;
      std::vector<std::string> arg_labels;
      for (node_id a : args_range) {
        llvm::Type *arg = lower_type_node(a, param_names, param_args, error);
        if (arg == nullptr)
          return nullptr;
        arg_types.push_back(arg);
        arg_unsigneds.push_back(arg_unsigneds_for(a, param_names));
        arg_labels.push_back(type_node_label(a, param_names, param_args));
      }
      if (arg_types.size() != generic_count_of(found->second)) {
        error = "wrong number of generic arguments for '" + name + "'";
        return nullptr;
      }
      return instantiate_struct(found->second, arg_types, error,
                                arg_unsigneds, arg_labels);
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
    // `!?T` (error union of optional): emit none for the payload, then wrap
    // as a successful (non-error) union.
    if (struct_type != nullptr) {
      const auto eu = _error_union_elem.find(struct_type);
      if (eu != _error_union_elem.end() && !eu->second->isVoidTy()) {
        if (auto *opt_ty = llvm::dyn_cast<llvm::StructType>(eu->second)) {
          const auto ofound = _optional_elem.find(opt_ty);
          if (ofound != _optional_elem.end()) {
            llvm::Value *none_val =
                emit_none(n, eu->second, builder, error);
            if (none_val == nullptr)
              return nullptr;
            llvm::Value *slot = builder.CreateAlloca(struct_type, nullptr,
                                                     "ok.none");
            builder.CreateStore(llvm::ConstantInt::getFalse(_ctx),
                                builder.CreateStructGEP(struct_type, slot, 0));
            builder.CreateStore(
                none_val, builder.CreateStructGEP(struct_type, slot, 1));
            builder.CreateStore(
                llvm::ConstantInt::get(_ctx, llvm::APInt(32, 0)),
                builder.CreateStructGEP(struct_type, slot, 2));
            return builder.CreateLoad(struct_type, slot, "ok.none.val");
          }
        }
      }
    }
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

  // Signedness-aware conversion. `target_unsigned`/`source_unsigned`
  // come from Pit type nodes (see type_node_unsigned/node_unsigned);
  // nullopt means unknown and falls back to signed behavior, matching
  // the pre-Task-12 codegen. Unsigned targets accept constant values
  // up to 2^width-1 and use FPToUI; unsigned sources use zext/UIToFP.
  llvm::Value *cast_value(llvm::Value *v, llvm::Type *ty,
                          std::optional<bool> target_unsigned,
                          std::optional<bool> source_unsigned,
                          std::string &error) {
    if (v->getType() == ty)
      return v;
    if (auto *struct_type = llvm::dyn_cast<llvm::StructType>(ty)) {
      const auto efound = _error_union_elem.find(struct_type);
      if (efound != _error_union_elem.end()) {
        llvm::Value *payload = v;
        if (!efound->second->isVoidTy()) {
          payload = cast_value(v, efound->second, std::nullopt,
                               source_unsigned, error);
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
        llvm::Value *payload = cast_value(v, found->second, std::nullopt,
                                          source_unsigned, error);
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
        bool fits = true;
        if (target_unsigned.value_or(false)) {
          const unsigned width = ty->getIntegerBitWidth();
          const llvm::APInt value = c->getValue();
          if (width < 128 && value.getBitWidth() < 128) {
            const llvm::APInt ext = value.zext(128);
            const llvm::APInt limit = llvm::APInt(128, 1) << width;
            fits = ext.ult(limit);
          }
        } else if (!llvm::ConstantInt::isValueValidForType(
                       ty, c->getSExtValue())) {
          fits = false;
        }
        if (!fits) {
          error = "integer out of range for target type";
          return nullptr;
        }
      }
      return _builder().CreateIntCast(v, ty,
                                      /*isSigned=*/!source_unsigned.value_or(false));
    }
    if (!from_int && !to_int) {
      if (ty->isDoubleTy())
        return _builder().CreateFPExt(v, ty);
      return _builder().CreateFPTrunc(v, ty);
    }
    if (from_int) {
      if (source_unsigned.value_or(false))
        return _builder().CreateUIToFP(v, ty);
      return _builder().CreateSIToFP(v, ty);
    }
    if (target_unsigned.value_or(false))
      return _builder().CreateFPToUI(v, ty);
    return _builder().CreateFPToSI(v, ty);
  }

  llvm::Value *cast_value(llvm::Value *v, llvm::Type *ty,
                          std::string &error) {
    return cast_value(v, ty, std::nullopt, std::nullopt, error);
  }

  llvm::Value *cast_int(llvm::Value *v, llvm::Type *ty,
                        std::optional<bool> target_unsigned,
                        std::optional<bool> source_unsigned,
                        std::string &error) {
    return cast_value(v, ty, target_unsigned, source_unsigned, error);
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
      // Generic free function: register for lazy monomorphization on
      // `f<T>(...)` calls. No LLVM declaration yet.
      std::vector<std::string> gnames;
      for (node_id g : _cur.tree->range<node_id>(extra.generic_params))
        gnames.push_back(std::string(spelling_of(g)));
      if (_generic_fns.contains(name) || _functions.contains(name) ||
          _mod->getFunction(name) != nullptr) {
        error = "duplicate function '" + name + "'";
        return false;
      }
      _generic_fns[name] =
          generic_fn_entry{_err_unit, fn, std::move(gnames)};
      return true;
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
    std::vector<std::optional<bool>> param_unsigneds;
    for (node_id p : _cur.tree->range<node_id>(extra.params)) {
      llvm::Type *pt = resolve_type(_cur.tree->lhs(p), error);
      if (pt == nullptr || pt->isVoidTy()) {
        error = "unsupported parameter type in '" + name + "'";
        return false;
      }
      param_tys.push_back(pt);
      param_unsigneds.push_back(
          type_node_unsigned(_cur.tree->lhs(p)));
    }

    llvm::FunctionType *fn_ty =
        llvm::FunctionType::get(ret_ty, param_tys, /*isVarArg=*/false);
    llvm::Function *llvm_fn = llvm::Function::Create(
        fn_ty, llvm::Function::ExternalLinkage, name, _mod);
    _functions[name] = llvm_fn;
    _fn_decl_nodes[name] = fn_decl_info{_err_unit, fn};
    _param_unsigned[llvm_fn] = std::move(param_unsigneds);
    // Track bare-`error` returns so `return map_errno();` from `!T`
    // can wrap as an error (both lower to i32 and are otherwise ambiguous).
    if (extra.return_type != node_id::none &&
        _cur.tree->tag(extra.return_type) == node_tag::type_name &&
        spelling_of(extra.return_type) == "error")
      _error_returning_fns.insert(name);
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
    _cur_ret_unsigned = extra.return_type == node_id::none
                            ? std::nullopt
                            : type_node_unsigned(extra.return_type);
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
    _defer_frames.clear();
    if (!emit_block(body, builder, ret_ty, name, error))
      return false;

    if (!block_has_terminator(builder.GetInsertBlock())) {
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

  // Allocas for locals and captures hoist to the entry block (like
  // params) so loop bodies don't stack-allocate per iteration and
  // the optimizer sees one allocation site. Insert at the front of
  // the entry block (which may already be terminated by a branch to
  // a loop header when this runs).
  llvm::AllocaInst *create_entry_alloca(llvm::Type *ty,
                                        llvm::IRBuilder<> &builder,
                                        const std::string &name) {
    llvm::Function *fn = builder.GetInsertBlock()->getParent();
    llvm::BasicBlock &entry = fn->getEntryBlock();
    llvm::IRBuilder<> eb(&entry);
    if (!entry.empty())
      eb.SetInsertPoint(&*entry.begin());
    return eb.CreateAlloca(ty, nullptr, name);
  }

  bool emit_block(node_id block, llvm::IRBuilder<> &builder, llvm::Type *ret_ty,
                  const std::string &fn_name, std::string &error) {
    scope_frame block_scope(*this);
    if (_cur.tree->tag(block) != node_tag::block) {
      error = "function '" + fn_name + "' body is not a block";
      return false;
    }
    // Per-block defer frame: drained on fallthrough exit below.
    // Terminating paths (return/break/continue) drain at their own
    // sites, so a terminated block end skips this drain.
    const std::size_t my_frame = _defer_frames.size();
    _defer_frames.emplace_back();
    for (node_id stmt : _cur.tree->range<node_id>(_cur.tree->data_range(block))) {
      if (!emit_stmt(stmt, builder, ret_ty, fn_name, error)) {
        _defer_frames.pop_back();
        return false;
      }
      if (block_has_terminator(builder.GetInsertBlock()))
        break; // dead code after return is ignored for now
    }
    bool ok = true;
    if (!block_has_terminator(builder.GetInsertBlock()))
      ok = emit_deferred_range(builder, my_frame, false, error);
    _defer_frames.pop_back();
    return ok;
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
        if (!emit_deferred(builder, false, error))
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
        if (!emit_deferred(builder, false, error))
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
        if (!emit_deferred(builder, false, error))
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
        if (!emit_deferred(builder, false, error))
          return false;
        builder.CreateRet(sv);
        return true;
      }
      if (_cur.tree->tag(value) == node_tag::try_expr && ret_is_eu &&
          ret_payload->isVoidTy()) {
        // `return try f();` in a `!void` function: propagate or succeed.
        if (emit_value(value, builder, error) == nullptr)
          return false;
        if (!emit_deferred(builder, false, error))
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
      // Bare `error` (i32 code) returned from `!T`: wrap as an error union
      // instead of attempting a payload conversion. Detects `return e;`
      // (local/global with `error` type) and `return map_errno();` (call to
      // an error-returning function). Both lower to i32 and are otherwise
      // indistinguishable from integer success values.
      if (ret_is_eu && v->getType()->isIntegerTy(32)) {
        bool is_err = false;
        if (_cur.tree->tag(value) == node_tag::identifier) {
          const std::string vn(spelling_of(value));
          if (const scope_entry *slot = lookup(vn)) {
            if (_cur.tree->tag(slot->type_node) == node_tag::type_name &&
                spelling_of(slot->type_node) == "error")
              is_err = true;
          } else {
            const auto cst = _const_ints.find(vn);
            (void)cst;
          }
          if (!is_err) {
            const auto glob = _globals.find(vn);
            (void)glob;
          }
        } else if (_cur.tree->tag(value) == node_tag::call) {
          const auto callee = _cur.tree->lhs(value);
          std::string cname;
          if (_cur.tree->tag(callee) == node_tag::identifier)
            cname = std::string(spelling_of(callee));
          else if (_cur.tree->tag(callee) == node_tag::field_access)
            cname = std::string(spelling(_cur.tree->main_token(callee)));
          if (!cname.empty() && _error_returning_fns.contains(cname))
            is_err = true;
        } else if (_cur.tree->tag(value) == node_tag::generic_call) {
          const auto callee = _cur.tree->lhs(value);
          std::string cname;
          if (_cur.tree->tag(callee) == node_tag::identifier)
            cname = std::string(spelling_of(callee));
          else if (_cur.tree->tag(callee) == node_tag::field_access)
            cname = std::string(spelling(_cur.tree->main_token(callee)));
          if (!cname.empty() && _error_returning_fns.contains(cname))
            is_err = true;
        }
        if (is_err) {
          llvm::Value *slot = builder.CreateAlloca(ret_ty, nullptr, "err.ret");
          builder.CreateStore(llvm::ConstantInt::getTrue(_ctx),
                              builder.CreateStructGEP(ret_ty, slot, 0));
          // Payload is undef; error code goes in the last slot.
          llvm::Type *payload_ty = nullptr;
          if (error_union_payload(ret_ty, payload_ty) && payload_ty != nullptr &&
              !payload_ty->isVoidTy()) {
            builder.CreateStore(llvm::UndefValue::get(payload_ty),
                                builder.CreateStructGEP(ret_ty, slot, 1));
            builder.CreateStore(
                builder.CreateIntCast(v, llvm::Type::getInt32Ty(_ctx), true),
                builder.CreateStructGEP(ret_ty, slot, 2));
          } else {
            builder.CreateStore(
                builder.CreateIntCast(v, llvm::Type::getInt32Ty(_ctx), true),
                builder.CreateStructGEP(ret_ty, slot, 1));
          }
          llvm::Value *ev = builder.CreateLoad(ret_ty, slot, "err.ret.val");
          if (!emit_deferred(builder, true, error))
            return false;
          builder.CreateRet(ev);
          return true;
        }
      }
      v = cast_int(v, ret_ty, _cur_ret_unsigned, node_unsigned(value), error);
      if (v == nullptr) {
        error += " in return of '" + fn_name + "'";
        return false;
      }
      if (ret_is_eu && has_deferred()) {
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
      if (!emit_deferred(builder, false, error))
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
        llvm::AllocaInst *uslot = create_entry_alloca(uty, builder, name);
        if (!declare(name, uslot, _cur.tree->lhs(stmt),
                     llvm::dyn_cast<llvm::StructType>(uty), error,
                     type_node_unsigned(_cur.tree->lhs(stmt))))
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
        llvm::AllocaInst *slot = create_entry_alloca(ty, builder, name);
        builder.CreateStore(probe, slot);
        if (!declare(name, slot, node_id::none,
                     llvm::dyn_cast<llvm::StructType>(ty), error,
                     node_unsigned(init), pointee_unsigned_of(init),
                     static_pointee_of(init)))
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
        llvm::AllocaInst *slot = create_entry_alloca(ty, builder, name);
        builder.CreateStore(v, slot);
        if (!declare(name, slot, _cur.tree->lhs(stmt),
                     llvm::dyn_cast<llvm::StructType>(ty), error,
                     type_node_unsigned(_cur.tree->lhs(stmt))))
          return false;
        return true;
      }
      if (_cur.tree->tag(init) == node_tag::string_literal &&
          is_u8_slice(ty)) {
        llvm::Value *v = emit_string_slice(init, ty, builder, error);
        if (v == nullptr)
          return false;
        llvm::AllocaInst *slot = create_entry_alloca(ty, builder, name);
        builder.CreateStore(v, slot);
        if (!declare(name, slot, _cur.tree->lhs(stmt),
                     llvm::dyn_cast<llvm::StructType>(ty), error,
                     type_node_unsigned(_cur.tree->lhs(stmt))))
          return false;
        return true;
      }
      llvm::Value *v = emit_value(init, builder, error);
      if (v == nullptr)
        return false;
      v = cast_int(v, ty, type_node_unsigned(_cur.tree->lhs(stmt)),
                   node_unsigned(init), error);
      if (v == nullptr) {
        error += " in initializer of '" + name + "'";
        return false;
      }
      llvm::AllocaInst *slot = create_entry_alloca(ty, builder, name);
      builder.CreateStore(v, slot);
      if (!declare(name, slot, _cur.tree->lhs(stmt),
                   llvm::dyn_cast<llvm::StructType>(ty), error,
                   type_node_unsigned(_cur.tree->lhs(stmt))))
        return false;
      return true;
    }
    case node_tag::assign: {
      const auto target = _cur.tree->lhs(stmt);
      const auto value = _cur.tree->rhs(stmt);
      if (_cur.tree->tag(target) == node_tag::field_access ||
          _cur.tree->tag(target) == node_tag::index ||
          _cur.tree->tag(target) == node_tag::deref) {
        // Sequencing pin: the RHS value is evaluated BEFORE the
        // lvalue address. Compound assignment (parser-desugared
        // `lhs op= rhs` sharing the target node) evaluates the
        // address exactly once: RHS first, then address, load,
        // combine with the preloaded value, store. Literal
        // none/error/string values need the target type up front,
        // have no side effects, and keep address-first emission.
        const node_tag vtag = _cur.tree->tag(value);
        const bool is_compound =
            (vtag == node_tag::add || vtag == node_tag::sub ||
             vtag == node_tag::mul || vtag == node_tag::div ||
             vtag == node_tag::rem) &&
            _cur.tree->lhs(value) == target;
        if (is_compound) {
          llvm::Value *rhs_v =
              emit_value(_cur.tree->rhs(value), builder, error);
          if (rhs_v == nullptr)
            return false;
          address addr;
          if (!emit_address(target, builder, error, addr))
            return false;
          llvm::Value *loaded = builder.CreateLoad(addr.pointee, addr.ptr);
          llvm::Value *v = emit_binop_values(vtag, loaded, rhs_v, target,
                                             _cur.tree->rhs(value), builder,
                                             error);
          if (v == nullptr)
            return false;
          v = cast_int(v, addr.pointee, lvalue_unsigned(target),
                       node_unsigned(value), error);
          if (v == nullptr) {
            error += " in assignment to field";
            return false;
          }
          builder.CreateStore(v, addr.ptr);
          return true;
        }
        const bool needs_address_first =
            vtag == node_tag::none_literal ||
            vtag == node_tag::error_value ||
            vtag == node_tag::string_literal;
        llvm::Value *precomputed = nullptr;
        if (!needs_address_first) {
          precomputed = emit_value(value, builder, error);
          if (precomputed == nullptr)
            return false;
        }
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
        llvm::Value *v = precomputed != nullptr
                             ? precomputed
                             : emit_value(value, builder, error);
        if (v == nullptr)
          return false;
        v = cast_int(v, addr.pointee, lvalue_unsigned(target),
                     node_unsigned(value), error);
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
        const auto glob = _globals.find(name);
        if (glob == _globals.end()) {
          error = "assignment to unknown variable '" + name + "'";
          return false;
        }
        llvm::Value *gv = glob->second;
        llvm::Type *gty = glob->second->getValueType();
        if (_cur.tree->tag(value) == node_tag::none_literal) {
          llvm::Value *nv = emit_none(value, gty, builder, error);
          if (nv == nullptr)
            return false;
          builder.CreateStore(nv, gv);
          return true;
        }
        if (_cur.tree->tag(value) == node_tag::error_value) {
          llvm::Value *ev = emit_error_value(value, gty, builder, error);
          if (ev == nullptr)
            return false;
          builder.CreateStore(ev, gv);
          return true;
        }
        if (_cur.tree->tag(value) == node_tag::string_literal &&
            is_u8_slice(gty)) {
          llvm::Value *sv = emit_string_slice(value, gty, builder, error);
          if (sv == nullptr)
            return false;
          builder.CreateStore(sv, gv);
          return true;
        }
        llvm::Value *v = emit_value(value, builder, error);
        if (v == nullptr)
          return false;
        v = cast_int(v, gty, global_type_unsigned(name),
                     node_unsigned(value), error);
        if (v == nullptr) {
          error += " in assignment to '" + name + "'";
          return false;
        }
        builder.CreateStore(v, gv);
        return true;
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
      v = cast_int(v, slot->slot->getAllocatedType(),
                   slot->type_node != node_id::none
                       ? type_node_unsigned(slot->type_node)
                       : slot->inferred_unsigned,
                   node_unsigned(value), error);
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
      if (!block_has_terminator(builder.GetInsertBlock()))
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
      if (!block_has_terminator(builder.GetInsertBlock()))
        builder.CreateBr(merge_bb);
      builder.SetInsertPoint(else_bb);
      // `else if` chains store another if as the else branch, not a block.
      if (_cur.tree->tag(extra.else_block) == node_tag::if_simple ||
          _cur.tree->tag(extra.else_block) == node_tag::if_full) {
        if (!emit_stmt(extra.else_block, builder, ret_ty, fn_name, error))
          return false;
      } else {
        if (!emit_block(extra.else_block, builder, ret_ty, fn_name, error))
          return false;
      }
      if (!block_has_terminator(builder.GetInsertBlock()))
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
      _loops.push_back(loop_info{cond_bb, cond_bb, exit_bb, _defer_frames.size()});
      const bool ok = emit_block(body_node, builder, ret_ty, fn_name, error);
      _loops.pop_back();
      if (!ok)
        return false;
      if (!block_has_terminator(builder.GetInsertBlock()))
        builder.CreateBr(cond_bb);
      builder.SetInsertPoint(exit_bb);
      return true;
    }
    case node_tag::while_let: {
      const auto cond_node = _cur.tree->lhs(stmt);
      const auto extra = _cur.tree->extra<ast::while_extra>(
          _cur.tree->rhs_extra(stmt));
      llvm::Function *fn = builder.GetInsertBlock()->getParent();
      llvm::BasicBlock *cond_bb =
          llvm::BasicBlock::Create(_ctx, "whilelet.cond", fn);
      llvm::BasicBlock *body_bb =
          llvm::BasicBlock::Create(_ctx, "whilelet.body", fn);
      llvm::BasicBlock *exit_bb =
          llvm::BasicBlock::Create(_ctx, "whilelet.end", fn);
      builder.CreateBr(cond_bb);
      builder.SetInsertPoint(cond_bb);
      llvm::Value *cond = emit_value(cond_node, builder, error);
      if (cond == nullptr) {
        error += " in 'while-let' in '" + fn_name + "'";
        return false;
      }
      auto *opt_type = llvm::dyn_cast<llvm::StructType>(cond->getType());
      const auto found = opt_type == nullptr
                             ? _optional_elem.end()
                             : _optional_elem.find(opt_type);
      if (opt_type == nullptr || found == _optional_elem.end()) {
        error = "while-let needs an optional condition";
        return false;
      }
      llvm::Type *elem_ty = found->second;
      llvm::Value *has = builder.CreateExtractValue(cond, 0);
      llvm::Value *payload = builder.CreateExtractValue(cond, 1);
      builder.CreateCondBr(has, body_bb, exit_bb);
      builder.SetInsertPoint(body_bb);
      _loops.push_back(loop_info{cond_bb, cond_bb, exit_bb, _defer_frames.size()});
      bool ok = false;
      {
        scope_frame capture_scope(*this);
        llvm::AllocaInst *slot =
            create_entry_alloca(elem_ty, builder, "capture");
        builder.CreateStore(payload, slot);
        const std::string name(spelling(extra.capture));
        if (!declare(name, slot, node_id::none,
                     llvm::dyn_cast<llvm::StructType>(elem_ty), error)) {
          _loops.pop_back();
          return false;
        }
        ok = emit_block(extra.body, builder, ret_ty, fn_name, error);
      }
      _loops.pop_back();
      if (!ok)
        return false;
      if (!block_has_terminator(builder.GetInsertBlock()))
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
      if (block_has_terminator(builder.GetInsertBlock())) {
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
      _loops.push_back(loop_info{cond_bb, step_bb, exit_bb, _defer_frames.size()});
      const bool body_ok =
          emit_block(extra.body, builder, ret_ty, fn_name, error);
      _loops.pop_back();
      if (!body_ok)
        return false;
      if (!block_has_terminator(builder.GetInsertBlock()))
        builder.CreateBr(step_bb);
      builder.SetInsertPoint(step_bb);
      if (!emit_stmt(extra.step, builder, ret_ty, fn_name, error))
        return false;
      if (!block_has_terminator(builder.GetInsertBlock()))
        builder.CreateBr(cond_bb);
      builder.SetInsertPoint(exit_bb);
      return true;
    }
    case node_tag::block: {
      // Bare block statement: same scoping as a statement block.
      return emit_block(stmt, builder, ret_ty, fn_name, error);
    }
    case node_tag::defer_stmt: {
      if (_defer_frames.empty())
        _defer_frames.emplace_back();
      _defer_frames.back().push_back(
          deferred_action{_cur.tree->lhs(stmt), false});
      return true;
    }
    case node_tag::errdefer_stmt: {
      if (_defer_frames.empty())
        _defer_frames.emplace_back();
      _defer_frames.back().push_back(
          deferred_action{_cur.tree->lhs(stmt), true});
      return true;
    }
    case node_tag::break_stmt: {
      if (_loops.empty()) {
        error = "break outside of a loop";
        return false;
      }
      // Drain defers registered in the loop body (and blocks nested
      // inside it) before leaving the iteration.
      if (!emit_deferred_range(builder, _loops.back().defer_depth, false,
                               error))
        return false;
      builder.CreateBr(_loops.back().exit);
      return true;
    }
    case node_tag::continue_stmt: {
      if (_loops.empty()) {
        error = "continue outside of a loop";
        return false;
      }
      if (!emit_deferred_range(builder, _loops.back().defer_depth, false,
                               error))
        return false;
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
      if (slot != nullptr && slot->known_struct != nullptr)
        return slot->known_struct;
      if (slot != nullptr && slot->pointee != nullptr) {
        // Inferred pointer (`let q = &b`): pointee struct recorded at
        // declaration enables field navigation through the pointer.
        if (auto *st = llvm::dyn_cast<llvm::StructType>(slot->pointee))
          return st;
      }
      if (slot == nullptr || slot->type_node == node_id::none) {
        // Bare `self` and similar have no type node; use the known struct
        // from codegen (concrete for monomorphized generics).
        return nullptr;
      }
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
      if (ft->isPointerTy()) {
        // Pointer field (`q.next` with next: Node*): the struct
        // behind the pointer enables chained field access.
        return llvm::dyn_cast<llvm::StructType>(static_pointee_of(n));
      }
      return nullptr;
    }
    return nullptr;
  }

  // Statically-known LLVM type of an expression's value (for pointee
  // inference of `&expr`); nullptr when not determinable.
  llvm::Type *static_value_type(node_id n) {
    if (n == node_id::none)
      return nullptr;
    switch (_cur.tree->tag(n)) {
    case node_tag::identifier: {
      const std::string name(spelling_of(n));
      if (const scope_entry *slot = lookup(name))
        return slot->slot->getAllocatedType();
      if (const auto glob = _globals.find(name); glob != _globals.end())
        return glob->second->getValueType();
      return nullptr;
    }
    case node_tag::field_access:
      return static_llvm_type(n);
    case node_tag::deref:
      return static_pointee_of(_cur.tree->lhs(n));
    case node_tag::index: {
      llvm::Type *base = static_value_type(_cur.tree->lhs(n));
      if (base != nullptr) {
        if (auto *arr = llvm::dyn_cast<llvm::ArrayType>(base))
          return arr->getElementType();
        if (base->isPointerTy())
          return static_pointee_of(_cur.tree->lhs(n));
      }
      return nullptr;
    }
    case node_tag::cast: {
      std::string error;
      return lower_type_node(_cur.tree->rhs(n), {}, {}, error);
    }
    case node_tag::call: {
      const node_id callee = _cur.tree->lhs(n);
      if (_cur.tree->tag(callee) == node_tag::identifier)
        if (llvm::Function *fn = _mod->getFunction(spelling_of(callee)))
          return fn->getReturnType();
      return nullptr;
    }
    default:
      return nullptr;
    }
  }

  llvm::Type *static_pointee_of(node_id n) {
    const auto tag = _cur.tree->tag(n);
    if (tag == node_tag::identifier) {
      const std::string name(spelling_of(n));
      const scope_entry *slot = lookup(name);
      if (slot == nullptr) {
        // Globals (e.g. `saved_argv: u8**`): lower the stored type node.
        const auto git = _global_types.find(name);
        if (git == _global_types.end())
          return nullptr;
        if (git->second.type_node == node_id::none)
          return nullptr;
        unit_guard guard(*this, git->second.unit);
        if (_cur.tree->tag(git->second.type_node) != node_tag::type_pointer)
          return nullptr;
        std::string error;
        return lower_type_node(_cur.tree->lhs(git->second.type_node),
                               _env_names, _env_types, error);
      }
      if (slot->pointee != nullptr)
        return slot->pointee;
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
    if (tag == node_tag::cast) {
      const node_id tn = _cur.tree->rhs(n);
      if (tn == node_id::none ||
          _cur.tree->tag(tn) != node_tag::type_pointer)
        return nullptr;
      std::string error;
      return lower_type_node(_cur.tree->lhs(tn), _env_names, _env_types,
                             error);
    }
    if (tag == node_tag::address_of)
      return static_value_type(_cur.tree->lhs(n));
    if (tag == node_tag::call) {
      // Pointee of a pointer-returning call result (e.g. malloc):
      // from the callee's declared return type `*T`.
      const node_id callee = _cur.tree->lhs(n);
      if (_cur.tree->tag(callee) != node_tag::identifier)
        return nullptr;
      const std::string name(spelling_of(callee));
      const auto found = _fn_decl_nodes.find(name);
      if (found == _fn_decl_nodes.end())
        return nullptr;
      unit_guard guard(*this, found->second.unit);
      const auto fe =
          _cur.tree->extra<ast::fn_extra>(_cur.tree->lhs_extra(found->second.decl));
      const node_id ret = fe.return_type;
      if (ret == node_id::none ||
          _cur.tree->tag(ret) != node_tag::type_pointer)
        return nullptr;
      std::string error;
      return lower_type_node(_cur.tree->lhs(ret), _env_names, _env_types,
                             error);
    }
    if (tag == node_tag::generic_call) {
      const node_id callee = _cur.tree->lhs(n);
      std::string name;
      if (_cur.tree->tag(callee) == node_tag::identifier)
        name = std::string(spelling_of(callee));
      else if (_cur.tree->tag(callee) == node_tag::field_access)
        name = std::string(spelling(_cur.tree->main_token(callee)));
      const auto found = _generic_fns.find(name);
      if (found == _generic_fns.end())
        return nullptr;
      const generic_fn_entry entry = found->second;
      const auto extra = _cur.tree->extra<ast::generic_call_extra>(
          _cur.tree->rhs_extra(n));
      std::vector<node_id> arg_nodes;
      for (node_id tn : _cur.tree->range<node_id>(extra.type_args))
        arg_nodes.push_back(tn);
      std::vector<llvm::Type *> arg_tys;
      {
        std::string error;
        for (node_id tn : arg_nodes) {
          llvm::Type *ty =
              lower_type_node(tn, _env_names, _env_types, error);
          if (ty == nullptr)
            return nullptr;
          arg_tys.push_back(ty);
        }
      }
      unit_guard guard(*this, entry.unit);
      const auto fe =
          _cur.tree->extra<ast::fn_extra>(_cur.tree->lhs_extra(entry.decl));
      const node_id ret = fe.return_type;
      if (ret == node_id::none ||
          _cur.tree->tag(ret) != node_tag::type_pointer)
        return nullptr;
      std::string error;
      return lower_type_node(_cur.tree->lhs(ret), entry.generic_names,
                             arg_tys, error);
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
        const auto glob = _globals.find(name);
        if (glob == _globals.end()) {
          error = "unknown variable '" + name + "'";
          return false;
        }
        out = address{glob->second, glob->second->getValueType(),
                      llvm::dyn_cast<llvm::StructType>(
                          glob->second->getValueType())};
        return true;
      }
      llvm::Type *pointee = slot->slot->getAllocatedType();
      llvm::StructType *as_struct = slot->known_struct;
      if (as_struct == nullptr)
        as_struct = llvm::dyn_cast<llvm::StructType>(pointee);
      llvm::Value *ptr = slot->slot;
      // Auto-deref: a `*S` local behaves like `S` for field navigation.
      // Other pointers (e.g. `*u8`) stay untouched for indexing/arithmetic.
      // The pointee recorded at declaration covers inferred pointers
      // (`let q = &b`) that have no declared type node.
      if (as_struct == nullptr && pointee->isPointerTy()) {
        llvm::Type *elem = slot->pointee;
        if (elem == nullptr &&
            _cur.tree->tag(slot->type_node) == node_tag::type_pointer) {
          elem = lower_pointee(slot->type_node, _env_names, _env_types,
                               error);
          if (elem == nullptr)
            return false;
        }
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
      if (_cur.tree->tag(_cur.tree->lhs(n)) == node_tag::identifier) {
        const std::string base_name(
            spelling(_cur.tree->main_token(_cur.tree->lhs(n))));
        if (lookup(base_name) == nullptr &&
            _structs.find(base_name) == _structs.end() &&
            _functions.find(base_name) == _functions.end() &&
            _globals.find(base_name) == _globals.end() &&
            _const_ints.find(base_name) == _const_ints.end() &&
            _generic_fns.find(base_name) == _generic_fns.end()) {
          const std::string field(spelling_of(n));
          const auto glob = _globals.find(field);
          if (glob != _globals.end()) {
            out = address{glob->second, glob->second->getValueType(),
                          llvm::dyn_cast<llvm::StructType>(
                              glob->second->getValueType())};
            return true;
          }
        }
      }
      address base;
      node_id base_node = _cur.tree->lhs(n);
      // `(*p).v` ≡ `p.v` for `p: *S` (auto-deref handles it). Only unwrap
      // plain identifiers; arithmetic derefs like `(*(a.data + i)).key`
      // must go through the deref path.
      if (_cur.tree->tag(base_node) == node_tag::deref &&
          _cur.tree->tag(_cur.tree->lhs(base_node)) ==
              node_tag::identifier)
        base_node = _cur.tree->lhs(base_node);
      if (!emit_address(base_node, builder, error, base))
        return false;
      auto *struct_type = base.as_struct;
      if (struct_type == nullptr && base.pointee != nullptr &&
          base.pointee->isPointerTy()) {
        // Pointer-field chain (`q.next.v`): load the pointer stored
        // in the field slot and navigate through its pointee struct.
        if (llvm::Type *elem = static_pointee_of(base_node)) {
          if (auto *st = llvm::dyn_cast<llvm::StructType>(elem)) {
            struct_type = st;
            base.ptr = builder.CreateLoad(base.pointee, base.ptr);
          }
        }
      }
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
      } else if (tag == node_tag::cast) {
        // `*(buf as i64*)`: the cast target gives the pointee type.
        const node_id cast_ty = _cur.tree->rhs(target);
        if (_cur.tree->tag(cast_ty) != node_tag::type_pointer) {
          error = "cannot dereference a non-pointer cast";
          return false;
        }
        elem = lower_type_node(_cur.tree->lhs(cast_ty), _env_names,
                               _env_types, error);
        if (elem == nullptr)
          return false;
        ptr = emit_value(target, builder, error);
        if (ptr == nullptr)
          return false;
        if (!ptr->getType()->isPointerTy()) {
          error = "cannot dereference a non-pointer";
          return false;
        }
      } else {
        // Rvalue pointer (`*getp(p)`, `*malloc(4)`): evaluate the
        // pointer expression and take the pointee type recorded
        // from its declared return/cast type when known.
        ptr = emit_value(target, builder, error);
        if (ptr == nullptr)
          return false;
        if (!ptr->getType()->isPointerTy()) {
          error = "cannot dereference a non-pointer";
          return false;
        }
        elem = static_pointee_of(target);
        if (elem == nullptr) {
          error = "cannot determine the element type here; bind the pointer first";
          return false;
        }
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
        create_entry_alloca(elem_ty, builder, "capture");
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
      if (!block_has_terminator(builder.GetInsertBlock()))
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
      if (!block_has_terminator(builder.GetInsertBlock()))
        builder.CreateBr(merge_bb);
    }
    builder.SetInsertPoint(merge_bb);
    return true;
  }

  llvm::Value *emit_error_value(node_id n, llvm::Type *ty,
                                   llvm::IRBuilder<> &builder,
                                   std::string &error) {
    _err_node = n;
    const std::string name(spelling(_cur.tree->main_token(n)));
    const auto code = _error_codes.find(name);
    if (code == _error_codes.end()) {
      error = "unknown error '" + name + "'";
      return nullptr;
    }
    auto *struct_type = llvm::dyn_cast<llvm::StructType>(ty);
    const auto found = struct_type == nullptr
                           ? _error_union_elem.end()
                           : _error_union_elem.find(struct_type);
    if (struct_type == nullptr || found == _error_union_elem.end()) {
      // Bare `error` values are just their codes.
      if (!ty->isIntegerTy(32)) {
        error = "error values need an error-union type";
        return nullptr;
      }
      return llvm::ConstantInt::get(ty, code->second);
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

  // Drain frames [floor..top], innermost frame first, entries in
  // reverse registration order. errdefer entries run only when
  // on_error. Emission sites are per-path (block exit, break,
  // continue, return, try-error landing pad), so frames are never
  // cleared here: exclusive paths each emit their own copy.
  bool emit_deferred_range(llvm::IRBuilder<> &builder, std::size_t floor,
                           bool on_error, std::string &error) {
    for (std::size_t fi = _defer_frames.size(); fi-- > floor;) {
      const auto &frame = _defer_frames[fi];
      for (auto it = frame.rbegin(); it != frame.rend(); ++it) {
        if (it->on_error && !on_error)
          continue;
        if (emit_value(it->expr, builder, error) == nullptr)
          return false;
      }
    }
    return true;
  }

  // Drain every frame (function return / error propagation).
  bool emit_deferred(llvm::IRBuilder<> &builder, bool on_error,
                     std::string &error) {
    return emit_deferred_range(builder, 0, on_error, error);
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
      // Error-value operands always take the error path: branch to a
      // landing pad that drains deferred actions and returns, leaving
      // a fresh (unreachable) continuation block for the caller
      // instead of emitting into the terminated block.
      llvm::BasicBlock *err_bb =
          llvm::BasicBlock::Create(_ctx, "try.err", fn);
      llvm::BasicBlock *ok_bb =
          llvm::BasicBlock::Create(_ctx, "try.ok", fn);
      builder.CreateBr(err_bb);
      builder.SetInsertPoint(err_bb);
      if (!emit_deferred(builder, true, error))
        return nullptr;
      builder.CreateRet(v);
      builder.SetInsertPoint(ok_bb);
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
      value = cast_int(value, struct_type->getElementType(index),
                       field_type_unsigned(struct_type, index),
                       node_unsigned(_cur.tree->lhs(init)), error);
      if (value == nullptr) {
        error += " in field '" + name + "'";
        return nullptr;
      }
      builder.CreateStore(value,
                          builder.CreateStructGEP(struct_type, slot, index));
    }
    return builder.CreateLoad(struct_type, slot, "lit.val");
  }

  // Binary operation on already-emitted operands (shared by
  // emit_value and compound assignment, which preloads the lvalue).
  llvm::Value *emit_binop_values(node_tag op_tag, llvm::Value *lhs,
                                 llvm::Value *rhs, node_id lhs_node,
                                 node_id rhs_node, llvm::IRBuilder<> &builder,
                                 std::string &error) {
      const bool tag_is_add = op_tag == node_tag::add;
      const bool tag_is_sub = op_tag == node_tag::sub;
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
          pnode = lhs_node;
          negate = tag_is_sub;
        } else if (!lhs_ptr && rhs_ptr && tag_is_add) {
          base = rhs;
          index = lhs;
          pnode = rhs_node;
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
        // Widest float: f32 op f32 stays f32 (matches sema).
        llvm::Type *fty =
            (lhs->getType()->isDoubleTy() || rhs->getType()->isDoubleTy())
                ? llvm::Type::getDoubleTy(_ctx)
                : llvm::Type::getFloatTy(_ctx);
        lhs = cast_value(lhs, fty, std::nullopt, node_unsigned(lhs_node),
                         error);
        if (lhs == nullptr)
          return nullptr;
        rhs = cast_value(rhs, fty, std::nullopt, node_unsigned(rhs_node),
                         error);
        if (rhs == nullptr)
          return nullptr;
        switch (op_tag) {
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
      // Promote to the widest operand type (never truncate to LHS) and
      // use unsigned division/remainder for unsigned common types.
      {
        const unsigned lw = lhs->getType()->getIntegerBitWidth();
        const unsigned rw = rhs->getType()->getIntegerBitWidth();
        const std::optional<bool> lu = node_unsigned(lhs_node);
        const std::optional<bool> ru = node_unsigned(rhs_node);
        bool arith_unsigned = false;
        if (lw > rw)
          arith_unsigned = lu.value_or(false);
        else if (rw > lw)
          arith_unsigned = ru.value_or(false);
        else
          arith_unsigned = lu.value_or(false) || ru.value_or(false);
        llvm::Type *common_ty = llvm::Type::getIntNTy(_ctx, std::max(lw, rw));
        lhs = cast_value(lhs, common_ty, arith_unsigned, lu, error);
        if (lhs == nullptr)
          return nullptr;
        rhs = cast_value(rhs, common_ty, arith_unsigned, ru, error);
        if (rhs == nullptr)
          return nullptr;
        switch (op_tag) {
        case node_tag::add:
          return builder.CreateAdd(lhs, rhs);
        case node_tag::sub:
          return builder.CreateSub(lhs, rhs);
        case node_tag::mul:
          return builder.CreateMul(lhs, rhs);
        case node_tag::div:
          return arith_unsigned ? builder.CreateUDiv(lhs, rhs)
                                : builder.CreateSDiv(lhs, rhs);
        default:
          return arith_unsigned ? builder.CreateURem(lhs, rhs)
                                : builder.CreateSRem(lhs, rhs);
        }
      }
  }

  llvm::Value *emit_value(node_id n, llvm::IRBuilder<> &builder,
                          std::string &error) {
    _err_node = n;
    switch (_cur.tree->tag(n)) {
    case node_tag::int_literal: {
      const auto word = spelling_of(n);
      // Shared unsigned parser (pit::sema::parse_unsigned_literal):
      // decimal/0x with '_' separators, full uint64 range. Literals
      // above INT32_MAX emit as i64 bit patterns so u64-range values
      // (3000000000, 2^64-1) survive to narrowing casts, which range-
      // check against the *target* Pit type's signedness. Negative
      // literals are `neg` nodes: -9223372036854775808 is neg of the
      // i64 bit pattern 2^63, which negates back to itself.
      const auto parsed = pit::sema::parse_unsigned_literal(word);
      if (!parsed.has_value()) {
        error = "invalid integer literal";
        return nullptr;
      }
      const std::uint64_t v = *parsed;
      if (v > 2147483647ULL) {
        return llvm::ConstantInt::get(llvm::Type::getInt64Ty(_ctx), v);
      }
      return llvm::ConstantInt::get(llvm::Type::getInt32Ty(_ctx), v);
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
        const auto cst = _const_ints.find(name);
        if (cst != _const_ints.end())
          return llvm::ConstantInt::get(llvm::Type::getInt64Ty(_ctx),
                                        static_cast<std::uint64_t>(cst->second),
                                        true);
        const auto glob = _globals.find(name);
        if (glob != _globals.end())
          return builder.CreateLoad(glob->second->getValueType(),
                                    glob->second, name);
        error = "unknown variable '" + name + "'";
        return nullptr;
      }
      return builder.CreateLoad(slot->slot->getAllocatedType(), slot->slot,
                                name);
    }
    case node_tag::float_literal: {
      // Strip '_' separators and a trailing f/F suffix (the lexer
      // keeps both in the token); the value is f64 like sema infers.
      std::string cleaned;
      for (const char ch : spelling_of(n)) {
        if (ch != '_')
          cleaned += ch;
      }
      if (!cleaned.empty() && (cleaned.back() == 'f' || cleaned.back() == 'F'))
        cleaned.pop_back();
      double v = 0;
      const auto *begin = cleaned.data();
      const auto r = std::from_chars(begin, begin + cleaned.size(), v);
      if (r.ec != std::errc{} || r.ptr != begin + cleaned.size()) {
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
      // Integer comparisons promote both operands to the widest type
      // and pick unsigned predicates when that type is unsigned
      // (Task 12 signedness threading; see node_unsigned).
      llvm::Value *lhs = emit_value(_cur.tree->lhs(n), builder, error);
      if (lhs == nullptr)
        return nullptr;
      llvm::Value *rhs = emit_value(_cur.tree->rhs(n), builder, error);
      if (rhs == nullptr)
        return nullptr;
      // Pointer equality (`p == 0 as u8*`); ordering on pointers is rejected.
      if (lhs->getType()->isPointerTy() && rhs->getType()->isPointerTy()) {
        if (_cur.tree->tag(n) != node_tag::eq &&
            _cur.tree->tag(n) != node_tag::ne) {
          error = "only == and != are supported for pointers";
          return nullptr;
        }
        // Cast to a common pointer type (i8*) for comparison.
        llvm::Type *ptr_ty = llvm::PointerType::getUnqual(_ctx);
        if (lhs->getType() != ptr_ty)
          lhs = builder.CreateBitCast(lhs, ptr_ty);
        if (rhs->getType() != ptr_ty)
          rhs = builder.CreateBitCast(rhs, ptr_ty);
        using llvm::CmpInst;
        return builder.CreateICmp(
            _cur.tree->tag(n) == node_tag::eq ? CmpInst::ICMP_EQ
                                              : CmpInst::ICMP_NE,
            lhs, rhs);
      }
      if (!is_numeric_type(lhs->getType()) ||
          !is_numeric_type(rhs->getType())) {
        error = "comparisons need numbers";
        return nullptr;
      }
      if (is_float_type(lhs->getType()) ||
          is_float_type(rhs->getType())) {
        // Widest float: f32 op f32 stays f32 (matches sema).
        llvm::Type *fty =
            (lhs->getType()->isDoubleTy() || rhs->getType()->isDoubleTy())
                ? llvm::Type::getDoubleTy(_ctx)
                : llvm::Type::getFloatTy(_ctx);
        lhs = cast_value(lhs, fty, std::nullopt, node_unsigned(_cur.tree->lhs(n)),
                         error);
        if (lhs == nullptr)
          return nullptr;
        rhs = cast_value(rhs, fty, std::nullopt, node_unsigned(_cur.tree->rhs(n)),
                         error);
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
      const unsigned lw = lhs->getType()->getIntegerBitWidth();
      const unsigned rw = rhs->getType()->getIntegerBitWidth();
      const std::optional<bool> lu = node_unsigned(_cur.tree->lhs(n));
      const std::optional<bool> ru = node_unsigned(_cur.tree->rhs(n));
      bool cmp_unsigned = false;
      if (lw > rw)
        cmp_unsigned = lu.value_or(false);
      else if (rw > lw)
        cmp_unsigned = ru.value_or(false);
      else
        cmp_unsigned = lu.value_or(false) || ru.value_or(false);
      llvm::Type *common_ty = llvm::Type::getIntNTy(_ctx, std::max(lw, rw));
      lhs = cast_value(lhs, common_ty, cmp_unsigned, lu, error);
      if (lhs == nullptr)
        return nullptr;
      rhs = cast_value(rhs, common_ty, cmp_unsigned, ru, error);
      if (rhs == nullptr)
        return nullptr;
      using llvm::CmpInst;
      switch (_cur.tree->tag(n)) {
      case node_tag::eq:
        return builder.CreateICmp(CmpInst::ICMP_EQ, lhs, rhs);
      case node_tag::ne:
        return builder.CreateICmp(CmpInst::ICMP_NE, lhs, rhs);
      case node_tag::lt:
        return builder.CreateICmp(
            cmp_unsigned ? CmpInst::ICMP_ULT : CmpInst::ICMP_SLT, lhs, rhs);
      case node_tag::le:
        return builder.CreateICmp(
            cmp_unsigned ? CmpInst::ICMP_ULE : CmpInst::ICMP_SLE, lhs, rhs);
      case node_tag::gt:
        return builder.CreateICmp(
            cmp_unsigned ? CmpInst::ICMP_UGT : CmpInst::ICMP_SGT, lhs, rhs);
      default:
        return builder.CreateICmp(
            cmp_unsigned ? CmpInst::ICMP_UGE : CmpInst::ICMP_SGE, lhs, rhs);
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
      // Module qualifier fallback for reads (`libc.STDOUT`).
      if (_cur.tree->tag(_cur.tree->lhs(n)) == node_tag::identifier) {
        const std::string base(
            spelling(_cur.tree->main_token(_cur.tree->lhs(n))));
        if (lookup(base) == nullptr && _structs.find(base) == _structs.end() &&
            _functions.find(base) == _functions.end() &&
            _globals.find(base) == _globals.end() &&
            _const_ints.find(base) == _const_ints.end() &&
            _generic_fns.find(base) == _generic_fns.end()) {
          const std::string field(spelling_of(n));
          const auto cst = _const_ints.find(field);
          if (cst != _const_ints.end())
            return llvm::ConstantInt::get(llvm::Type::getInt64Ty(_ctx),
                                          static_cast<std::uint64_t>(cst->second),
                                          true);
          const auto glob = _globals.find(field);
          if (glob != _globals.end())
            return builder.CreateLoad(glob->second->getValueType(),
                                      glob->second, field);
        }
      }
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
        return cast_value(v, to, type_node_unsigned(_cur.tree->rhs(n)),
                          node_unsigned(_cur.tree->lhs(n)), error);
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
    case node_tag::error_value: {
      _err_node = n;
      const std::string name(spelling_of(n));
      const auto found = _error_codes.find(name);
      if (found == _error_codes.end()) {
        error = "unknown error '" + name + "'";
        return nullptr;
      }
      return llvm::ConstantInt::get(llvm::Type::getInt32Ty(_ctx),
                                    found->second);
    }
    case node_tag::none_literal:
      error = "cannot infer the type of 'none' here";
      return nullptr;
    case node_tag::size_of: {
      _err_node = n;
      llvm::Type *ty = resolve_type(_cur.tree->lhs(n), error);
      if (ty == nullptr || ty->isVoidTy()) {
        error = "cannot take the size of this type";
        return nullptr;
      }
      const llvm::DataLayout &dl = _mod->getDataLayout();
      const uint64_t bytes = dl.getTypeAllocSize(ty);
      return llvm::ConstantInt::get(builtin_type("usize"), bytes);
    }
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
    case node_tag::generic_call:
      return emit_generic_call(n, builder, error);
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
      return emit_binop_values(_cur.tree->tag(n), lhs, rhs,
                               _cur.tree->lhs(n), _cur.tree->rhs(n), builder,
                               error);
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
    // Slice lowering assumes exactly { *T, integer }; validate the
    // layout so a user `slice` struct with another shape is a clean
    // located error instead of an abort or corrupt IR.
    if (struct_type->getNumElements() != 2 ||
        !struct_type->getElementType(0)->isPointerTy() ||
        !struct_type->getElementType(1)->isIntegerTy()) {
      error = "invalid slice layout: expected { *T, integer }";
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
    // Arguments go through emit_arg_value (the method/static-call
    // path): none/error/string-slice specials plus full cast_value
    // conversion (int<->float, f32->f64, T->?T/!T wrapping).
    std::vector<llvm::Value *> args;
    std::uint32_t i = 0;
    for (node_id a : arg_ids) {
      llvm::Value *v = emit_arg_value(a, callee, i, name, builder, error);
      if (v == nullptr)
        return nullptr;
      args.push_back(v);
      ++i;
    }
    return builder.CreateCall(callee, args);
  }

  llvm::Function *get_or_instantiate_generic(
      const std::string &name, const std::vector<llvm::Type *> &type_args,
      std::string &error,
      const std::vector<std::optional<bool>> &arg_unsigneds = {},
      const std::vector<std::string> &arg_labels = {}) {
    std::string mangled = name;
    for (std::size_t i = 0; i < type_args.size(); ++i) {
      mangled += "$";
      if (arg_labels.size() == type_args.size())
        mangled += arg_labels[i];
      else
        mangled += type_label(type_args[i],
                              i < arg_unsigneds.size() ? arg_unsigneds[i]
                                                       : std::nullopt);
    }
    const auto hit = _generic_instances.find(mangled);
    if (hit != _generic_instances.end())
      return hit->second;
    const auto found = _generic_fns.find(name);
    if (found == _generic_fns.end()) {
      error = "call to unknown generic function '" + name + "'";
      return nullptr;
    }
    const generic_fn_entry &entry = found->second;
    if (entry.generic_names.size() != type_args.size()) {
      error = "wrong number of generic arguments for '" + name + "'";
      return nullptr;
    }
    // Lower the signature with generics bound to concrete types.
    std::vector<llvm::Type *> param_tys;
    std::vector<std::optional<bool>> param_unsigneds;
    llvm::Type *ret_ty = nullptr;
    {
      unit_guard guard(*this, entry.unit);
      // Signature generic types must take their signedness/labels
      // from this instantiation's arguments, not the caller's env.
      env_guard sig_env(*this, entry.generic_names, type_args,
                        arg_unsigneds);
      const ast::tree *tree = _cur.tree;
      const auto fe = tree->extra<ast::fn_extra>(tree->lhs_extra(entry.decl));
      for (node_id pm : tree->range<node_id>(fe.params)) {
        llvm::Type *pt = lower_type_node(tree->lhs(pm), entry.generic_names,
                                         type_args, error);
        if (pt == nullptr || pt->isVoidTy()) {
          error += " in generic '" + name + "'";
          return nullptr;
        }
        param_tys.push_back(pt);
        param_unsigneds.push_back(generic_param_unsigned(
            tree->lhs(pm), entry.generic_names, arg_unsigneds));
      }
      if (fe.return_type == node_id::none) {
        ret_ty = llvm::Type::getVoidTy(_ctx);
      } else {
        ret_ty = lower_type_node(fe.return_type, entry.generic_names,
                                 type_args, error);
        if (ret_ty == nullptr) {
          error += " in generic '" + name + "'";
          return nullptr;
        }
      }
    }
    llvm::FunctionType *fn_ty =
        llvm::FunctionType::get(ret_ty, param_tys, /*isVarArg=*/false);
    llvm::Function *fn = llvm::Function::Create(
        fn_ty, llvm::Function::ExternalLinkage, mangled, _mod);
    _generic_instances[mangled] = fn;
    _param_unsigned[fn] = param_unsigneds;
    _generic_queue.push_back(generic_job{fn, entry.unit, entry.decl,
                                         entry.generic_names, type_args,
                                         arg_unsigneds});
    return fn;
  }

  bool emit_generic_body(const generic_job &job, std::string &error) {
    unit_guard guard(*this, job.unit);
    env_guard env(*this, job.env_names, job.env_types, job.env_unsigneds);
    const ast::tree *tree = _cur.tree;
    const auto fe = tree->extra<ast::fn_extra>(tree->lhs_extra(job.decl));
    const std::string name(spelling(tree->main_token(job.decl)));

    llvm::BasicBlock *entry =
        llvm::BasicBlock::Create(_ctx, "entry", job.fn);
    llvm::IRBuilder<> builder(entry);
    _builder_ptr = &builder;
    _cur_ret_ty = job.fn->getReturnType();
    _cur_ret_unsigned = fe.return_type == node_id::none
                            ? std::nullopt
                            : type_node_unsigned(fe.return_type);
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

    const auto body = tree->rhs(job.decl);
    llvm::Type *ret_ty = job.fn->getReturnType();
    _defer_frames.clear();
    if (!emit_block(body, builder, ret_ty, name, error))
      return false;

    if (!block_has_terminator(builder.GetInsertBlock())) {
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

  llvm::Value *emit_generic_call(node_id n, llvm::IRBuilder<> &builder,
                                 std::string &error) {
    _err_node = n;
    const auto callee_node = _cur.tree->lhs(n);
    const auto extra = _cur.tree->extra<ast::generic_call_extra>(
        _cur.tree->rhs_extra(n));
    std::vector<llvm::Type *> type_args;
    std::vector<std::optional<bool>> type_arg_unsigneds;
    std::vector<std::string> type_arg_labels;
    for (node_id tn : _cur.tree->range<node_id>(extra.type_args)) {
      llvm::Type *ty =
          lower_type_node(tn, _env_names, _env_types, error);
      if (ty == nullptr)
        return nullptr;
      type_args.push_back(ty);
      type_arg_unsigneds.push_back(type_node_unsigned(tn));
      type_arg_labels.push_back(type_node_label(tn, _env_names, _env_types));
    }

    // Generic method call (`recv.method<T>(...)`) when the base is a known
    // value/struct/type; otherwise (`mod.f<T>(...)`) it's a free function.
    if (_cur.tree->tag(callee_node) == node_tag::field_access) {
      const node_id base_node = _cur.tree->lhs(callee_node);
      bool base_is_module = false;
      if (_cur.tree->tag(base_node) == node_tag::identifier) {
        const std::string base_name(
            spelling(_cur.tree->main_token(base_node)));
        if (lookup(base_name) == nullptr &&
            _structs.find(base_name) == _structs.end() &&
            _functions.find(base_name) == _functions.end() &&
            _globals.find(base_name) == _globals.end() &&
            _const_ints.find(base_name) == _const_ints.end() &&
            _generic_fns.find(base_name) == _generic_fns.end())
          base_is_module = true;
      }
      if (!base_is_module) {
        const std::string method(
            spelling(_cur.tree->main_token(callee_node)));
        // Materialize receiver (supports rvalues like `make().m<T>()`).
        address receiver;
        std::string rerr;
        llvm::Value *rv = nullptr;
        if (!emit_address(base_node, builder, rerr, receiver)) {
          rv = emit_value(base_node, builder, error);
          if (rv == nullptr)
            return nullptr;
          llvm::Type *rt = rv->getType();
          llvm::AllocaInst *tmp =
              builder.CreateAlloca(rt, nullptr, "recv.tmp");
          builder.CreateStore(rv, tmp);
          receiver = address{
              tmp, rt,
              llvm::dyn_cast<llvm::StructType>(rt)};
          (void)rerr;
        }
        auto *struct_type =
            llvm::dyn_cast<llvm::StructType>(receiver.pointee);
        if (struct_type == nullptr) {
          error = "cannot call method on non-struct value";
          return nullptr;
        }
        // Find the struct's source name via layout.
        std::string struct_name;
        {
          const auto lit = _struct_layouts.find(struct_type);
          if (lit != _struct_layouts.end() &&
              lit->second.entry.unit < _units.size()) {
            unit_guard guard(*this, lit->second.entry.unit);
            struct_name =
                std::string(spelling_of(lit->second.entry.decl));
          }
        }
        if (struct_name.empty()) {
          // Fall back to LLVM name (`pit.<name>` or `pit.<name><...>`).
          std::string full = struct_type->getName().str();
          const std::string prefix = "pit.";
          if (full.rfind(prefix, 0) == 0)
            full = full.substr(prefix.size());
          const auto lt = full.find('<');
          struct_name = lt == std::string::npos ? full : full.substr(0, lt);
        }
        const auto impls = _impls.find(struct_name);
        if (impls == _impls.end()) {
          error = "unknown method '" + method + "' for struct '" +
                  struct_name + "'";
          return nullptr;
        }
        for (const impl_entry &impl : impls->second) {
          if (!impl.generic_names.empty())
            continue; // 1.0: generic impl + generic method unsupported.
          unit_guard guard(*this, impl.unit);
          const ast::tree *tree = _cur.tree;
          const auto iextra =
              tree->extra<ast::impl_extra>(tree->lhs_extra(impl.decl));
          node_id mdecl = node_id::none;
          for (node_id m : tree->range<node_id>(iextra.methods)) {
            if (tree->tag(m) == node_tag::fn_decl &&
                spelling(tree->main_token(m)) == method) {
              mdecl = m;
              break;
            }
          }
          if (mdecl == node_id::none)
            continue;
          const auto fe = tree->extra<ast::fn_extra>(tree->lhs_extra(mdecl));
          std::vector<std::string> mgnames;
          for (node_id g : tree->range<node_id>(fe.generic_params))
            mgnames.push_back(std::string(spelling_of(g)));
          if (mgnames.size() != type_args.size())
            continue;
          // Lower signature with method generics bound.
          std::vector<llvm::Type *> param_tys;
          std::vector<std::optional<bool>> param_unsigneds;
          llvm::Type *ret_ty = nullptr;
          {
            unit_guard guard2(*this, impl.unit);
            env_guard sig_env(*this, mgnames, type_args, type_arg_unsigneds);
            for (node_id pm : tree->range<node_id>(fe.params)) {
              llvm::Type *pt = lower_type_node(tree->lhs(pm), mgnames,
                                               type_args, error);
              if (pt == nullptr || pt->isVoidTy()) {
                error += " in generic method '" + method + "'";
                return nullptr;
              }
              param_tys.push_back(pt);
              param_unsigneds.push_back(generic_param_unsigned(
                  tree->lhs(pm), mgnames, type_arg_unsigneds));
            }
            if (fe.return_type == node_id::none) {
              ret_ty = llvm::Type::getVoidTy(_ctx);
            } else {
              ret_ty = lower_type_node(fe.return_type, mgnames, type_args,
                                       error);
              if (ret_ty == nullptr) {
                error += " in generic method '" + method + "'";
                return nullptr;
              }
            }
          }
          std::string mangled = struct_name + "." + method;
          for (std::size_t i = 0; i < type_args.size(); ++i) {
            mangled += "$";
            if (type_arg_labels.size() == type_args.size())
              mangled += type_arg_labels[i];
            else
              mangled += type_label(
                  type_args[i],
                  i < type_arg_unsigneds.size() ? type_arg_unsigneds[i]
                                                 : std::nullopt);
          }
          const auto hit = _generic_instances.find(mangled);
          llvm::Function *fn = nullptr;
          if (hit != _generic_instances.end()) {
            fn = hit->second;
          } else {
            llvm::FunctionType *fn_ty = llvm::FunctionType::get(
                ret_ty, param_tys, /*isVarArg=*/false);
            fn = llvm::Function::Create(fn_ty,
                                        llvm::Function::ExternalLinkage,
                                        mangled, _mod);
            _generic_instances[mangled] = fn;
            _param_unsigned[fn] = param_unsigneds;
            _generic_queue.push_back(generic_job{fn, impl.unit, mdecl,
                                                 mgnames, type_args,
                                                 type_arg_unsigneds});
          }
          // Emit call with receiver + args.
          const auto arg_ids =
              _cur.tree->range<node_id>(extra.args);
          std::vector<node_id> arg_nodes;
          for (node_id a : arg_ids)
            arg_nodes.push_back(a);
          if (arg_nodes.size() + 1 != fn->arg_size()) {
            error = "wrong number of arguments in call to '" + method + "'";
            return nullptr;
          }
          std::vector<llvm::Value *> call_args;
          llvm::Type *first_ty =
              fn->getFunctionType()->getParamType(0);
          if (first_ty->isPointerTy()) {
            call_args.push_back(receiver.ptr);
          } else {
            call_args.push_back(
                builder.CreateLoad(receiver.pointee, receiver.ptr));
          }
          for (std::size_t i = 0; i < arg_nodes.size(); ++i) {
            llvm::Value *v = emit_arg_value(arg_nodes[i], fn,
                                            static_cast<std::uint32_t>(i + 1),
                                            method, builder, error);
            if (v == nullptr)
              return nullptr;
            call_args.push_back(v);
          }
          return builder.CreateCall(fn, call_args);
        }
        error = "unknown generic method '" + method + "' for struct '" +
                struct_name + "'";
        return nullptr;
      }
    }

    std::string name;
    if (_cur.tree->tag(callee_node) == node_tag::field_access) {
      name = std::string(spelling(_cur.tree->main_token(callee_node)));
    } else {
      name = std::string(spelling_of(callee_node));
    }
    if (name.empty()) {
      error = "generic call is missing a function name";
      return nullptr;
    }
    llvm::Function *callee = get_or_instantiate_generic(
        name, type_args, error, type_arg_unsigneds, type_arg_labels);
    if (callee == nullptr)
      return nullptr;
    const auto arg_ids = _cur.tree->range<node_id>(extra.args);
    if (arg_ids.size() != callee->arg_size()) {
      error = "wrong number of arguments in call to '" + name + "'";
      return nullptr;
    }
    std::vector<llvm::Value *> args;
    std::uint32_t i = 0;
    for (node_id a : arg_ids) {
      llvm::Value *v = emit_arg_value(a, callee, i, name, builder, error);
      if (v == nullptr)
        return nullptr;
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
    const llvm::Triple triple(llvm::sys::getDefaultTargetTriple());
    mod->setTargetTriple(triple);
    // Real native datalayout from the host target machine, mirroring the
    // wasm branch above: an empty layout computes struct sizes without
    // ABI padding (@size_of(P{u8, i64}) was 12 instead of 16).
    llvm::InitializeNativeTarget();
    std::string tm_error;
    const llvm::Target *target =
        llvm::TargetRegistry::lookupTarget(triple, tm_error);
    if (target != nullptr) {
      const llvm::TargetOptions options;
      std::unique_ptr<llvm::TargetMachine> tm(
          target->createTargetMachine(triple, llvm::sys::getHostCPUName(),
                                      {}, options, std::nullopt));
      if (tm)
        mod->setDataLayout(tm->createDataLayout());
    }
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
