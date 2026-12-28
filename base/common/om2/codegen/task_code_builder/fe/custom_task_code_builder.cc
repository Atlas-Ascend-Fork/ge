/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "custom_task_code_builder.h"
#include "common/om2/codegen/om2_codegen_utils.h"
#include "common/om2/codegen/om2_model_utils.h"
#include "common/om2/codegen/task_code_builder_factory.h"
#include "common/om2/codegen/task_code_builder/task_code_builder_util.h"
#include "common/om2/codegen/task_args_manager/om2_model_args_manager.h"
#include "common/om2/codegen/task_args_manager/om2_model_args_utils.h"
#include "opskernel/ops_kernel_info_types.h"
#include "graph/utils/args_format_desc_utils.h"
#include "graph/utils/op_desc_utils.h"
#include "graph/utils/attr_utils.h"
#include "graph/ge_tensor.h"
#include "graph/args_format_desc.h"
#include "graph/custom_op_factory.h"
#include "graph/debug/ge_attr_define.h"
#include "base/attr/attrs_to_buffer.h"
#include "framework/common/debug/ge_log.h"
#include "common/checker.h"

namespace ge {
namespace {
constexpr uint64_t kAddressLen = sizeof(uint64_t);

// 与 gert::bg::AppendAttrTensor 保持一致：tensor 类型属性需要展开为 Tensor 内存布局后再序列化
bool AppendTensorAttr(const ge::AnyValue &attr, std::vector<std::vector<uint8_t>> &attrs) {
  auto val = attr.Get<ge::GeTensor>();
  GE_ASSERT_NOTNULL(val);
  const auto &tensor_desc = val->GetTensorDesc();
  const auto shape_size = tensor_desc.GetShape().GetShapeSize();
  GE_ASSERT_TRUE(shape_size >= 0, "Failed to append tensor attr, shape size %lld is invalid, expect >= 0",
                 static_cast<long long>(shape_size));
  size_t total_size = 0U;
  const auto data_type = tensor_desc.GetDataType();
  const size_t tensor_size = (data_type == ge::DT_STRING)
                                 ? val->GetData().GetSize()
                                 : static_cast<size_t>(ge::GetSizeInBytes(shape_size, data_type));
  auto tensor_holder = gert::Tensor::CreateFollowing(data_type, tensor_size, total_size);
  GE_ASSERT_NOTNULL(tensor_holder);
  auto tensor = ge::PtrToPtr<uint8_t, gert::Tensor>(tensor_holder.get());
  tensor->MutableStorageShape().SetDimNum(tensor_desc.GetShape().GetDimNum());
  for (size_t i = 0U; i < tensor_desc.GetShape().GetDimNum(); ++i) {
    tensor->MutableStorageShape().SetDim(i, tensor_desc.GetShape().GetDim(i));
  }
  tensor->MutableOriginShape().SetDimNum(tensor_desc.GetOriginShape().GetDimNum());
  for (size_t i = 0U; i < tensor_desc.GetOriginShape().GetDimNum(); ++i) {
    tensor->MutableOriginShape().SetDim(i, tensor_desc.GetOriginShape().GetDim(i));
  }
  tensor->SetOriginFormat(tensor_desc.GetOriginFormat());
  tensor->SetStorageFormat(tensor_desc.GetFormat());
  GE_ASSERT_TRUE(total_size >= sizeof(gert::Tensor), "total_size %zu < size of Tensor %zu", total_size,
                 sizeof(gert::Tensor));
  const auto copy_len = total_size - sizeof(gert::Tensor);
  if (copy_len != 0U) {
    GE_ASSERT_TRUE(val->GetData().size() >= copy_len, "tensor attr data size %zu < copy len %zu", val->GetData().size(),
                   copy_len);
    GE_ASSERT_EOK(memcpy_s(tensor->GetData<uint8_t>(), copy_len, val->GetData().GetData(), copy_len));
  }
  std::vector<uint8_t> buf(total_size);
  GE_ASSERT_EOK(memcpy_s(buf.data(), total_size, tensor_holder.get(), total_size));
  attrs.emplace_back(std::move(buf));
  return true;
}

bool AppendAttrTensor(const ge::AnyValue &attr, std::vector<std::vector<uint8_t>> &attrs) {
  if (attr.GetValueType() == ge::AnyValue::VT_TENSOR) {
    return AppendTensorAttr(attr, attrs);
  }
  return gert::bg::AppendAttr(attr, attrs);
}

// 按 IR 原型定义的顺序序列化算子属性，得到可直接拷入 ComputeNodeInfo 属性区的 RuntimeAttrsDef 缓冲
Status SerializeIrAttrs(const OpDescPtr &op_desc, std::vector<uint8_t> &buffer) {
  GE_ASSERT_NOTNULL(op_desc);
  const auto all_attrs = AttrUtils::GetAllAttrs(op_desc);
  const auto &ir_attr_names = op_desc->GetIrAttrNames();
  std::vector<std::vector<uint8_t>> runtime_attrs;
  for (const auto &attr_name : ir_attr_names) {
    const auto iter = all_attrs.find(attr_name);
    if (iter != all_attrs.cend()) {
      GE_ASSERT_TRUE(AppendAttrTensor(iter->second, runtime_attrs), "Append IR attr %s failed, op %s.",
                     attr_name.c_str(), op_desc->GetNamePtr());
      continue;
    }
    const auto &required_attrs = op_desc->GetRequiredAttrWithType();
    GE_ASSERT_TRUE(required_attrs.find(attr_name) == required_attrs.cend(),
                   "Required IR attr %s is missing for op %s(%s).", attr_name.c_str(), op_desc->GetNamePtr(),
                   op_desc->GetTypePtr());
    break;
  }
  size_t attrs_size = 0U;
  auto attr_holder = gert::bg::CreateAttrBuffer(runtime_attrs, attrs_size);
  GE_ASSERT_NOTNULL(attr_holder);
  buffer.assign(attr_holder.get(), attr_holder.get() + attrs_size);
  return SUCCESS;
}

Arg RenderIrInstanceInfoArray(AstBuildContext &ast, const std::vector<CustomIrInstanceInfoSemantic> &infos) {
  if (infos.empty()) {
    return Arg(nullptr);
  }
  std::vector<Arg> entries;
  entries.reserve(infos.size());
  for (const auto &info : infos) {
    entries.push_back(ast.DesignatedInit({{"instance_start", static_cast<int64_t>(info.instance_start)},
                                          {"instance_num", static_cast<int64_t>(info.instance_num)}},
                                         true));
  }
  return Arg(ast.CCast("const CustomIrInstanceInfo[]", ast.InitList(entries, true)));
}

Arg RenderAttrsArray(AstBuildContext &ast, const std::vector<uint8_t> &attrs) {
  if (attrs.empty()) {
    return Arg(nullptr);
  }
  std::vector<Arg> elements;
  elements.reserve(attrs.size());
  for (const auto value : attrs) {
    elements.push_back(Arg(value));
  }
  return Arg(ast.CCast("const uint8_t[]", ast.InitList(elements, false)));
}

// B3 产出的来源描述落为只读静态数组。数组顺序与运行期 io_tensors 下标严格对应，
// 故此处不再做任何过滤或重排。
Arg RenderTensorRefreshInfoArray(AstBuildContext &ast, const std::vector<TensorRefreshInfo> &infos) {
  if (infos.empty()) {
    return Arg(nullptr);
  }
  std::vector<Arg> entries;
  entries.reserve(infos.size());
  for (const auto &info : infos) {
    entries.push_back(ast.DesignatedInit(
        {{"source_type", ast.StaticCast("TensorRefreshSource", static_cast<int64_t>(info.source_type))},
         {"source_index", static_cast<int64_t>(info.source_index)},
         {"offset", static_cast<int64_t>(info.offset)}},
        true));
  }
  return Arg(ast.CCast("const TensorRefreshInfo[]", ast.InitList(entries, true)));
}

// 构建期接口存在性校验：
// 1. eager 下发路径（None/Callback）强依赖 EagerExecuteOp
// 2. Callback 还强依赖ArgsUpdater（逐轮刷新回调入口）
// 3. 声明式（kAnnotatedArgs）不校验是因为 engine 侧已经保证实现没问题了
Status CheckEagerCapabilityInterfaces(const OpDescPtr &op_desc, ArgsRefreshStrategy strategy) {
  if (strategy == ArgsRefreshStrategy::kAnnotatedArgs) {
    return SUCCESS;
  }
  const AscendString op_type(op_desc->GetTypePtr());
  OpEngine op_engine = OpEngine::kCustom;
  (void)CustomOpFactory::GetOpEngine(op_type, OpBackend::kDevice, op_engine);
  auto *const custom_op = CustomOpFactory::CreateOrGetCustomOp(op_type, OpBackend::kDevice, op_engine);
  if (custom_op == nullptr) {
    // 构建进程内未注册算子实例（如缓存恢复流程未经过前端回调），无法校验，由加载期兜底
    GELOGW("[OM2] Custom op %s(%s) instance is unavailable at build time, skip capability interface check.",
           op_desc->GetNamePtr(), op_desc->GetTypePtr());
    return SUCCESS;
  }
  GE_ASSERT_TRUE(CustomOpCast<EagerExecuteOp>(custom_op) != nullptr,
                 "[OM2] Custom op %s(%s) is dispatched by eager path but did not implement EagerExecuteOp.",
                 op_desc->GetNamePtr(), op_desc->GetTypePtr());
  if (strategy == ArgsRefreshStrategy::kUpdateCallback) {
    GE_ASSERT_TRUE(CustomOpCast<ArgsUpdater>(custom_op) != nullptr,
                   "[OM2] Custom op %s(%s) declared update callback mode but did not implement ArgsUpdater.",
                   op_desc->GetNamePtr(), op_desc->GetTypePtr());
  }
  return SUCCESS;
}
}  // namespace

int64_t CustomTaskCodeBuilder::ParseOpIndex(const domi::TaskDef &task_def) {
  const domi::KernelDef &kernel_def = task_def.kernel();
  domi::KernelContext context = kernel_def.context();
  return static_cast<int64_t>(context.op_index());
}

Status CustomTaskCodeBuilder::ParseAnnotatedArgsFormat(const OpDescPtr &op_desc, const domi::TaskDef &task_def,
                                                       const size_t workspace_num, om2::TaskRunParam &task_run_param) {
  const domi::KernelDef &kernel_def = task_def.kernel();
  const auto &args_format_str = kernel_def.context().args_format();
  GE_ASSERT_TRUE(!args_format_str.empty(), "[OM2] Annotated custom op %s(%s) requires non-empty args_format.",
                 op_desc->GetNamePtr(), op_desc->GetTypePtr());
  GE_ASSERT_TRUE(!kernel_def.kernel_name().empty(), "[OM2] Annotated custom op %s(%s) kernel_name is empty.",
                 op_desc->GetNamePtr(), op_desc->GetTypePtr());
  GE_ASSERT_TRUE(kernel_def.block_dim() > 0U, "[OM2] Annotated custom op %s(%s) block_dim is zero.",
                 op_desc->GetNamePtr(), op_desc->GetTypePtr());
  GE_ASSERT_SUCCESS(ArgsFormatDesc::Parse(op_desc, args_format_str, annotated_arg_descs_),
                    "[OM2] Annotated custom op %s(%s) args format [%s] parsed failed.", op_desc->GetNamePtr(),
                    op_desc->GetTypePtr(), args_format_str.c_str());
  size_t args_size = 0UL;
  for (const auto &arg_desc : annotated_arg_descs_) {
    // 准入与 OM1 Annotated 边界一致：变长自定义数据块（OM2 出图路径无加载期 blob 上传能力）与
    // 旧式 IR 索引槽均在生成产物前显式失败，不产出静默含未初始化槽的模型
    GE_ASSERT_TRUE(arg_desc.addr_type != AddrType::CUSTOM_DATA_BLOCK,
                   "[OM2] Annotated custom op %s(%s) uses variable-length custom data, which is not supported in the "
                   "OM2 codegen path.",
                   op_desc->GetNamePtr(), op_desc->GetTypePtr());
    GE_ASSERT_TRUE((arg_desc.addr_type != AddrType::INPUT) && (arg_desc.addr_type != AddrType::OUTPUT),
                   "[OM2] Annotated custom op %s(%s) uses legacy IR-index addr_type %d, which is unsupported.",
                   op_desc->GetNamePtr(), op_desc->GetTypePtr(), static_cast<int32_t>(arg_desc.addr_type));
    if ((arg_desc.addr_type == AddrType::WORKSPACE) && (arg_desc.ir_idx < 0)) {
      // ws* 表示全部 workspace（个数未知）：共享 GetArgSize 按 kMaxWorkspaceNum(16) 预留，
      // OM2 槽位仅按实际 workspace 展开，这里按实际个数计大小以保证 args_size/槽位/刷新偏移一致
      args_size += workspace_num * static_cast<size_t>(kAddressLen);
      continue;
    }
    GE_ASSERT_SUCCESS(ArgsFormatDesc::GetArgSize(op_desc, arg_desc, args_size));
  }
  GE_ASSERT_TRUE(args_size > 0UL, "[OM2] Annotated custom op %s(%s) args size is zero.", op_desc->GetNamePtr(),
                 op_desc->GetTypePtr());
  annotated_args_size_ = Om2ModelUtils::ArgsSizeAlign8(static_cast<uint64_t>(args_size));
  // 按格式精确长度申报普通参数区（对照 Callback 的 reserved 申报，两种机制互斥、不重复占位）
  task_run_param.args_descs.push_back(
      {static_cast<int64_t>(annotated_args_size_), om2::ArgsPlacement::kArgsPlacementHbm});
  GELOGI("[OM2] Annotated custom op parsed: %zu slots of %s(%s), args_size=%zu (aligned %" PRIu64 "), format [%s].",
         annotated_arg_descs_.size(), op_desc->GetNamePtr(), op_desc->GetTypePtr(), args_size, annotated_args_size_,
         args_format_str.c_str());
  return SUCCESS;
}

Status CustomTaskCodeBuilder::ParseTaskRunParam(const domi::TaskDef &task_def, const om2::RuntimeParam &rts_param,
                                                OpDescPtr op_desc, om2::TaskRunParam &task_run_param) {
  GE_CHECK_NOTNULL(op_desc);
  op_desc_ = op_desc;
  GE_ASSERT_SUCCESS(Om2CodegenUtils::ResolveArgsRefreshStrategy(op_desc, build_data_.args_refresh_strategy));
  // 这里提前校验一下 None 和 Callback 类型对相应接口实现 否则将会编译成功却在加载阶段报错
  GE_ASSERT_SUCCESS(CheckEagerCapabilityInterfaces(op_desc, build_data_.args_refresh_strategy));

  // 用 *DataAddrsValue 而非 *AddrsValue：后者经 GetInputOutputDescAddrs 追加 desc 地址，与 Contribute 期
  // Resolve*Addrs 产出的 ordered_args 条目数不一致，会使 B3 的下标对应关系错位。
  // has_optional_addr 与 Resolve*Addrs 对齐：输入侧 false（两侧同样跳过 null desc），
  // 输出侧 true（两侧同为 always-empty 输出压入占位项）。
  std::vector<uint64_t> input_mem_types;
  const auto input_addrs = om2::ModelUtils::GetInputDataAddrsValue(rts_param, op_desc, input_mem_types, false);
  std::vector<uint64_t> output_mem_types;
  const auto output_addrs = om2::ModelUtils::GetOutputDataAddrsValue(rts_param, op_desc, output_mem_types, true);
  std::vector<uint64_t> workspace_mem_types;
  const auto workspace_addrs = om2::ModelUtils::GetWorkspaceDataAddrsValue(rts_param, op_desc, workspace_mem_types);

  GE_ASSERT_TRUE(input_addrs.size() == input_mem_types.size(), "[OM2] Custom op %s input addr/mem_type size mismatch.",
                 op_desc->GetNamePtr());
  GE_ASSERT_TRUE(output_addrs.size() == output_mem_types.size(),
                 "[OM2] Custom op %s output addr/mem_type size mismatch.", op_desc->GetNamePtr());
  GE_ASSERT_TRUE(workspace_addrs.size() == workspace_mem_types.size(),
                 "[OM2] Custom op %s workspace addr/mem_type size mismatch.", op_desc->GetNamePtr());

  if (build_data_.args_refresh_strategy == ArgsRefreshStrategy::kAnnotatedArgs) {
    GE_ASSERT_SUCCESS(ParseAnnotatedArgsFormat(op_desc, task_def, workspace_addrs.size(), task_run_param));
  }

  // support_refresh 统一填 true（与既有各 builder 一致）：此处只表示"不否决"，最终值由分类器经
  // ConstructTaskInitParams 覆盖。填 false 会使分类器把地址降级为 fixed addr 并申请固定设备内存。
  for (size_t i = 0UL; i < input_addrs.size(); ++i) {
    task_run_param.parsed_input_addrs.push_back({input_addrs[i], input_mem_types[i], true, {0}});
  }
  for (size_t i = 0UL; i < output_addrs.size(); ++i) {
    task_run_param.parsed_output_addrs.push_back({output_addrs[i], output_mem_types[i], true, {0}});
  }
  for (size_t i = 0UL; i < workspace_addrs.size(); ++i) {
    task_run_param.parsed_workspace_addrs.push_back({workspace_addrs[i], workspace_mem_types[i], true, {0}});
  }

  // B4：仅 Callback 申报 reserved 容量，采用 OpDesc 级 I/O 计数口径（不受可选输入是否传入、
  // 动态输入展开数影响）。**不压入 args_descs** —— 后者会驱动 ModelArgsLayoutPlanner 占用普通区，
  // 与"不在普通 args 区占位"的决策冲突。
  if (build_data_.args_refresh_strategy == ArgsRefreshStrategy::kUpdateCallback) {
    const uint64_t io_count = op_desc->GetInputsSize() + op_desc->GetOutputsSize();
    GE_ASSERT_SUCCESS(CheckUint64AddOverflow(io_count, static_cast<uint64_t>(om2::kArgsReserved)));
    const uint64_t slot_count = io_count + static_cast<uint64_t>(om2::kArgsReserved);
    GE_ASSERT_SUCCESS(CheckUint64MulOverflow(slot_count, static_cast<uint64_t>(om2::kArgsFieldSize)));
    task_run_param.reserved_args_len = slot_count * static_cast<uint64_t>(om2::kArgsFieldSize);
    task_run_param.reserved_args_placement = om2::ArgsPlacement::kArgsPlacementHbm;
    GELOGI("[OM2] Custom op %s(%s) callback reserved_args_len=%" PRIu64 " (io=%" PRIu64 ").", op_desc->GetNamePtr(),
           op_desc->GetTypePtr(), task_run_param.reserved_args_len, io_count);
  }
  return SUCCESS;
}

Status CustomTaskCodeBuilder::Init(const domi::TaskDef &task_def,
                                   std::vector<om2::MemAllocation> &logical_mem_allocations, const om2::PisToArgs &args,
                                   const om2::IowAddrs &iow_addrs) {
  (void)task_def;
  (void)args;
  if (build_data_.args_refresh_strategy == ArgsRefreshStrategy::kAnnotatedArgs) {
    return BuildAnnotatedSlotAddrs(logical_mem_allocations, iow_addrs);
  } else if (build_data_.args_refresh_strategy == ArgsRefreshStrategy::kUpdateCallback) {
    // 仅 input + output 进入刷新描述：workspace 不产生 io_tensor，也不参与算子私有参数刷新。
    // 排列顺序与 Contribute 期 ordered_args 的前两段严格一致（全部输入、然后全部输出）。
    callback_io_addrs_.clear();
    callback_io_refreshable_.clear();
    callback_io_addrs_.reserve(iow_addrs.input_logic_addrs.size() + iow_addrs.output_logic_addrs.size());
    callback_io_refreshable_.reserve(callback_io_addrs_.capacity());
    for (const auto &addr : iow_addrs.input_logic_addrs) {
      callback_io_addrs_.push_back(addr.logic_addr);
      callback_io_refreshable_.push_back(addr.support_refresh ? 1U : 0U);
    }
    for (const auto &addr : iow_addrs.output_logic_addrs) {
      callback_io_addrs_.push_back(addr.logic_addr);
      callback_io_refreshable_.push_back(addr.support_refresh ? 1U : 0U);
    }
    if (callback_io_addrs_.empty()) {
      return SUCCESS;
    }
    // 复用既有 ArgsIoAddrsUpdater 完成 allocation 匹配，避免重写 match_id 的两处易漏语义
    // （不可刷新时 id 重定向到末位 ABSOLUTE、type 仍取 id_addr_matched）。
    // 必须用 refreshable_flags 重载：mem_types 重载经 IsSuppoprtAddrRefreshable 只看 MemoryAppType，
    // 无法体现 FM 门控（GetRefreshTypeByLogicalAddr 在 is_fm_refresh_enable_ 为假时返回 0）。
    GE_CHECK_NOTNULL(op_desc_);
    const om2::ArgsIoAddrsUpdater::OpInfo op_info{op_desc_->GetName(), op_desc_->GetType()};
    GE_ASSERT_SUCCESS(
        args_io_addrs_updater_.Init(logical_mem_allocations, callback_io_addrs_, callback_io_refreshable_, op_info));
  }
  return SUCCESS;
}

Status CustomTaskCodeBuilder::BuildAnnotatedSlotAddrs(std::vector<om2::MemAllocation> &logical_mem_allocations,
                                                      const om2::IowAddrs &iow_addrs) {
  GE_CHECK_NOTNULL(op_desc_);
  annotated_slot_addrs_.clear();
  annotated_slot_refreshable_.clear();
  // 语义与 OM1 AssembleIoByArgsFormat 对齐：按声明槽序展开，地址槽取分类后的最终逻辑地址与刷新属性，
  // 标量槽保留 64bit 原值、占位槽写 0（二者 refreshable=0，经 ABSOLUTE 语义终身不重定位）。
  const auto append_slot = [this](const om2::AddrDesc &addr) {
    annotated_slot_addrs_.push_back(addr.logic_addr);
    annotated_slot_refreshable_.push_back(addr.support_refresh ? 1U : 0U);
  };
  for (const auto &arg_desc : annotated_arg_descs_) {
    switch (arg_desc.addr_type) {
      case AddrType::INPUT_INSTANCE: {
        const auto index = static_cast<size_t>(arg_desc.ir_idx);
        GE_ASSERT_TRUE((arg_desc.ir_idx >= 0) && (index < iow_addrs.input_logic_addrs.size()),
                       "[OM2] Annotated custom op %s INPUT_INSTANCE index %d out of range (%zu).",
                       op_desc_->GetNamePtr(), arg_desc.ir_idx, iow_addrs.input_logic_addrs.size());
        append_slot(iow_addrs.input_logic_addrs[index]);
        break;
      }
      case AddrType::OUTPUT_INSTANCE: {
        const auto index = static_cast<size_t>(arg_desc.ir_idx);
        GE_ASSERT_TRUE((arg_desc.ir_idx >= 0) && (index < iow_addrs.output_logic_addrs.size()),
                       "[OM2] Annotated custom op %s OUTPUT_INSTANCE index %d out of range (%zu).",
                       op_desc_->GetNamePtr(), arg_desc.ir_idx, iow_addrs.output_logic_addrs.size());
        append_slot(iow_addrs.output_logic_addrs[index]);
        break;
      }
      case AddrType::WORKSPACE: {
        if (arg_desc.ir_idx < 0) {
          // 负索引：按既有语义展开全部 workspace，各占一个槽
          for (const auto &addr : iow_addrs.workspace_logic_addrs) {
            append_slot(addr);
          }
          break;
        }
        const auto index = static_cast<size_t>(arg_desc.ir_idx);
        GE_ASSERT_TRUE(index < iow_addrs.workspace_logic_addrs.size(),
                       "[OM2] Annotated custom op %s WORKSPACE index %d out of range (%zu).", op_desc_->GetNamePtr(),
                       arg_desc.ir_idx, iow_addrs.workspace_logic_addrs.size());
        append_slot(iow_addrs.workspace_logic_addrs[index]);
        break;
      }
      case AddrType::CUSTOM_VALUE: {
        // reserved 位于 ArgDesc 非 8 字节对齐偏移，禁止直接解引用（与 OM1 同口径 memcpy 读取）
        uint64_t value = 0UL;
        GE_ASSERT_EOK(memcpy_s(&value, sizeof(value), arg_desc.reserved, sizeof(value)));
        annotated_slot_addrs_.push_back(value);
        annotated_slot_refreshable_.push_back(0U);
        break;
      }
      case AddrType::PLACEHOLDER: {
        annotated_slot_addrs_.push_back(0UL);
        annotated_slot_refreshable_.push_back(0U);
        break;
      }
      default: {
        GELOGE(FAILED, "[OM2] Annotated custom op %s unsupported addr_type %d.", op_desc_->GetNamePtr(),
               static_cast<int32_t>(arg_desc.addr_type));
        return FAILED;
      }
    }
  }
  GE_ASSERT_TRUE(annotated_slot_addrs_.size() * kAddressLen == annotated_args_size_,
                 "[OM2] Annotated custom op %s slot count %zu does not match args size %" PRIu64 ".",
                 op_desc_->GetNamePtr(), annotated_slot_addrs_.size(), annotated_args_size_);
  const om2::ArgsIoAddrsUpdater::OpInfo op_info{op_desc_->GetName(), op_desc_->GetType()};
  GE_ASSERT_SUCCESS(args_io_addrs_updater_.Init(logical_mem_allocations, annotated_slot_addrs_,
                                                annotated_slot_refreshable_, op_info));
  return SUCCESS;
}

Status CustomTaskCodeBuilder::GetTaskArgsRefreshInfos(std::vector<om2::TaskArgsRefreshInfo> &infos) {
  // 仅 Annotated 接入普通刷新表：槽偏移自 task args 起点按 8 字节顺序排布，基础偏移为 0；
  // None/Callback 返回空（Callback 走 TensorRefreshInfo + reserved 段机制，不入公共表）。
  if (build_data_.args_refresh_strategy == ArgsRefreshStrategy::kAnnotatedArgs) {
    args_io_addrs_updater_.GenArgsRefreshInfos(infos, 0UL, om2::ArgsPlacement::kArgsPlacementHbm);
  }
  return SUCCESS;
}

Status CustomTaskCodeBuilder::BuildTensorRefreshInfos(const TaskSemanticContributeContext &context) {
  build_data_.tensor_refresh_infos.clear();
  if (build_data_.args_refresh_strategy != ArgsRefreshStrategy::kUpdateCallback) {
    return SUCCESS;
  }
  GE_ASSERT_NOTNULL(context.model_io);
  GE_ASSERT_NOTNULL(context.args_table);

  const size_t input_num = build_data_.semantic.input_addrs.size();
  const size_t output_num = build_data_.semantic.output_addrs.size();
  // ordered_args 前 input_num + output_num 项与 callback_io_addrs_ 同序。条目数不等说明
  // ParseTaskRunParam 与 Contribute 两条取址路径对可选/常量输入的处理出现分歧，
  // 必须编译期响亮失败而非静默错位。
  GE_ASSERT_TRUE(callback_io_addrs_.size() == (input_num + output_num),
                 "[OM2] Custom op %s callback I/O count mismatch: ParseTaskRunParam=%zu, Contribute=%zu+%zu.",
                 header_.op_name.c_str(), callback_io_addrs_.size(), input_num, output_num);

  std::vector<om2::MemAllocationAndOffset> mem_allocs;
  args_io_addrs_updater_.GetArgsMemAllocationAndOffset(mem_allocs);
  GE_ASSERT_TRUE(mem_allocs.size() == callback_io_addrs_.size(),
                 "[OM2] Custom op %s mem allocation count %zu != io count %zu.", header_.op_name.c_str(),
                 mem_allocs.size(), callback_io_addrs_.size());

  // allocation id -> ModelIoEntry 反查表。正向映射（用户索引 -> allocation id）由 ModelAdapter 建立，
  // 此处按 update_host_args_index 取正向值后反向建表。
  std::unordered_map<uint32_t, const ModelIoEntry *> alloc_id_to_io_entry;
  for (const auto &entry : context.model_io->entries) {
    const auto &ids = entry.is_input ? context.args_table->input_index_to_allocation_ids
                                     : context.args_table->output_index_to_allocation_ids;
    if (entry.update_host_args_index >= ids.size()) {
      // 越界守卫：异常模型（重复 ATTR_NAME_INDEX 等）下两侧条目数可能不等，跳过而非越界读
      GELOGW("[OM2] Custom op %s model io entry index %u out of range (size %zu), skip.", header_.op_name.c_str(),
             entry.update_host_args_index, ids.size());
      continue;
    }
    const uint32_t alloc_id = ids[entry.update_host_args_index];
    if (alloc_id == UINT32_MAX) {
      continue;  // 非零拷贝 I/O，无对应 allocation
    }
    (void)alloc_id_to_io_entry.emplace(alloc_id, &entry);
  }

  // 多段 FM 的 segment_offset 口径尚未收敛，本期仅支持单段；多段场景保守落 KeepInitial。
  const size_t fm_segment_num = context.args_table->refreshable_fm_index_and_allocation_ids.size();

  for (size_t k = 0UL; k < callback_io_addrs_.size(); ++k) {
    // 与 RenderDispatchLoop 的 switch 保持同一谓词：仅这 4 类参数产生 io_tensor，
    // 故 TensorRefreshInfo 数组与运行期 io_tensors 下标严格对应。
    const auto arg_type = static_cast<OpArgType>(build_data_.ordered_args[k].type);
    if ((arg_type != OP_ARG_INPUT) && (arg_type != OP_ARG_OUTPUT) && (arg_type != OP_ARG_CONST_TENSOR) &&
        (arg_type != OP_ARG_VAR_TENSOR)) {
      continue;
    }
    TensorRefreshInfo info{};
    const auto &alloc = mem_allocs[k];
    if (callback_io_refreshable_[k] == 0U) {
      // 门控优先于来源判断：最终不可刷新一律保留加载期地址，否则运行期会去取本轮用户地址，
      // 而该地址与加载时绑定的并非同一块内存。
      info.source_type = TensorRefreshSource::KeepInitial;
    } else if (alloc.type == om2::MemAllocation::FEATURE_MAP) {
      if (fm_segment_num == 1UL) {
        info.source_type = TensorRefreshSource::FeatureMap;
        info.offset = alloc.offset;  // 单段 FM：segment_offset 恒为 0
      } else {
        GELOGW(
            "[OM2] Custom op %s has %zu FM segments, multi-segment FM refresh unsupported, "
            "io[%zu] falls back to KeepInitial.",
            header_.op_name.c_str(), fm_segment_num, k);
        info.source_type = TensorRefreshSource::KeepInitial;
      }
    } else {
      const auto it = alloc_id_to_io_entry.find(static_cast<uint32_t>(alloc.id));
      if ((it != alloc_id_to_io_entry.end()) && (it->second->addr_offset >= 0)) {
        info.source_type = it->second->is_input ? TensorRefreshSource::ModelInput : TensorRefreshSource::ModelOutput;
        info.source_index = it->second->index;
        info.offset = alloc.offset + static_cast<uint64_t>(it->second->addr_offset);
      } else {
        // 回退 ABSOLUTE / 固定规划区：保留加载期真实承载
        info.source_type = TensorRefreshSource::KeepInitial;
      }
    }
    (void)build_data_.tensor_refresh_infos.emplace_back(info);
  }
  GELOGI("[OM2] Custom op %s built %zu tensor refresh infos (io=%zu, fm_segments=%zu).", header_.op_name.c_str(),
         build_data_.tensor_refresh_infos.size(), callback_io_addrs_.size(), fm_segment_num);
  return SUCCESS;
}

Status CustomTaskCodeBuilder::Contribute(TaskSemanticContributeContext &context) {
  GE_ASSERT_SUCCESS(TaskCodeBuilder::Contribute(context));
  GE_ASSERT_NOTNULL(context.next_args_table_index);
  GE_ASSERT_NOTNULL(context.next_host_args_offset);
  GE_ASSERT_NOTNULL(context.op_desc);

  build_data_.semantic.task_type = context.task_type;
  build_data_.semantic.kernel_type = static_cast<ccKernelType>(context.task_def.kernel().context().kernel_type());
  build_data_.semantic.prof_ge_task_type =
      TaskCodeBuilderUtil::ConvertToProfilingTaskType(context.op_desc, context.task_def);
  build_data_.semantic.op_impl_mode = TaskCodeBuilderUtil::GetOpImplMode(context.op_desc);
  build_data_.task_index = context.task_index;

  if (build_data_.args_refresh_strategy == ArgsRefreshStrategy::kAnnotatedArgs) {
    return ContributeAnnotatedArgs(context);
  }

  GE_ASSERT_SUCCESS(Om2ModelUtils::ResolveWorkspaceAddrs(context, build_data_.semantic.workspace_addrs));
  GE_ASSERT_SUCCESS(Om2ModelUtils::ResolveInputAddrs(context, build_data_.semantic.input_addrs));
  GE_ASSERT_SUCCESS(Om2ModelUtils::ResolveOutputAddrs(context, true, build_data_.semantic.output_addrs));
  AssignTaskLocalIoNames();
  GE_ASSERT_SUCCESS(BuildCustomKernelIrInfo(context.op_desc));

  dispatch_type_ = OpDispatchType::DISPATCH_CUSTOM_KERNEL;

  // parse args format
  std::vector<ArgDesc> arg_descs;
  domi::KernelContext kernel_context = context.task_def.kernel().context();
  GE_ASSERT_SUCCESS(ArgsFormatDesc::Parse(context.op_desc, kernel_context.args_format(), arg_descs),
                    "[OM2] Formatted args [%s] parsed failed.", kernel_context.args_format().c_str());

  // calc args size
  size_t args_size = 0U;
  for (const auto &arg_desc : arg_descs) {
    // 变长自定义数据的字节存于 kernel_ext_info，需在加载期分配 device 内存并上传，OM2 出图路径
    // 无对应能力。注册 pattern 后 ArgsFormatDesc::Parse 必然成功，若不在此显式拒绝，args_size 会累加
    // CUSTOM_DATA_BLOCK 的 8 字节而 ordered_args 仅由 input/output/workspace 构成，导致静默生成含未初始化槽的 args
    GE_ASSERT_TRUE(arg_desc.addr_type != AddrType::CUSTOM_DATA_BLOCK,
                   "[OM2] Custom op %s(%s) uses variable-length custom data, which is not supported in the OM2 "
                   "codegen path.",
                   context.op_desc->GetNamePtr(), context.op_desc->GetTypePtr());
    (void)ArgsFormatDesc::GetArgSize(context.op_desc, arg_desc, args_size);
  }
  InitArgsTableEntry(context, args_size);

  // update values of context.next_args_table_index and context.next_host_args_offset
  if (build_data_.semantic.args_table_entry.has_value()) {
    ++(*context.next_args_table_index);
    *context.next_host_args_offset +=
        Om2ModelUtils::ArgsSizeAlign8(static_cast<size_t>(build_data_.semantic.args_table_entry->args_size));
  }

  // construct build_data_.ordered_args
  uint64_t current_args_offset = 0U;
  auto append_args = [this, &current_args_offset](const std::vector<AddrSemantic> &addrs,
                                                  const OpArgType var_direction) {
    for (const auto &addr : addrs) {
      OpArgDesc arg = TaskCodeBuilderUtil::ConvertAddrDesc(addr);
      // 变量地址在 ConvertAddrDesc 中统一转为 OP_ARG_VAR_TENSOR，会丢失输入/输出方向；
      // 按当前槽位所属方向恢复 type，保留 mem_src=MEM_SRC_VAR 供 ResolveOpAddr 取址
      if (arg.type == OP_ARG_VAR_TENSOR) {
        arg.type = static_cast<int32_t>(var_direction);
      }
      arg.args_offset = current_args_offset;
      current_args_offset += kAddressLen;
      build_data_.ordered_args.push_back(std::move(arg));
    }
  };
  append_args(build_data_.semantic.input_addrs, OP_ARG_INPUT);
  append_args(build_data_.semantic.output_addrs, OP_ARG_OUTPUT);
  append_args(build_data_.semantic.workspace_addrs, OP_ARG_WORKSPACE);

  // B3 来源转换：必须在 ordered_args 构建完成后执行，二者按同一下标空间对齐。
  GE_ASSERT_SUCCESS(BuildTensorRefreshInfos(context));

  return SUCCESS;
}

Status CustomTaskCodeBuilder::ContributeAnnotatedArgs(TaskSemanticContributeContext &context) {
  GE_ASSERT_SUCCESS(Om2ModelUtils::ResolveWorkspaceAddrs(context, build_data_.semantic.workspace_addrs));
  GE_ASSERT_SUCCESS(Om2ModelUtils::ResolveInputAddrs(context, build_data_.semantic.input_addrs));
  GE_ASSERT_SUCCESS(Om2ModelUtils::ResolveOutputAddrs(context, true, build_data_.semantic.output_addrs));
  AssignTaskLocalIoNames();
  // IR 实例信息与序列化属性保留生成：dump/profiling 上报与诊断消费（下发路径不构建 Eager context）
  GE_ASSERT_SUCCESS(BuildCustomKernelIrInfo(context.op_desc));

  dispatch_type_ = OpDispatchType::DISPATCH_CUSTOM_KERNEL;

  // 参数表条目按 Parse 期的精确长度登记；host args 区偏移沿公共 next_host_args_offset 推进
  GE_ASSERT_TRUE(annotated_args_size_ > 0UL, "[OM2] Annotated custom op %s args size not parsed.",
                 header_.op_name.c_str());
  InitArgsTableEntry(context, annotated_args_size_);
  if (build_data_.semantic.args_table_entry.has_value()) {
    ++(*context.next_args_table_index);
    *context.next_host_args_offset +=
        Om2ModelUtils::ArgsSizeAlign8(static_cast<size_t>(build_data_.semantic.args_table_entry->args_size));
  }

  // ordered_args 严格按声明槽序生成（保留重排/重复/子集语义）：地址槽按实例下标引用已解析的
  // AddrSemantic（与 BuildAnnotatedSlotAddrs 同源同序），标量/占位槽经 AddrValueKind 走公共转换，
  // 槽偏移按 8 字节步进——加载期据此写初值，运行期由公共刷新表覆盖可刷新槽。
  uint64_t current_args_offset = 0U;
  const auto append_addr_arg = [this, &current_args_offset](const AddrSemantic &addr, const OpArgType var_direction) {
    OpArgDesc arg = TaskCodeBuilderUtil::ConvertAddrDesc(addr);
    // 变量地址在 ConvertAddrDesc 中统一转为 OP_ARG_VAR_TENSOR，会丢失输入/输出方向；
    // 按当前槽位所属方向恢复 type，保留 mem_src=MEM_SRC_VAR 供 ResolveOpAddr 取址
    if (arg.type == OP_ARG_VAR_TENSOR) {
      arg.type = static_cast<int32_t>(var_direction);
    }
    arg.args_offset = current_args_offset;
    current_args_offset += kAddressLen;
    build_data_.ordered_args.push_back(std::move(arg));
  };
  for (const auto &arg_desc : annotated_arg_descs_) {
    switch (arg_desc.addr_type) {
      case AddrType::INPUT_INSTANCE: {
        const auto index = static_cast<size_t>(arg_desc.ir_idx);
        GE_ASSERT_TRUE((arg_desc.ir_idx >= 0) && (index < build_data_.semantic.input_addrs.size()),
                       "[OM2] Annotated custom op %s INPUT_INSTANCE index %d out of range (%zu).",
                       header_.op_name.c_str(), arg_desc.ir_idx, build_data_.semantic.input_addrs.size());
        append_addr_arg(build_data_.semantic.input_addrs[index], OP_ARG_INPUT);
        break;
      }
      case AddrType::OUTPUT_INSTANCE: {
        const auto index = static_cast<size_t>(arg_desc.ir_idx);
        GE_ASSERT_TRUE((arg_desc.ir_idx >= 0) && (index < build_data_.semantic.output_addrs.size()),
                       "[OM2] Annotated custom op %s OUTPUT_INSTANCE index %d out of range (%zu).",
                       header_.op_name.c_str(), arg_desc.ir_idx, build_data_.semantic.output_addrs.size());
        append_addr_arg(build_data_.semantic.output_addrs[index], OP_ARG_OUTPUT);
        break;
      }
      case AddrType::WORKSPACE: {
        if (arg_desc.ir_idx < 0) {
          for (const auto &ws_addr : build_data_.semantic.workspace_addrs) {
            append_addr_arg(ws_addr, OP_ARG_WORKSPACE);
          }
          break;
        }
        const auto index = static_cast<size_t>(arg_desc.ir_idx);
        GE_ASSERT_TRUE(index < build_data_.semantic.workspace_addrs.size(),
                       "[OM2] Annotated custom op %s WORKSPACE index %d out of range (%zu).", header_.op_name.c_str(),
                       arg_desc.ir_idx, build_data_.semantic.workspace_addrs.size());
        append_addr_arg(build_data_.semantic.workspace_addrs[index], OP_ARG_WORKSPACE);
        break;
      }
      case AddrType::CUSTOM_VALUE: {
        // reserved 非 8 字节对齐，按 memcpy 读取；立即数为绝对值，不参与地址重定位
        uint64_t value = 0UL;
        GE_ASSERT_EOK(memcpy_s(&value, sizeof(value), arg_desc.reserved, sizeof(value)));
        AddrSemantic value_semantic{};
        value_semantic.kind = AddrValueKind::kCustomValue;
        value_semantic.custom_value = value;
        append_addr_arg(value_semantic, OP_ARG_CUSTOM_VALUE);
        break;
      }
      case AddrType::PLACEHOLDER: {
        AddrSemantic placeholder_semantic{};
        placeholder_semantic.kind = AddrValueKind::kPlaceholder;
        append_addr_arg(placeholder_semantic, OP_ARG_PLACEHOLDER);
        break;
      }
      default: {
        GELOGE(FAILED, "[OM2] Annotated custom op %s unsupported addr_type %d at contribute stage.",
               header_.op_name.c_str(), static_cast<int32_t>(arg_desc.addr_type));
        return FAILED;
      }
    }
  }
  GE_ASSERT_TRUE(current_args_offset == annotated_args_size_,
                 "[OM2] Annotated custom op %s ordered args size %" PRIu64 " != parsed args size %" PRIu64 ".",
                 header_.op_name.c_str(), current_args_offset, annotated_args_size_);

  GE_ASSERT_SUCCESS(BuildAnnotatedLaunchSemantic(context));
  GELOGI("[OM2] Annotated custom op %s contributed: slots=%zu, args_size=%" PRIu64 ", func_idx=%u, block_dim=%u.",
         header_.op_name.c_str(), build_data_.ordered_args.size(), annotated_args_size_,
         build_data_.semantic.launch.func_handle_index, build_data_.semantic.launch.block_dim);
  return SUCCESS;
}

Status CustomTaskCodeBuilder::BuildAnnotatedLaunchSemantic(const TaskSemanticContributeContext &context) {
  auto &launch = build_data_.semantic.launch;
  const domi::KernelDef &kernel_def = context.task_def.kernel();
  const std::string kernel_name = kernel_def.kernel_name();
  GE_ASSERT_TRUE(!kernel_name.empty(), "[OM2] Annotated custom op %s kernel_name is empty at contribute stage.",
                 header_.op_name.c_str());
  GE_ASSERT_TRUE(kernel_def.block_dim() > 0U, "[OM2] Annotated custom op %s block_dim is zero at contribute stage.",
                 header_.op_name.c_str());
  launch.block_dim = kernel_def.block_dim();
  launch.prof_block_dim = kernel_def.block_dim();
  launch.stream_id = header_.stream_id;
  // launch config 沿 LaunchConfigSemantic 默认值（AIC 引擎、schedule_mode 0、time_out -1、不预取、
  // 不额外申请本地内存），与 OM1 Annotated 直接下发的默认配置一致；不从 binary magic 推断引擎。
  GE_ASSERT_NOTNULL(context.func_handle_indices);
  // 与 BuildKernelRegistryForAnnotatedCustom 的写入 key 同源（Annotated 自定义算子专用 key），禁止缺省 0 兜底
  const std::string func_handle_key = Om2CodegenUtils::MakeAnnotatedCustomFuncHandleKey(header_.op_type, kernel_name);
  const auto func_handle_it = context.func_handle_indices->find(func_handle_key);
  GE_ASSERT_TRUE(func_handle_it != context.func_handle_indices->end(),
                 "[OM2] Annotated custom op %s func handle key %s not found in kernel registry.",
                 header_.op_name.c_str(), func_handle_key.c_str());
  launch.func_handle_index = func_handle_it->second;
  return SUCCESS;
}

Status CustomTaskCodeBuilder::RenderDistHelper(std::vector<DeclNode *> &items) {
  auto op = ast_.Var("const TaskDispatchInfo *", "op");
  auto ctx = ast_.Var("const DispatchOpContext &", "ctx");
  const CustomCodegenNeeds &needs = custom_needs_;
  // 模型级自定义算子 codegen 策略应该在编排时被设置 这里仅做兜底检查
  GE_ASSERT_TRUE(needs.has_eager_task || needs.has_callback_task || needs.has_annotated_task,
                 "[OM2] Custom codegen needs are not set before RenderDistHelper of %s.", header_.op_name.c_str());
  // 混合模型：两种下发形态各生成独立子函数，统一入口按任务策略字段运行期分流
  if (needs.has_eager_task && needs.has_annotated_task) {
    GE_ASSERT_SUCCESS(RenderDispatchCustomKernel(op, ctx, items, "DispatchCustomKernelEager"));
    GE_ASSERT_SUCCESS(RenderDispatchCustomKernelAnnotated(op, ctx, items, "DispatchCustomKernelAnnotated"));
    std::vector<BodyItem> wrapper_body;
    wrapper_body.push_back(ast_.If(op.Arrow("dispatch_info").Attr("custom").Attr("args_refresh_strategy") ==
                                       ast_.Var("", "CustomArgsRefreshStrategy::Annotated"),
                                   {ast_.Return(ast_.Call("DispatchCustomKernelAnnotated", {Arg(op), Arg(ctx)}))},
                                   {ast_.Return(ast_.Call("DispatchCustomKernelEager", {Arg(op), Arg(ctx)}))}));
    GE_ASSERT_SUCCESS(TaskCodeBuilderUtil::RenderDispatchFunc(ast_, kDispatchFuncName, wrapper_body, items));
    return SUCCESS;
  }
  // 纯声明式模型：不生成 Eager helper（不引入 Factory/Context 符号依赖）
  if (needs.has_annotated_task) {
    return RenderDispatchCustomKernelAnnotated(op, ctx, items, kDispatchFuncName);
  }
  // None/Callback 均走 eager 下发形态（has_callback_task 是 has_eager_task 的子集）
  return RenderDispatchCustomKernel(op, ctx, items, kDispatchFuncName);
}

Status CustomTaskCodeBuilder::RenderOpDefTableFields(std::vector<std::pair<std::string, Arg>> &fields) {
  GELOGI("[OM2] BuildOpDefTable: op=%s, func_idx=%u", header_.op_name.c_str(),
         build_data_.semantic.launch.func_handle_index);
  fields.push_back({"dispatch_type", ast_.StaticCast("OpDispatchType", static_cast<int64_t>(dispatch_type_))});
  fields.push_back({"op_name", Arg::StringLiteral(header_.op_name)});

  auto custom_fields = std::vector<std::pair<std::string, Arg>>{
      {"args_info", TaskCodeBuilderUtil::RenderOpArgDesc(ast_, build_data_.ordered_args)},
      {"args_info_num", static_cast<int64_t>(build_data_.ordered_args.size())},
      {"op_type", Arg::StringLiteral(header_.op_type)},
      {"args_idx", static_cast<int64_t>(build_data_.semantic.args_table_entry->table_index)},
      {"stream_id", static_cast<uint32_t>(header_.stream_id)},
      {"task_type", static_cast<int64_t>(build_data_.semantic.task_type)},
      {"prof_ge_task_type", static_cast<int64_t>(build_data_.semantic.prof_ge_task_type)},
      {"op_impl_mode", static_cast<int64_t>(build_data_.semantic.op_impl_mode)},
      {"ir_inputs_num", static_cast<int64_t>(build_data_.custom_kernel.ir_inputs_num)},
      {"input_instance_info", RenderIrInstanceInfoArray(ast_, build_data_.custom_kernel.input_instance_infos)},
      {"ir_outputs_num", static_cast<int64_t>(build_data_.custom_kernel.ir_outputs_num)},
      {"output_instance_info", RenderIrInstanceInfoArray(ast_, build_data_.custom_kernel.output_instance_infos)},
      {"attrs", RenderAttrsArray(ast_, build_data_.custom_kernel.attrs)},
      {"attrs_size", static_cast<int64_t>(build_data_.custom_kernel.attrs.size())},
      // Callback 地址刷新：尾部追加，与 CustomDispatchInfo 字符串模板同步（两处漏改任一处会静默
      // 产生缺字段的初始化列表）。非 Callback 任务策略为 None、数组为空指针、长度为 0。
      {"args_refresh_strategy",
       ast_.StaticCast("CustomArgsRefreshStrategy", static_cast<int64_t>(build_data_.args_refresh_strategy))},
      {"task_index", static_cast<int64_t>(build_data_.task_index)},
      {"tensor_refresh_infos", RenderTensorRefreshInfoArray(ast_, build_data_.tensor_refresh_infos)},
      {"tensor_refresh_infos_num", static_cast<int64_t>(build_data_.tensor_refresh_infos.size())},
      // 声明式自定义算子追加；None/Callback 不直发 kernel，func_idx 用全 F 占位避免误用 0 号句柄
      {"func_idx", (build_data_.args_refresh_strategy == ArgsRefreshStrategy::kAnnotatedArgs)
                       ? Arg(static_cast<uint32_t>(build_data_.semantic.launch.func_handle_index))
                       : Arg("0xFFFFFFFFU")},
      {"block_dim", static_cast<uint32_t>(build_data_.semantic.launch.block_dim)},
  };
  auto custom_dispatch = ast_.DesignatedInit({{"custom", ast_.DesignatedInit(custom_fields)}});
  (void)fields.emplace_back("dispatch_info", custom_dispatch);

  return SUCCESS;
}

std::string CustomTaskCodeBuilder::GetFuncName() const {
  return kDispatchFuncName;
}

void CustomTaskCodeBuilder::AssignTaskLocalIoNames() {
  const std::string task_prefix = "op" + std::to_string(header_.op_index);
  for (size_t i = 0U; i < build_data_.semantic.input_addrs.size(); ++i) {
    if (build_data_.semantic.input_addrs[i].tensor_info.has_value()) {
      build_data_.semantic.input_addrs[i].symbol_hint = task_prefix + "_input" + std::to_string(i);
    }
  }
  for (size_t i = 0U; i < build_data_.semantic.output_addrs.size(); ++i) {
    if (build_data_.semantic.output_addrs[i].tensor_info.has_value()) {
      build_data_.semantic.output_addrs[i].symbol_hint = task_prefix + "_output" + std::to_string(i);
    }
  }
}

Status CustomTaskCodeBuilder::BuildCustomKernelIrInfo(const OpDescPtr &op_desc) {
  GE_ASSERT_NOTNULL(op_desc);
  auto &custom_kernel = build_data_.custom_kernel;

  const size_t ir_inputs_num = op_desc->GetIrInputs().size();
  const auto input_ir_map = OpDescUtils::GetInputIrIndexes2InstanceIndexesPairMap(op_desc);
  if ((ir_inputs_num > 0U) && (!input_ir_map.empty())) {
    custom_kernel.ir_inputs_num = static_cast<uint32_t>(ir_inputs_num);
    custom_kernel.input_instance_infos.reserve(ir_inputs_num);
    uint32_t instance_start = 0U;
    for (size_t i = 0U; i < ir_inputs_num; ++i) {
      const auto iter = input_ir_map.find(i);
      const uint32_t instance_num = (iter != input_ir_map.cend()) ? static_cast<uint32_t>(iter->second.second) : 0U;
      custom_kernel.input_instance_infos.push_back({instance_start, instance_num});
      instance_start += instance_num;
    }
  } else {
    // 无 IR 原型信息时回退为“一对一”映射，保证执行期仍可解析输入
    const size_t fallback_num = build_data_.semantic.input_addrs.size();
    custom_kernel.ir_inputs_num = static_cast<uint32_t>(fallback_num);
    custom_kernel.input_instance_infos.reserve(fallback_num);
    for (size_t i = 0U; i < fallback_num; ++i) {
      custom_kernel.input_instance_infos.push_back({static_cast<uint32_t>(i), 1U});
    }
  }

  const size_t ir_outputs_num = op_desc->GetIrOutputs().size();
  const auto output_ir_map = OpDescUtils::GetOutputIrIndexes2InstanceIndexesPairMap(op_desc);
  if ((ir_outputs_num > 0U) && (!output_ir_map.empty())) {
    custom_kernel.ir_outputs_num = static_cast<uint32_t>(ir_outputs_num);
    custom_kernel.output_instance_infos.reserve(ir_outputs_num);
    uint32_t instance_start = 0U;
    for (size_t i = 0U; i < ir_outputs_num; ++i) {
      const auto iter = output_ir_map.find(i);
      const uint32_t instance_num = (iter != output_ir_map.cend()) ? static_cast<uint32_t>(iter->second.second) : 0U;
      custom_kernel.output_instance_infos.push_back({instance_start, instance_num});
      instance_start += instance_num;
    }
  } else {
    const size_t fallback_num = build_data_.semantic.output_addrs.size();
    custom_kernel.ir_outputs_num = static_cast<uint32_t>(fallback_num);
    custom_kernel.output_instance_infos.reserve(fallback_num);
    for (size_t i = 0U; i < fallback_num; ++i) {
      custom_kernel.output_instance_infos.push_back({static_cast<uint32_t>(i), 1U});
    }
  }

  GE_ASSERT_SUCCESS(SerializeIrAttrs(op_desc, custom_kernel.attrs));
  GELOGI("[OM2] Custom kernel IR info: op=%s, ir_inputs_num=%u, ir_outputs_num=%u, attrs_size=%zu",
         header_.op_name.c_str(), custom_kernel.ir_inputs_num, custom_kernel.ir_outputs_num,
         custom_kernel.attrs.size());
  return SUCCESS;
}

void CustomTaskCodeBuilder::InitArgsTableEntry(const TaskSemanticContributeContext &context, const uint64_t args_size) {
  args_table_entry_ =
      TaskCodeBuilderUtil::InitArgsTableEntry(context, build_data_.semantic.args_table_entry, args_size);
}

Status CustomTaskCodeBuilder::RenderDispatchCustomKernel(const VarRef &op, const VarRef &ctx,
                                                         std::vector<DeclNode *> &items, const char *func_name) const {
  std::vector<BodyItem> body;
  auto setup = RenderDispatchSetup(op, ctx);
  (void)body.insert(body.end(), setup.begin(), setup.end());
  body.push_back(RenderDispatchLoop(op, ctx));
  auto distribution = RenderDistribution(op, ctx);
  (void)body.insert(body.end(), distribution.begin(), distribution.end());
  auto launch_callback = HandleExecuteCallback(op, ctx);
  (void)body.insert(body.end(), launch_callback.begin(), launch_callback.end());
  return TaskCodeBuilderUtil::RenderDispatchFunc(ast_, func_name, body, items);
}

Status CustomTaskCodeBuilder::RenderDispatchCustomKernelAnnotated(const VarRef &op, const VarRef &ctx,
                                                                  std::vector<DeclNode *> &items,
                                                                  const char *func_name) const {
  auto custom = op.Arrow("dispatch_info").Attr("custom");
  auto stream = ctx.Attr("stream_list")[custom.Attr("stream_id")];
  auto args_info = ast_.Var("ArgsInfo *", "args_info");
  auto host_args = ast_.Var("uint8_t *", "host_args");
  auto a = ast_.Var("const auto &", "a");
  auto cfg_holder = ast_.Var("LaunchKernelCfgHolder", "cfg_holder");
  auto kernel_params = ast_.Var("GertModelLaunchKernelV2Params", "kernel_params");

  std::vector<BodyItem> body;
  // launch 配置整体取 LaunchKernelConfig 缺省值（AIC 引擎、schedule_mode 0、time_out -1、不预取、
  // 不额外申请本地内存），与 OM1 Annotated 直接下发的默认配置一致；不从 binary magic 推断引擎。
  body.push_back(ast_.VarDecl(cfg_holder));
  body.push_back(ast_.VarDecl(ast_.Var("LaunchKernelConfig", "launch_config"), ast_.InitList({})));
  body.push_back(
      ChkStatus(ast_.Call("AssembleLaunchConfig", {ast_.Var("", "cfg_holder"), ast_.Var("", "launch_config")})));
  body.push_back(ast_.VarDecl(args_info, ctx.Attr("args_table").Attr("GetArgsInfo")(custom.Attr("args_idx"))));
  body.push_back(ChkNotNull(args_info));
  // 初值写入目标：普通参数区 host 镜像（加载期解析逻辑地址写入，运行期由公共刷新表覆写可刷新槽，
  // Run 前 CopyArgsToDevice 整表上传；launch 绑定的是 dev_addr 指针，首刷在首轮执行前生效）
  body.push_back(ast_.VarDecl(host_args, ast_.ReinterpretCast("uint8_t *", args_info.Arrow("host_addr"))));
  body.push_back(ast_.Call("OM2_CHK_NOTNULL", {ast_.Var("", "host_args")}));
  // 上报向量与 io_tensors：dump/profiling 上报口径与 Eager 路径一致（复用 HandleInputOutputArg）
  body.push_back(ast_.VarDecl(ast_.Var("std::vector<gert::Tensor>", "io_tensors")));
  // 预留容量保证循环中 push_back 不扩容，避免 report_inputs/outputs 记录的元素指针失效
  body.push_back(ast_.Call("", {ast_.Var("", "io_tensors").Attr("reserve")(custom.Attr("args_info_num"))}));
  body.push_back(ast_.VarDecl(ast_.Var("std::vector<GertModelTaskIoEntry>", "report_inputs")));
  body.push_back(ast_.VarDecl(ast_.Var("std::vector<GertModelTaskIoEntry>", "report_outputs")));
  body.push_back(ast_.VarDecl(ast_.Var("std::vector<uint64_t>", "report_workspace_addrs")));
  body.push_back(ast_.VarDecl(ast_.Var("std::vector<uint64_t>", "report_workspace_sizes")));

  // 按声明槽序写初值：地址槽 ResolveOpAddr，标量槽保留原值，占位槽写 0；未知槽型响亮失败。
  // 槽偏移按声明槽序按 8 字节步进计算：OpArgInfo.data 是 union，非张量槽不会填充 tensor.args_offset，不能按槽型分支取值
  body.push_back(ast_.For(
      ast_.VarDecl("uint32_t", "j", ast_.UInt(0)), ast_.Var("", "j") < custom.Attr("args_info_num"),
      ast_.PostInc(ast_.Var("", "j")),
      std::initializer_list<BodyItem>{
          ast_.VarDecl(a, custom.Attr("args_info")[ast_.Var("", "j")]),
          ast_.VarDecl(ast_.Var("uint64_t", "_addr"), ast_.UInt(0)),
          ast_.Switch(
              ast_.Var("", "a").Attr("type"),
              std::vector<BodyItem>{
                  ast_.Case(ast_.Var("", "OP_ARG_INPUT")),
                  ast_.Case(ast_.Var("", "OP_ARG_OUTPUT")),
                  ast_.Case(ast_.Var("", "OP_ARG_CONST_TENSOR")),
                  ast_.Case(ast_.Var("", "OP_ARG_VAR_TENSOR")),
                  ast_.Block(HandleInputOutputArg(a, ctx, false)),
                  ast_.Case(ast_.Var("", "OP_ARG_WORKSPACE")),
                  ast_.Block({
                      ast_.Assign(
                          ast_.Var("", "_addr"),
                          ast_.ReinterpretCast(
                              "uint64_t",
                              ast_.Call("ResolveOpAddr", {a.Attr("addr").Attr("mem_src"), a.Attr("addr").Attr("index"),
                                                          a.Attr("addr").Attr("offset"), ctx.Attr("total_dev_mem_ptr"),
                                                          ctx.Attr("session_scope_mem_ptr"), ctx.Attr("constants"),
                                                          ctx.Attr("var_addrs"), ctx.Attr("ts_mem_ptrs")}))),
                      ast_.Var("", "report_workspace_addrs").PushBack(ast_.Var("", "_addr")),
                      ast_.Var("", "report_workspace_sizes").PushBack(a.Attr("data").Attr("tensor").Attr("size")),
                      ast_.Break(),
                  }),
                  ast_.Case(ast_.Var("", "OP_ARG_CUSTOM_VALUE")),
                  ast_.Block({
                      ast_.Assign(ast_.Var("", "_addr"), a.Attr("data").Attr("custom_value")),
                      ast_.Break(),
                  }),
                  ast_.Case(ast_.Var("", "OP_ARG_PLACEHOLDER")),
                  ast_.Case(ast_.Var("", "OP_ARG_OPTIONAL_EMPTY")),
                  ast_.Block({
                      ast_.Break(),  // _addr 初值 0 即占位语义
                  }),
                  ast_.Case(Arg(nullptr)),
                  ast_.Block({
                      ast_.Call("OM2_LOGE", {ast_.Str("DispatchCustomKernel(Annotated): unsupported "
                                                      "arg type %u for op %s."),
                                             a.Attr("type"), op.Arrow("op_name")}),
                      ast_.Return("ACL_ERROR_FAILURE"),
                  }),
              }),
          ChkStatus(MemcpyS(ast_.Var("", "host_args") + ast_.Var("", "static_cast<uint64_t>(j) * sizeof(uint64_t)"),
                            ast_.Sizeof(ast_.Var("", "_addr")), ast_.Var("", "_addr").Addr(),
                            ast_.Sizeof(ast_.Var("", "_addr")))),
      }));

  // 直接下发：不回调用户 Execute、不创建 Callback 状态/Handler；有 launch 回调走回调（复用
  // 既有 ACL_RT_LAUNCH_KERNEL_V2 kind），无回调直接 aclrtLaunchKernelV2
  body.push_back(ast_.BlankLine());
  body.push_back(ast_.Comment("direct kernel launch (refreshed via common args table, no user callback)"));
  body.push_back(ast_.VarDecl(ast_.Var("GertModelTaskDesc", "task_info")));
  bool is_need_va2pa = false;
  (void)rtNeedDevVA2PA(&is_need_va2pa);
  body.push_back(ChkStatus(ast_.Call(
      "AssembleOm2TaskInfo", {ast_.Var("", "task_info").Addr(),
                              op.Arrow("op_name"),
                              custom.Attr("op_type"),
                              ast_.UInt(0U),
                              custom.Attr("stream_id"),
                              custom.Attr("block_dim"),
                              ast_.UInt(0U),
                              ast_.Call("PtrToValue", {is_need_va2pa ? ast_.Var("", "args_info").Arrow("host_addr")
                                                                     : ast_.Var("", "args_info").Arrow("dev_addr")}),
                              ast_.Var("", "args_info").Arrow("size"),
                              ast_.Var("", "report_inputs").Data(),
                              ast_.StaticCast("uint64_t", ast_.Var("", "report_inputs").Size()),
                              ast_.Var("", "report_outputs").Data(),
                              ast_.StaticCast("uint32_t", ast_.Var("", "report_outputs").Size()),
                              ast_.Var("", "report_workspace_addrs").Data(),
                              ast_.Var("", "report_workspace_sizes").Data(),
                              ast_.StaticCast("uint32_t", ast_.Var("", "report_workspace_addrs").Size()),
                              custom.Attr("task_type"),
                              stream,
                              ast_.UInt(0U),
                              ast_.UInt(0U),
                              Arg(nullptr),
                              ast_.ULong(0U),
                              ast_.ULong(0U),
                              ast_.ULong(0U),
                              ast_.ULong(0U),
                              custom.Attr("op_impl_mode"),
                              custom.Attr("prof_ge_task_type"),
                              custom.Attr("block_dim")})));
  body.push_back(ChkStatus(ast_.Call(
      "aclrtStreamGetId", {ast_.Var("", "task_info").Attr("stream"),
                           ast_.ReinterpretCast("int32_t *", ast_.Var("", "task_info").Attr("stream_id").Addr())})));
  body.push_back(ast_.Assign(ast_.Var("", "task_info").Attr("task_raw_info"), Arg(nullptr)));
  body.push_back(ast_.VarDecl(kernel_params, ast_.InitList({})));
  body.push_back(ast_.Assign(kernel_params.Attr("func_handle"), ctx.Attr("func_handles")[custom.Attr("func_idx")]));
  body.push_back(ast_.Assign(kernel_params.Attr("block_dim"), custom.Attr("block_dim")));
  body.push_back(ast_.Assign(kernel_params.Attr("args_data"), ast_.Var("", "args_info").Arrow("dev_addr")));
  body.push_back(ast_.Assign(kernel_params.Attr("args_size"), ast_.Var("", "args_info").Arrow("size")));
  body.push_back(ast_.Assign(kernel_params.Attr("config"), ast_.Var("", "cfg_holder").Attr("cfg").Addr()));
  body.push_back(ast_.Assign(kernel_params.Attr("stream"), stream));
  body.push_back(
      ast_.If(ctx.Attr("launch_func") == "nullptr",
              {
                  ast_.Call("OM2_LOGI", {ast_.Str("DispatchCustomKernel(Annotated): launch kernel directly.")}),
                  ChkStatus(AclrtLaunchKernelV2(kernel_params.Attr("func_handle"), kernel_params.Attr("block_dim"),
                                                kernel_params.Attr("args_data"), kernel_params.Attr("args_size"),
                                                kernel_params.Attr("config"), kernel_params.Attr("stream"))),
                  ast_.Return("ACL_SUCCESS"),
              }));
  body.push_back(ast_.VarDecl(ast_.Var("GertModelTaskLaunchParams", "launch_params"), ast_.InitList({})));
  body.push_back(ast_.Assign(ast_.Var("", "launch_params").Attr("launch_kernel_v2_params"), kernel_params));
  body.push_back(ast_.VarDecl(ast_.Var("GertModelTaskLaunchInfo", "launch_info"),
                              ast_.DesignatedInit({{"launch_type", ast_.Var("", "ACL_RT_LAUNCH_KERNEL_V2")},
                                                   {"task_info", ast_.Var("", "task_info").Addr()},
                                                   {"launch_params", ast_.Var("", "launch_params").Addr()}})));
  body.push_back(ast_.Call("OM2_LOGI", {ast_.Str("DispatchCustomKernel(Annotated): launch kernel by callback.")}));
  body.push_back(
      ChkStatus(ast_.Call("ctx.launch_func", {ctx.Attr("instance_handle"), ast_.Var("", "launch_info").Addr()})));
  body.push_back(ast_.Return("ACL_SUCCESS"));
  return TaskCodeBuilderUtil::RenderDispatchFunc(ast_, func_name, body, items);
}

std::vector<BodyItem> CustomTaskCodeBuilder::RenderDispatchSetup(const VarRef &op, const VarRef &ctx) const {
  return {
      ast_.VarDecl(
          ast_.Var("ArgsInfo *", "args_info"),
          ctx.Attr("args_table").Attr("GetArgsInfo")(op.Arrow("dispatch_info").Attr("custom").Attr("args_idx"))),
      ChkNotNull(ast_.Var("", "args_info")),
      // -- 声明 ordered_io_addrs 和 Report IO 向量 --
      ast_.VarDecl(ast_.Var("std::vector<gert::Tensor*>", "input_tensors")),
      ast_.VarDecl(ast_.Var("std::vector<gert::Tensor*>", "output_tensors")),
      ast_.VarDecl(ast_.Var("std::vector<gert::Tensor>", "io_tensors")),
      ast_.Call(
          "",
          {ast_.Var("", "io_tensors").Attr("reserve")(op.Arrow("dispatch_info").Attr("custom").Attr("args_info_num"))}),
      ast_.VarDecl(ast_.Var("std::vector<GertModelTaskIoEntry>", "report_inputs")),
      ast_.VarDecl(ast_.Var("std::vector<GertModelTaskIoEntry>", "report_outputs")),
      ast_.VarDecl(ast_.Var("std::vector<uint64_t>", "report_workspace_addrs")),
      ast_.VarDecl(ast_.Var("std::vector<uint64_t>", "report_workspace_sizes")),
  };
}

BodyItem CustomTaskCodeBuilder::RenderDispatchLoop(const VarRef &op, const VarRef &ctx) const {
  auto a = ast_.Var("const auto &", "a");
  return ast_.For(ast_.VarDecl("uint32_t", "j", ast_.UInt(0)),
                  ast_.Var("", "j") < op.Arrow("dispatch_info").Attr("custom").Attr("args_info_num"),
                  ast_.PostInc(ast_.Var("", "j")),
                  std::initializer_list<BodyItem>{
                      ast_.VarDecl(a, op.Arrow("dispatch_info").Attr("custom").Attr("args_info")[ast_.Var("", "j")]),
                      ast_.VarDecl(ast_.Var("uint64_t", "_addr"), ast_.UInt(0)),
                      ast_.Switch(ast_.Var("", "a").Attr("type"),
                                  std::vector<BodyItem>{
                                      // INPUT / OUTPUT / CONST_TENSOR → 共享 handler（内部根据 a.type 区分）
                                      ast_.Case(ast_.Var("", "OP_ARG_INPUT")),
                                      ast_.Case(ast_.Var("", "OP_ARG_OUTPUT")),
                                      ast_.Case(ast_.Var("", "OP_ARG_CONST_TENSOR")),
                                      ast_.Case(ast_.Var("", "OP_ARG_VAR_TENSOR")),
                                      ast_.Block(HandleInputOutputArg(a, ctx)),
                                      ast_.Case(Arg(nullptr)),
                                      ast_.Block({
                                          ast_.Break(),
                                      }),
                                  }),
                  });
}

std::vector<BodyItem> CustomTaskCodeBuilder::RenderDistribution(const VarRef &op, const VarRef &ctx) const {
  auto custom = op.Arrow("dispatch_info").Attr("custom");
  auto stream = ctx.Attr("stream_list")[custom.Attr("stream_id")];
  auto eager_context_holder = ast_.Var("auto", "eager_context_holder");
  auto eager_context = ast_.Var("auto", "eager_context");
  auto custom_op_ptr = ast_.Var("auto", "custom_op_ptr");
  auto eager_execute_op_ptr = ast_.Var("auto", "eager_execute_op_ptr");

  const bool support_callback = custom_needs_.has_callback_task;
  std::vector<BodyItem> items;
  items.push_back(ast_.BlankLine());
  items.push_back(ast_.Comment("construct EagerOpExecutionContext"));

  // workspace 容器与 args handler 的所有权在调用方。非 Callback 任务用分发函数内的栈上局部量，
  // 生命周期覆盖本次 Execute；Callback 任务改由 CustomTaskState 持久持有，供运行期逐轮刷新复用。
  // 策略按任务粒度运行期判定（desc.args_refresh_strategy），不能取首个任务实例的编译期策略。
  Arg allocator_arg;
  Arg ws_blocks_arg;
  Arg handler_arg;
  Arg is_callback_cond;
  if (support_callback) {
    is_callback_cond = Arg(custom.Attr("args_refresh_strategy") == ast_.Var("", "CustomArgsRefreshStrategy::Callback"));
    items.push_back(ast_.VarDecl(ast_.Var("std::vector<gert::GertMemBlock *>", "workspace_blocks")));
    items.push_back(ast_.VarDecl(ast_.Var("std::unique_ptr<SinkOnlyAllocator>", "local_allocator")));
    items.push_back(ast_.VarDecl(ast_.Var("std::unique_ptr<CustomTaskState>", "task_state")));
    items.push_back(ast_.VarDecl(ast_.Var("SinkOnlyAllocator *", "allocator"), nullptr));
    items.push_back(ast_.VarDecl(ast_.Var("std::vector<gert::GertMemBlock *> *", "workspace_blocks_ptr"),
                                 ast_.Var("", "&workspace_blocks")));
    items.push_back(ast_.VarDecl(ast_.Var("void *", "args_handler_raw"), nullptr));
    items.push_back(ast_.If(
        is_callback_cond,
        {
            // Handler 必须先于 BuildKernelContextHolder 创建：它是 context 的 kArgsHandler 附加输出槽内容。
            ast_.Call("OM2_CHK_NOTNULL", {ctx.Attr("create_args_handler")}),
            ChkStatus(
                ast_.Var("", "ctx.create_args_handler(&ctx.args_table, AllocateOm2ArgsBuffer, &args_handler_raw)")),
            ast_.Call("OM2_CHK_NOTNULL", {ast_.Var("", "args_handler_raw")}),
            ast_.Assign(ast_.Var("", "task_state"), ast_.Call("std::make_unique<CustomTaskState>", {})),
            ast_.Var("",
                     "task_state->allocator = std::make_unique<SinkOnlyAllocator>("
                     "ctx.dev_dynamic_mem_ptrs)"),
            // Deleter 按值缓存 destroy 回调，故不依赖 callbacks_ 存活；失败提前返回时由 unique_ptr 自动销毁 Handler
            ast_.Var("",
                     "task_state->args_handler = Om2ArgsHandlerHandle(args_handler_raw, "
                     "Om2ArgsHandlerDeleter{ctx.destroy_args_handler})"),
            ast_.Assign(ast_.Var("", "allocator"), ast_.Var("", "task_state->allocator.get()")),
            ast_.Assign(ast_.Var("", "workspace_blocks_ptr"), ast_.Var("", "&task_state->workspace_blocks")),
        },
        {
            ast_.Assign(ast_.Var("", "local_allocator"),
                        ast_.Call("std::make_unique<SinkOnlyAllocator>", {ctx.Attr("dev_dynamic_mem_ptrs")})),
            ast_.Assign(ast_.Var("", "allocator"), ast_.Var("", "local_allocator.get()")),
        }));
    allocator_arg = Arg(ast_.Var("", "allocator"));
    ws_blocks_arg = Arg(ast_.Var("", "workspace_blocks_ptr"));
    handler_arg = Arg(ast_.Var("", "args_handler_raw"));
  } else {
    auto allocator = ast_.Var("auto", "allocator");
    items.push_back(ast_.VarDecl(ast_.Var("std::vector<gert::GertMemBlock *>", "workspace_blocks")));
    items.push_back(
        ast_.VarDecl(allocator, ast_.Call("std::make_unique<SinkOnlyAllocator>", {ctx.Attr("dev_dynamic_mem_ptrs")})));
    allocator_arg = Arg(allocator.Attr("get()"));
    ws_blocks_arg = Arg(ast_.Var("", "&workspace_blocks"));
    handler_arg = Arg(ast_.Var("", "nullptr"));
  }

  items.push_back(ast_.VarDecl(
      eager_context_holder,
      ast_.Call("BuildKernelContextHolder",
                {op.Arrow("op_name"), op.Arrow("dispatch_info").Attr("custom").Addr(), ast_.Var("", "input_tensors"),
                 ast_.Var("", "output_tensors"), allocator_arg, stream, ws_blocks_arg, handler_arg})));
  items.push_back(ast_.VarDecl(
      eager_context, ast_.ReinterpretCast("gert::EagerOpExecutionContext *", eager_context_holder.Attr("context_"))));

  items.push_back(ast_.BlankLine());
  items.push_back(ast_.Comment("construct EagerExecuteOp"));
  items.push_back(ast_.VarDecl(custom_op_ptr, ast_.Call("ge::CustomOpFactory::CreateOrGetCustomOp",
                                                        {op.Arrow("dispatch_info").Attr("custom").Attr("op_type")})));
  items.push_back(ast_.Call("OM2_CHK_NOTNULL", {custom_op_ptr}));
  items.push_back(ast_.VarDecl(eager_execute_op_ptr, ast_.Call("dynamic_cast<ge::EagerExecuteOp *>", {custom_op_ptr})));
  items.push_back(ast_.If(eager_execute_op_ptr == "nullptr",
                          {ast_.Call("OM2_LOGE", {ast_.Str("%s is custom op but did not implement EagerExecuteOp."),
                                                  eager_context.Arrow("GetNodeType()")}),
                           ast_.Return("ACL_ERROR_FAILURE")}));

  if (support_callback) {
    items.push_back(ast_.BlankLine());
    items.push_back(ast_.Comment("persist per-task state for runtime args refresh"));
    // 加载期二次能力校验：编译期属性只保证 ArgsUpdater（GetArgsRefreshStrategy 不校验 EagerExecuteOp），
    // 此处再确认算子确实实现了 ArgsUpdater，否则运行期逐轮刷新无从回调。
    // move 转移 buffer 所有权，已有 Tensor 元素地址保持有效，故 context 中指向 io_tensors 元素的
    // 指针、以及 report_inputs/report_outputs 里的 GertModelTaskIoEntry 在 move 后仍然有效。
    items.push_back(ast_.If(
        is_callback_cond, {
                              ast_.Var("", "task_state->args_updater = dynamic_cast<ge::ArgsUpdater *>(custom_op_ptr)"),
                              ast_.Call("OM2_CHK_NOTNULL", {ast_.Var("", "task_state->args_updater")}),
                              ast_.Var("", "task_state->context_holder = std::move(eager_context_holder)"),
                              ast_.Var("", "task_state->io_tensors = std::move(io_tensors)"),
                              ast_.Call("OM2_CHK_NOTNULL", {ctx.Attr("custom_tasks")}),
                              ast_.VarDecl(ast_.Var("const uint32_t", "task_index"), custom.Attr("task_index")),
                              ast_.Call("OM2_CHK_TRUE", {ast_.Var("", "task_index < ctx.custom_tasks->size()")}),
                              ast_.Var("",
                                       "(*ctx.custom_tasks)[task_index] = CustomTaskStatePtr(task_state.release(), "
                                       "CustomTaskStateDeleter{DestroyCustomTaskState})"),
                          }));
  }

  items.push_back(ast_.BlankLine());
  items.push_back(ast_.Comment("execute custom kernel directly"));
  items.push_back(
      ast_.If(ctx.Attr("launch_func") == "nullptr",
              {
                  ast_.Call("OM2_LOGI", {ast_.Str("DispatchCustomKernel: Start to execute custom kernel directly.")}),
                  ChkStatus(ast_.Call("LaunchEagerExecuteOp", {eager_execute_op_ptr, eager_context})),
                  ast_.Return("ACL_SUCCESS"),
              }));
  return items;
}

std::vector<BodyItem> CustomTaskCodeBuilder::HandleExecuteCallback(const VarRef &op, const VarRef &ctx) const {
  auto custom = op.Arrow("dispatch_info").Attr("custom");
  auto task_type = custom.Attr("task_type");
  auto stream = ctx.Attr("stream_list")[custom.Attr("stream_id")];
  auto launch_params = ast_.Var("GertModelTaskLaunchParams", "launch_params");
  auto eager_context = ast_.Var("auto", "eager_context");
  auto eager_execute_op_ptr = ast_.Var("auto", "eager_execute_op_ptr");
  bool is_need_va2pa = false;
  (void)rtNeedDevVA2PA(&is_need_va2pa);

  return {
      ast_.BlankLine(),
      ast_.Comment("execute custom kernel by callback"),
      ast_.VarDecl(ast_.Var("GertModelTaskDesc", "task_info")),
      ChkStatus(ast_.Call("AssembleOm2TaskInfo",
                          {ast_.Var("", "task_info").Addr(),
                           op.Arrow("op_name"),
                           custom.Attr("op_type"),
                           ast_.UInt(0U),
                           custom.Attr("stream_id"),
                           ast_.UInt(0U),  // block-dim
                           ast_.UInt(0U),
                           ast_.Call("PtrToValue", {is_need_va2pa ? ast_.Var("", "args_info").Arrow("host_addr")
                                                                  : ast_.Var("", "args_info").Arrow("dev_addr")}),
                           ast_.Var("", "args_info").Arrow("size"),
                           ast_.Var("", "report_inputs").Data(),
                           ast_.StaticCast("uint64_t", ast_.Var("", "report_inputs").Size()),
                           ast_.Var("", "report_outputs").Data(),
                           ast_.StaticCast("uint32_t", ast_.Var("", "report_outputs").Size()),
                           ast_.Var("", "report_workspace_addrs").Data(),
                           ast_.Var("", "report_workspace_sizes").Data(),
                           ast_.StaticCast("uint32_t", ast_.Var("", "report_workspace_addrs").Size()),
                           task_type,
                           stream,
                           ast_.UInt(0U),
                           ast_.UInt(0U),
                           Arg(nullptr),
                           ast_.ULong(0U),
                           ast_.ULong(0U),
                           ast_.ULong(0U),
                           ast_.ULong(0U),
                           custom.Attr("op_impl_mode"),
                           custom.Attr("prof_ge_task_type"),
                           ast_.UInt(0U)})),
      ChkStatus(ast_.Call("aclrtStreamGetId",
                          {ast_.Var("", "task_info").Attr("stream"),
                           ast_.ReinterpretCast("int32_t *", ast_.Var("", "task_info").Attr("stream_id").Addr())})),
      ast_.Assign(ast_.Var("", "task_info").Attr("task_raw_info"), Arg(nullptr)),

      ast_.VarDecl(launch_params, ast_.InitList({})),
      ast_.Assign(launch_params.Attr("launch_custom_kernel_params").Attr("func_launch_custom_kernel"),
                  ast_.Var("", "LaunchEagerExecuteOp")),
      ast_.Assign(launch_params.Attr("launch_custom_kernel_params").Attr("eager_op"), eager_execute_op_ptr),
      ast_.Assign(launch_params.Attr("launch_custom_kernel_params").Attr("eager_op_context"), eager_context),

      ast_.VarDecl(ast_.Var("GertModelTaskLaunchInfo", "launch_info"),
                   ast_.DesignatedInit({{"launch_type", ast_.Var("", "ACL_RT_LAUNCH_CUSTOM_KERNEL")},
                                        {"task_info", ast_.Var("", "task_info").Addr()},
                                        {"launch_params", launch_params.Addr()}})),
      ast_.Call("OM2_LOGI", {ast_.Str("DispatchCustomKernel: Start to execute custom kernel launch callback.")}),
      ChkStatus(ast_.Call("ctx.launch_func", {ctx.Attr("instance_handle"), ast_.Var("", "launch_info").Addr()})),
  };
}

std::vector<BodyItem> CustomTaskCodeBuilder::HandleInputOutputArg(const VarRef &a, const VarRef &ctx,
                                                                  const bool need_eager_tensors) const {
  std::vector<BodyItem> body = {
      ast_.Assign(ast_.Var("", "_addr"),
                  ast_.Call("PtrToValue",
                            {ast_.Call("ResolveOpAddr", {a.Attr("addr").Attr("mem_src"), a.Attr("addr").Attr("index"),
                                                         a.Attr("addr").Attr("offset"), ctx.Attr("total_dev_mem_ptr"),
                                                         ctx.Attr("session_scope_mem_ptr"), ctx.Attr("constants"),
                                                         ctx.Attr("var_addrs"), ctx.Attr("ts_mem_ptrs")})})),
      ast_.Var("", "io_tensors")
          .PushBack(ast_.Call(
              "BuildTensor",
              {ast_.ReinterpretCast("void *", ast_.Var("", "_addr")), a.Attr("data").Attr("tensor").Attr("size"),
               a.Attr("data").Attr("tensor").Attr("data_type"), a.Attr("data").Attr("tensor").Attr("format"),
               a.Attr("data").Attr("tensor").Attr("shape"), a.Attr("data").Attr("tensor").Attr("shape_dims")})),
      ast_.VarDecl(
          ast_.Var("GertModelTaskIoEntry", "_entry"),
          ast_.InitList({ast_.Var("", "sizeof(GertModelTaskIoEntry)"), ast_.Var("", "io_tensors").Attr("back")().Addr(),
                         a.Attr("data").Attr("tensor").Attr("args_offset")})),
  };
  const auto report_input = ast_.Var("", "report_inputs").PushBack(ast_.Var("", "_entry"));
  const auto report_output = ast_.Var("", "report_outputs").PushBack(ast_.Var("", "_entry"));
  const auto is_input_arg =
      a.Attr("type") == ast_.Var("", "OP_ARG_INPUT") || a.Attr("type") == ast_.Var("", "OP_ARG_CONST_TENSOR");
  const auto is_output_arg = a.Attr("type") == ast_.Var("", "OP_ARG_OUTPUT");
  const auto warn_unknown_arg =
      ast_.Call("OM2_LOGW",
                {ast_.Str("DispatchCustomKernel: unexpected arg type %d without input/output direction, skip report."),
                 a.Attr("type")});
  if (need_eager_tensors) {
    body.push_back(ast_.If(
        is_input_arg,
        {report_input, ast_.Var("", "input_tensors").PushBack(ast_.Var("", "io_tensors").Attr("back")().Addr())},
        {ast_.If(
            is_output_arg,
            {report_output, ast_.Var("", "output_tensors").PushBack(ast_.Var("", "io_tensors").Attr("back")().Addr())},
            {warn_unknown_arg})}));
  } else {
    body.push_back(
        ast_.If(is_input_arg, {report_input}, {ast_.If(is_output_arg, {report_output}, {warn_unknown_arg})}));
  }
  body.push_back(ast_.Break());
  return body;
}

REGISTER_TASK_CODE_BUILDER(MODEL_TASK_CUSTOM_KERNEL, CustomTaskCodeBuilder);
}  // namespace ge
