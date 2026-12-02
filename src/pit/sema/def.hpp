#pragma once

#include "pit/ast/node.hpp"
#include <pit/sema/file_id.hpp>
#include <pit/sema/name.hpp>
#include <pit/sema/type.hpp>

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace pit::sema {

enum class def_kind : std::uint8_t {
  fn,
  extern_fn,
  struct_,
  impl_,
  field,
  const_,
  static_,
  type_alias,
  error_name,
  param,
  local,
  generic_param,
  module,
};

enum class def_state : std::uint8_t {
  unresolved,
  resolving,
  resolved,
};

struct def {
  def_kind kind{def_kind::module};
  def_state state{def_state::unresolved};
  bool is_public{false};

  name_id name{name_id::none};
  ast::token_id name_token{ast::token_id::none};

  file_id file{file_id::none};
  ast::node_id decl{ast::node_id::none};

  type_id type{type_id::invalid};
  def_id parent{def_id::none};
  std::uint32_t index{0};

  def_id first_child{def_id::none};
  std::uint32_t child_count{0};
  def_id first_generic{def_id::none};
  std::uint32_t generic_count{0};

  // Set for impl methods at resolve time (needs the defining file's tree).
  // True when the first parameter is a receiver (`self` / `self: T*`).
  bool takes_receiver{false};
};

class def_table {
public:
  def_table() {
    _defs.emplace_back(); // id = 0 reserved as none
  }

  def_table(const def_table &) = delete;
  def_table &operator=(const def_table &) = delete;

  def_id add(const def &d) {
    const auto id = static_cast<def_id>(_defs.size());
    _defs.push_back(d);
    return id;
  }

  def &get(def_id id) {
    assert(valid(id));
    return _defs[static_cast<std::size_t>(id)];
  }

  const def &get(def_id id) const {
    assert(valid(id));
    return _defs[static_cast<std::size_t>(id)];
  }

  bool valid(def_id id) const {
    const auto i = static_cast<std::size_t>(id);
    return i != 0 && i < _defs.size();
  }

  std::span<const def> slice(def_id first, std::uint32_t count) const {
    if (count == 0)
      return {};

    const auto i = static_cast<std::size_t>(first);
    assert(i != 0 && i + count <= _defs.size());
    return {_defs.data() + i, count};
  }

  std::size_t size() const { return _defs.size() - 1; }

  static constexpr def_id first_id() { return static_cast<def_id>(1); }
  def_id end_id() const { return static_cast<def_id>(_defs.size()); }

private:
  std::vector<def> _defs;
};

} // namespace pit::sema
