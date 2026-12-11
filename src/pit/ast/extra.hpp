#pragma once

#include <pit/ast/node.hpp>

#include <cstdint>
#include <type_traits>

namespace pit::ast {

struct fn_extra {
  sub_range generic_params;
  sub_range params;
  node_id return_type;
  sub_range attributes;
  // Byte range of the preceding doc-comment block in the unit's source
  // text (0/0 = none); rendered by consumers, not interpreted here.
  std::uint32_t doc_begin;
  std::uint32_t doc_end;
};

struct struct_extra {
  sub_range generic_params;
  sub_range fields;
  sub_range attributes;
  std::uint32_t doc_begin;
  std::uint32_t doc_end;
};

struct impl_extra {
  sub_range generic_params;
  node_id target_type;
  sub_range methods;
};

struct import_extra {
  sub_range path;
  sub_range selected;
};

struct if_extra {
  token_id capture;
  node_id then_block;
  node_id else_block;
};

struct catch_extra {
  token_id capture;
  node_id handler;
};

struct for_extra {
  node_id cond;
  node_id step;
  node_id body;
};

struct while_extra {
  token_id capture;
  node_id body;
};

struct call_extra {
  sub_range args;
};

struct generic_call_extra {
  sub_range type_args;
  sub_range args;
};

static_assert(std::is_trivially_copyable_v<fn_extra> &&
              sizeof(fn_extra) % 4 == 0);
static_assert(std::is_trivially_copyable_v<struct_extra> &&
              sizeof(struct_extra) % 4 == 0);
static_assert(std::is_trivially_copyable_v<impl_extra> &&
              sizeof(impl_extra) % 4 == 0);
static_assert(std::is_trivially_copyable_v<import_extra> &&
              sizeof(import_extra) % 4 == 0);
static_assert(std::is_trivially_copyable_v<if_extra> &&
              sizeof(if_extra) % 4 == 0);
static_assert(std::is_trivially_copyable_v<catch_extra> &&
              sizeof(catch_extra) % 4 == 0);
static_assert(std::is_trivially_copyable_v<for_extra> &&
              sizeof(for_extra) % 4 == 0);
static_assert(std::is_trivially_copyable_v<while_extra> &&
              sizeof(while_extra) % 4 == 0);
static_assert(std::is_trivially_copyable_v<call_extra> &&
              sizeof(call_extra) % 4 == 0);
static_assert(std::is_trivially_copyable_v<generic_call_extra> &&
              sizeof(generic_call_extra) % 4 == 0);

} // namespace pit::ast
