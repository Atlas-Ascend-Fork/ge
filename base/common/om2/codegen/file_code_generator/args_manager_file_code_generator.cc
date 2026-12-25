/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "common/om2/codegen/file_code_generator/args_manager_file_code_generator.h"

#include <limits>

namespace ge {
ArgsManagerFileCodeGenerator::ArgsManagerFileCodeGenerator(AstBuildContext &ast)
    : CodeGeneratorBase(ast),
      args_sizes_(ast_.Var("std::array<int64_t,  static_cast<size_t>(3)>", "args_sizes_")),
      args_types_(ast_.Var("std::array<int64_t,  static_cast<size_t>(3)>", "args_types_")),
      args_info_(ast_.Var("std::vector<ArgsInfo>", "args_info_")),
      host_args_(ast_.Var("std::vector<uint8_t>", "host_args_")),
      dev_args_(ast_.Var("void *", "dev_args_")),
      refreshable_fm_index_to_allocation_ids_(
          ast_.Var("std::vector<uint32_t>", "refreshable_fm_index_to_allocation_ids_")),
      input_index_to_allocation_ids_(ast_.Var("std::vector<uint32_t>", "input_index_to_allocation_ids_")),
      output_index_to_allocation_ids_(ast_.Var("std::vector<uint32_t>", "output_index_to_allocation_ids_")),
      allocation_ids_to_model_args_refresh_infos_addr_all_(ast_.Var(
          "std::vector<std::vector<ArgsRefreshInfo>>", "allocation_ids_to_model_args_refresh_infos_addr_all_")),
      active_base_init_offsets_(ast_.Var("std::vector<uint64_t>", "active_base_init_offsets_")),
      allocation_ids_to_active_base_addr_all_(
          ast_.Var("std::vector<uintptr_t>", "allocation_ids_to_active_base_addr_all_")),
      reserved_segments_(ast_.Var("std::array<ReservedSegmentRuntime, static_cast<size_t>(3)>", "reserved_segments_")) {
}

MethodDef *ArgsManagerFileCodeGenerator::BuildInitMethod(const Om2CodegenModel &codegen_model) {
  std::vector<Arg> args_size_items;
  std::vector<Arg> args_type_items;
  std::vector<Arg> args_info_items;
  std::vector<Arg> input_index_to_allocation_ids_items;
  std::vector<Arg> output_index_to_allocation_ids_items;
  std::vector<Arg> refreshable_fm_index_to_allocation_ids_items;
  std::vector<Arg> allocation_ids_to_model_args_refresh_infos_items;
  std::vector<Arg> reserved_segment_items;
  BuildInitArgsItems(codegen_model, args_size_items, args_type_items, args_info_items);
  BuildInitAllocationItems(codegen_model, input_index_to_allocation_ids_items, output_index_to_allocation_ids_items,
                           refreshable_fm_index_to_allocation_ids_items,
                           allocation_ids_to_model_args_refresh_infos_items);
  BuildInitReservedSegmentItems(codegen_model, reserved_segment_items);

  return ast_.DefineMethod(
      "Om2ArgsTable", "Init", {}, "aclError",
      BuildInitMethodBody(codegen_model, args_size_items, args_type_items, args_info_items,
                          input_index_to_allocation_ids_items, output_index_to_allocation_ids_items,
                          refreshable_fm_index_to_allocation_ids_items,
                          allocation_ids_to_model_args_refresh_infos_items, reserved_segment_items));
}

std::vector<BodyItem> ArgsManagerFileCodeGenerator::BuildInitMethodBody(
    const Om2CodegenModel &codegen_model, const std::vector<Arg> &args_size_items,
    const std::vector<Arg> &args_type_items, const std::vector<Arg> &args_info_items,
    const std::vector<Arg> &input_index_to_allocation_ids_items,
    const std::vector<Arg> &output_index_to_allocation_ids_items,
    const std::vector<Arg> &refreshable_fm_index_to_allocation_ids_items,
    const std::vector<Arg> &allocation_ids_to_model_args_refresh_infos_items,
    const std::vector<Arg> &reserved_segment_items) {
  auto i = ast_.Var("size_t", "i");
  std::vector<Arg> active_base_init_offsets_items;
  active_base_init_offsets_items.reserve(codegen_model.args_table.allocation_base_offsets.size());
  for (const auto offset : codegen_model.args_table.allocation_base_offsets) {
    if (offset > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
      active_base_init_offsets_items.push_back(Arg(std::to_string(offset) + "ULL"));
    } else {
      active_base_init_offsets_items.push_back(ast_.ULong(offset));
    }
  }
  // 含 Callback 任务时主 args 块按"普通区 + reserved 段"整块申请。args_sizes_ 语义保持
  // "普通区长度"不变，reserved 段容量只经 reserved_segments_[i].total_size 表达。
  const bool has_reserved = codegen_model.args_table.has_reserved_args_table;
  ExprRef alloc_size = args_sizes_[i];
  if (has_reserved) {
    alloc_size = args_sizes_[i] + reserved_segments_[i].Attr("total_size");
  }
  std::vector<BodyItem> body = {
      ast_.Assign(args_sizes_, args_size_items),
      ast_.Assign(args_types_, args_type_items),
  };
  if (has_reserved) {
    // reserved 段描述必须在分配循环之前赋值：分配总量依赖 total_size
    body.push_back(ast_.Assign(reserved_segments_, reserved_segment_items));
  }
  body.push_back(ast_.For(
      ast_.VarDecl(i, 0), i < args_sizes_.Size(), ast_.PostInc(i),
      {
          ast_.If(alloc_size > 0,
                  {
                      host_args_[i].Clear(),
                      host_args_[i].Resize(alloc_size),
                      ChkStatus(AclrtMallocHelper(dev_args_[i].Addr(), alloc_size, args_types_[i], GE_MODULE_NAME_U16)),
                  }),
      }));
  body.push_back(ast_.Assign(args_info_, args_info_items));

  const std::vector<BodyItem> tail = {
      refreshable_fm_index_to_allocation_ids_.Clear(),
      refreshable_fm_index_to_allocation_ids_.Resize(
          codegen_model.args_table.refreshable_fm_index_and_allocation_ids.size()),
      ast_.Assign(refreshable_fm_index_to_allocation_ids_, refreshable_fm_index_to_allocation_ids_items),

      input_index_to_allocation_ids_.Clear(),
      input_index_to_allocation_ids_.Resize(codegen_model.args_table.input_index_to_allocation_ids.size()),
      ast_.Assign(input_index_to_allocation_ids_, input_index_to_allocation_ids_items),

      output_index_to_allocation_ids_.Clear(),
      output_index_to_allocation_ids_.Resize(codegen_model.args_table.output_index_to_allocation_ids.size()),
      ast_.Assign(output_index_to_allocation_ids_, output_index_to_allocation_ids_items),

      allocation_ids_to_model_args_refresh_infos_addr_all_.Clear(),
      allocation_ids_to_model_args_refresh_infos_addr_all_.Resize(
          codegen_model.args_table.allocation_ids_to_model_args_refresh_infos_addr_all_semantic.size()),
      ast_.Assign(allocation_ids_to_model_args_refresh_infos_addr_all_,
                  allocation_ids_to_model_args_refresh_infos_items),

      active_base_init_offsets_.Clear(),
      active_base_init_offsets_.Resize(codegen_model.args_table.allocation_base_offsets.size()),
      ast_.Assign(active_base_init_offsets_, active_base_init_offsets_items),
      allocation_ids_to_active_base_addr_all_.Clear(),
      allocation_ids_to_active_base_addr_all_.Resize(codegen_model.args_table.allocation_base_offsets.size()),
      //
      ast_.Return("ACL_SUCCESS"),
  };
  (void)body.insert(body.end(), tail.begin(), tail.end());
  return body;
}

void ArgsManagerFileCodeGenerator::BuildInitArgsItems(const Om2CodegenModel &codegen_model,
                                                      std::vector<Arg> &args_size_items,
                                                      std::vector<Arg> &args_type_items,
                                                      std::vector<Arg> &args_info_items) const {
  args_size_items.reserve(codegen_model.args_table.model_args_semantic.size());
  args_type_items.reserve(codegen_model.args_table.model_args_semantic.size());
  std::vector<Arg> args_size_temp_items;
  std::vector<Arg> args_placement_temp_items;
  for (const auto &model_arg : codegen_model.args_table.model_args_semantic) {
    args_size_temp_items.push_back(model_arg.len);
    if (model_arg.placement == om2::ArgsPlacement::kArgsPlacementTs) {
      args_placement_temp_items.push_back(RT_MEMORY_TS);
    } else if (model_arg.placement == om2::ArgsPlacement::kArgsPlacementHostSvm) {
      args_placement_temp_items.push_back(RT_MEMORY_HOST_SVM);
    } else {
      args_placement_temp_items.push_back(RT_MEMORY_HBM);
    }
  }
  args_size_items.push_back(args_size_temp_items);
  args_type_items.push_back(args_placement_temp_items);

  args_info_items.reserve(codegen_model.args_table.entries.size());
  for (const auto &entry : codegen_model.args_table.entries) {
    args_info_items.push_back(
        {GetHostArgAddr(entry.host_offset, 0), GetDevArgAddr(entry.host_offset, 0), entry.args_size});
  }
}

void ArgsManagerFileCodeGenerator::BuildInitAllocationItems(
    const Om2CodegenModel &codegen_model, std::vector<Arg> &input_index_to_allocation_ids_items,
    std::vector<Arg> &output_index_to_allocation_ids_items,
    std::vector<Arg> &refreshable_fm_index_to_allocation_ids_items,
    std::vector<Arg> &allocation_ids_to_model_args_refresh_infos_items) const {
  for (const auto &entry : codegen_model.args_table.input_index_to_allocation_ids) {
    input_index_to_allocation_ids_items.push_back(entry);
  }
  for (const auto &entry : codegen_model.args_table.output_index_to_allocation_ids) {
    output_index_to_allocation_ids_items.push_back(entry);
  }
  for (const auto &entry : codegen_model.args_table.refreshable_fm_index_and_allocation_ids) {
    refreshable_fm_index_to_allocation_ids_items.push_back(entry.second);
  }
  for (const auto &entry : codegen_model.args_table.allocation_ids_to_model_args_refresh_infos_addr_all_semantic) {
    std::vector<Arg> temp_items;
    temp_items.reserve(entry.size());
    for (const auto &entry2 : entry) {
      const auto to_u64_literal = [](const uint64_t value) {
        if (value > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
          return Arg(std::to_string(value) + "ULL");
        }
        return Arg(value);
      };
      temp_items.push_back({to_u64_literal(entry2.base_args_offset), to_u64_literal(entry2.offset),
                            static_cast<int32_t>(entry2.placement)});
    }
    allocation_ids_to_model_args_refresh_infos_items.push_back(temp_items);
  }
}

MethodDef *ArgsManagerFileCodeGenerator::BuildDestructor() {
  auto i = ast_.Var("size_t", "i");
  return ast_.DefineMethod("Om2ArgsTable", "~Om2ArgsTable", {}, "",
                           {
                               ast_.For(ast_.VarDecl(i, 0), i < args_sizes_.Size(), ast_.PostInc(i),
                                        {
                                            ast_.If(dev_args_[i] != nullptr, {AclrtFree(dev_args_[i])}),
                                        }),

                           });
}

MethodDef *ArgsManagerFileCodeGenerator::BuildGetArgsInfoMethod() {
  auto index = ast_.Var("size_t", "index");
  return ast_.DefineMethod("Om2ArgsTable", "GetArgsInfo", {index}, "ArgsInfo *",
                           {
                               ast_.If(index >= args_info_.Size(), {ast_.Return(nullptr)}),
                               ast_.Return(args_info_[index].Addr()),
                           });
}

MethodDef *ArgsManagerFileCodeGenerator::BuildGetDevArgAddrMethod() const {
  auto offset = ast_.Var("size_t", "offset");
  auto args_type = ast_.Var("int32_t", "args_type");
  return ast_.DefineMethod("Om2ArgsTable", "GetDevArgAddr", {offset, args_type}, "void *",
                           {
                               ast_.If(offset >= args_sizes_[args_type], {ast_.Return(nullptr)}),
                               ast_.Return(GetAddr(dev_args_[args_type], offset)),
                           });
}

MethodDef *ArgsManagerFileCodeGenerator::BuildGetHostArgAddrMethod() const {
  auto offset = ast_.Var("size_t", "offset");
  auto args_type = ast_.Var("int32_t", "args_type");
  return ast_.DefineMethod("Om2ArgsTable", "GetHostArgAddr", {offset, args_type}, "void *",
                           {
                               ast_.If(offset >= args_sizes_[args_type], {ast_.Return(nullptr)}),
                               ast_.Return(GetAddr(host_args_[args_type].Data(), offset)),
                           });
}

MethodDef *ArgsManagerFileCodeGenerator::BuildRefreshMapFeatureMethod() {
  auto base_addr = ast_.Var("const uintptr_t", "base_addr");
  auto allocation_id = ast_.Var("const auto&", "allocation_id");
  auto infos = ast_.Var("const auto&", "infos");
  auto info = ast_.Var("const auto&", "info");
  auto base_ptr = ast_.Var("const uint8_t*", "base_ptr");
  auto target_addr = ast_.Var("const uint8_t*", "target_addr");
  auto host_addr = ast_.Var("void *", "host_addr");

  return ast_.DefineMethod(
      "Om2ArgsTable", "RefreshFeatureMap", {base_addr}, "aclError",
      {
          ast_.RangeFor(
              allocation_id, refreshable_fm_index_to_allocation_ids_,
              {
                  BodyItem(ast_.VarDecl(infos, allocation_ids_to_model_args_refresh_infos_addr_all_.At(allocation_id))),
                  BodyItem(ast_.Assign(allocation_ids_to_active_base_addr_all_[allocation_id], base_addr)),
                  BodyItem(ast_.VarDecl(base_ptr, ast_.ReinterpretCast("const uint8_t*", base_addr))),
                  BodyItem(ast_.RangeFor(
                      info, infos,
                      {
                          BodyItem(ast_.VarDecl(
                              host_addr, GetAddr(host_args_[info.Attr("args_type")].Data(), info.Attr("args_offset")))),
                          BodyItem(ast_.VarDecl(target_addr, base_ptr + info.Attr("offset"))),
                          BodyItem(MemcpyS(host_addr, ast_.Sizeof(target_addr), target_addr.Addr(),
                                           ast_.Sizeof(target_addr))),
                      })),
              }),
          ast_.Return("ACL_SUCCESS"),
      });
}

MethodDef *ArgsManagerFileCodeGenerator::BuildUpdateHostArgsMethod() {
  auto type = ast_.Var("int32_t", "type");
  auto index = ast_.Var("size_t", "index");
  auto addr = ast_.Var("const uintptr_t", "addr");
  auto host_addr = ast_.Var("void *", "host_addr");

  auto allocation_id = ast_.Var("int32_t", "allocation_id");
  auto infos = ast_.Var("const auto&", "infos");
  auto info = ast_.Var("const auto&", "info");
  auto base_ptr = ast_.Var("const uint8_t*", "base_ptr");
  auto target_addr = ast_.Var("const uint8_t*", "target_addr");

  return ast_.DefineMethod(
      "Om2ArgsTable", "UpdateHostArgs", {type, index, addr}, "aclError",
      {
          ast_.If(
              type == 0,
              {
                  ast_.VarDecl(allocation_id, input_index_to_allocation_ids_.At(index)),
                  ast_.VarDecl(infos, allocation_ids_to_model_args_refresh_infos_addr_all_.At(allocation_id)),
                  ast_.Assign(allocation_ids_to_active_base_addr_all_[allocation_id], addr),
                  ast_.VarDecl(base_ptr, ast_.ReinterpretCast("const uint8_t*", addr)),
                  ast_.RangeFor(info, infos,
                                {
                                    BodyItem(ast_.VarDecl(host_addr, GetAddr(host_args_[info.Attr("args_type")].Data(),
                                                                             info.Attr("args_offset")))),
                                    BodyItem(ast_.VarDecl(target_addr, base_ptr + info.Attr("offset"))),
                                    BodyItem(MemcpyS(host_addr, ast_.Sizeof(target_addr), target_addr.Addr(),
                                                     ast_.Sizeof(target_addr))),
                                }),
              }),
          ast_.If(
              type == 1,
              {
                  ast_.VarDecl(allocation_id, output_index_to_allocation_ids_.At(index)),
                  ast_.VarDecl(infos, allocation_ids_to_model_args_refresh_infos_addr_all_.At(allocation_id)),
                  ast_.Assign(allocation_ids_to_active_base_addr_all_[allocation_id], addr),
                  ast_.VarDecl(base_ptr, ast_.ReinterpretCast("const uint8_t*", addr)),
                  ast_.RangeFor(info, infos,
                                {
                                    BodyItem(ast_.VarDecl(host_addr, GetAddr(host_args_[info.Attr("args_type")].Data(),
                                                                             info.Attr("args_offset")))),
                                    BodyItem(ast_.VarDecl(target_addr, base_ptr + info.Attr("offset"))),
                                    BodyItem(MemcpyS(host_addr, ast_.Sizeof(target_addr), target_addr.Addr(),
                                                     ast_.Sizeof(target_addr))),
                                }),
              }),
          ast_.Return("ACL_SUCCESS"),
      });
}

MethodDef *ArgsManagerFileCodeGenerator::BuildResolveActiveBasesMethod() const {
  auto total_dev_mem_ptr = ast_.Var("void *", "total_dev_mem_ptr");
  auto i = ast_.Var("size_t", "i");
  return ast_.DefineMethod(
      "Om2ArgsTable", "ResolveActiveBases", {total_dev_mem_ptr}, "aclError",
      {
          ast_.For(ast_.VarDecl(i, 0), i < allocation_ids_to_active_base_addr_all_.Size(), ast_.PostInc(i),
                   {
                       ast_.Assign(allocation_ids_to_active_base_addr_all_[i],
                                   ast_.ReinterpretCast("uintptr_t", total_dev_mem_ptr) + active_base_init_offsets_[i]),
                   }),
          ast_.Return("ACL_SUCCESS"),
      });
}

MethodDef *ArgsManagerFileCodeGenerator::BuildResolveActiveSrcMethod() const {
  auto allocation_id = ast_.Var("size_t", "allocation_id");
  auto offset = ast_.Var("uint64_t", "offset");
  return ast_.DefineMethod(
      "Om2ArgsTable", "ResolveActiveSrc", {allocation_id, offset}, "void *",
      {
          ast_.If(allocation_id >= allocation_ids_to_active_base_addr_all_.Size(),
                  {
                      ast_.Call("OM2_LOGE", {ast_.Str("active base id %zu is out of range %zu"), allocation_id,
                                             allocation_ids_to_active_base_addr_all_.Size()}),
                      ast_.Return(nullptr),
                  }),
          ast_.Return(ast_.ReinterpretCast("void *", allocation_ids_to_active_base_addr_all_[allocation_id] + offset)),
      });
}

MethodDef *ArgsManagerFileCodeGenerator::BuildCopyArgsToDeviceMethod(const Om2CodegenModel &codegen_model) const {
  auto i = ast_.Var("size_t", "i");
  std::vector<BodyItem> copy_body;
  if (!codegen_model.is_need_va2pa) {
    (void)copy_body.emplace_back(ast_.IgnoreOutput(ast_.Var("(void)", "stream")));
    (void)copy_body.emplace_back(ast_.IgnoreOutput(ast_.Var("(void)", "is_async")));
  }

  // 含 Callback 任务时，上传范围为"普通区 + reserved 段已用部分"。reserved 段已用长度不新增缓存
  // 字段，每槽现算 current_offset（bump 游标，加载期起只增不减）。目标块上限为整块申请长度。
  // current_offset 是相对主块起点的绝对偏移（初值 = start_offset = 普通区长度，已含 built_in），
  // 故上传长度即 current_offset 本身，不可再加 args_sizes_[i]（否则重复计入普通区）。
  const bool has_reserved = codegen_model.args_table.has_reserved_args_table;
  ExprRef block_len = args_sizes_[i];
  ExprRef upload_len = args_sizes_[i];
  if (has_reserved) {
    block_len = args_sizes_[i] + reserved_segments_[i].Attr("total_size");
    upload_len = reserved_segments_[i].Attr("current_offset");
  }

  std::vector<BodyItem> copy_args_body = {
      ChkStatus(AclrtMemcpy(dev_args_[i], block_len, host_args_[i].Data(), upload_len, "ACL_MEMCPY_HOST_TO_DEVICE")),
  };
  if (codegen_model.is_need_va2pa) {
    (void)copy_args_body.emplace_back(
        ChkStatus(RtDevVA2PA(ast_.Call("PtrToValue", {dev_args_[i]}), upload_len, ast_.Var("void *", "stream"),
                             ast_.Var("bool", "is_async"))));
  }
  const std::vector<BodyItem> empty_body;
  (void)copy_body.emplace_back(ast_.For(ast_.VarDecl(i, 0), i < args_sizes_.Size(), ast_.PostInc(i),
                                        {ast_.If(upload_len > 0, copy_args_body, empty_body)}));
  (void)copy_body.emplace_back(ast_.Return("ACL_SUCCESS"));
  return ast_.DefineMethod("Om2ArgsTable", "CopyArgsToDevice",
                           {ast_.Var("void *", "stream"), ast_.Var("bool", "is_async")}, "aclError", copy_body);
}

void ArgsManagerFileCodeGenerator::BuildInitReservedSegmentItems(const Om2CodegenModel &codegen_model,
                                                                 std::vector<Arg> &reserved_items) const {
  if (!codegen_model.args_table.has_reserved_args_table) {
    return;
  }
  // 与 args_sizes_/args_types_ 同序：均按 model_args_semantic 的插入序，故存储槽下标天然对齐。
  std::vector<Arg> segment_items;
  segment_items.reserve(codegen_model.args_table.model_args_semantic.size());
  for (const auto &model_arg : codegen_model.args_table.model_args_semantic) {
    // current_offset 是加载期起的 bump 游标，与 start_offset/total_size 同为相对主块起点的
    // 绝对偏移，故初值 = start_offset（= 普通区长度），与 AllocateArgsBuffer 的
    // "current_offset >= start_offset" 守卫及 CopyArgsToDevice 的上传口径一致。
    segment_items.push_back(
        ast_.DesignatedInit({{"start_offset", static_cast<int64_t>(model_arg.reserved_start_offset)},
                             {"total_size", static_cast<int64_t>(model_arg.reserved_total_size)},
                             {"current_offset", static_cast<int64_t>(model_arg.reserved_start_offset)}},
                            true));
  }
  reserved_items.push_back(segment_items);
}

MethodDef *ArgsManagerFileCodeGenerator::BuildAllocateArgsBufferMethod() const {
  auto size = ast_.Var("size_t", "size");
  auto args_type = ast_.Var("int32_t", "args_type");
  auto result = ast_.Var("ArgsInfo &", "result");
  auto seg = ast_.Var("auto &", "seg");
  auto capacity = ast_.Var("const size_t", "capacity");
  auto begin = ast_.Var("const uint64_t", "begin");

  // 单级 reserved bump 分配：请求不拆分、不对齐、不搬迁。槽通用（按 args_type 索引），
  // 首期适配层恒传 HBM 槽。出参用既有 ArgsInfo，与桥接层 GertOm2ArgsAllocFunc 的两个 void **
  // 签名不同，转换由适配层负责。
  return ast_.DefineMethod(
      "Om2ArgsTable", "AllocateArgsBuffer", {size, args_type, result}, "aclError",
      {
          ast_.Assign(result, ast_.InitList({ast_.Var("", "nullptr"), ast_.Var("", "nullptr"), ast_.UInt(0)}, true)),
          ast_.If((args_type < 0) || (args_type >= ast_.CCast("int32_t", reserved_segments_.Size())),
                  {
                      ast_.Call("OM2_LOGE", {ast_.Str("[OM2] AllocateArgsBuffer: invalid args_type %d"), args_type}),
                      ast_.Return("ACL_ERROR_INVALID_PARAM"),
                  }),
          ast_.VarDecl(seg, reserved_segments_[ast_.CCast("size_t", args_type)]),
          ast_.VarDecl(capacity, host_args_[ast_.CCast("size_t", args_type)].Size()),
          // 不变量：reserved 段必须落在已申请的 host 块内。构建期按 built_in + reserved 整块申请，
          // 二者若不一致说明容量申报与分配路径出现分歧，此处响亮失败而非越界写。
          ast_.If((seg.Attr("start_offset") + seg.Attr("total_size")) > capacity,
                  {
                      ast_.Call("OM2_LOGE",
                                {ast_.Str("[OM2] AllocateArgsBuffer: reserved segment out of block, args_type=%d, "
                                          "start=%lu, total=%lu, capacity=%zu"),
                                 args_type, seg.Attr("start_offset"), seg.Attr("total_size"), capacity}),
                      ast_.Return("ACL_ERROR_FAILURE"),
                  }),
          // 游标与容量同为相对主块起点的绝对偏移口径，故剩余量须扣除 start_offset
          ast_.If((seg.Attr("current_offset") < seg.Attr("start_offset")) ||
                      (size > (seg.Attr("start_offset") + seg.Attr("total_size") - seg.Attr("current_offset"))),
                  {
                      ast_.Call("OM2_LOGE",
                                {ast_.Str("[OM2] AllocateArgsBuffer: reserved exhausted, args_type=%d, request=%zu, "
                                          "used=%lu, total=%lu"),
                                 args_type, size, seg.Attr("current_offset"), seg.Attr("total_size")}),
                      ast_.Return("ACL_ERROR_FAILURE"),
                  }),
          ast_.VarDecl(begin, seg.Attr("current_offset")),
          ast_.Assign(result.Attr("host_addr"), GetAddr(host_args_[ast_.CCast("size_t", args_type)].Data(), begin)),
          ast_.Assign(result.Attr("dev_addr"), GetAddr(dev_args_[ast_.CCast("size_t", args_type)], begin)),
          ast_.Assign(result.Attr("size"), size),
          ast_.Assign(seg.Attr("current_offset"), begin + size),
          ast_.Return("ACL_SUCCESS"),
      });
}

ExprRef ArgsManagerFileCodeGenerator::GetHostArgAddr(Arg offset, Arg args_type) const {
  return ast_.Call("GetHostArgAddr", {offset, args_type});
}

ExprRef ArgsManagerFileCodeGenerator::GetDevArgAddr(Arg offset, Arg args_type) const {
  return ast_.Call("GetDevArgAddr", {offset, args_type});
}
}  // namespace ge
