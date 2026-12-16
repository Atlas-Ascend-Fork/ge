/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "exe_graph/runtime/eager_op_execution_context.h"
#include <cinttypes>
#include "exe_graph/lowering/shape_utils.h"
#include "exe_graph/runtime/kernel_args.h"
#include "framework/runtime/args_handler.h"
#include "framework/runtime/attached_stream_provider.h"
#include "framework/runtime/custom_op_context_info.h"
#include "graph/ge_context.h"
#include "graph/utils/op_desc_utils.h"
#include "exe_graph/runtime/gert_mem_allocator.h"
#include "common/checker.h"
#include "graph/operator_factory.h"
#include "graph/utils/math_util.h"
#include "graph/op_desc.h"

namespace gert {
namespace {
constexpr size_t kMemAlignment = 512U;
constexpr uint64_t kIsStaticModel = 1U;
void SetTensorDesc(const StorageShape &shape, const StorageFormat &format, ge::DataType dtype, Tensor *dst) {
  auto &storage_shape = dst->MutableStorageShape();
  storage_shape = shape.GetStorageShape();
  auto &origin_shape = dst->MutableOriginShape();
  origin_shape = shape.GetOriginShape();
  dst->SetStorageFormat(format.GetStorageFormat());
  dst->SetOriginFormat(format.GetOriginFormat());
  dst->SetDataType(dtype);
}
ge::OpDescPtr GetOpDescPtr(const EagerOpExecutionContext &ctx) {
  const auto node_type = ctx.GetNodeType();
  auto const node_op = ge::OperatorFactory::CreateOperator("_", node_type);
  if (node_op.IsEmpty()) {
    GELOGW("Failed to get op from OperatorFactory. opType: %s", node_type);
    return nullptr;
  }
  GELOGD("Get op from OperatorFactory succeeded. opType is %s", node_type);
  auto op_desc = ge::OpDescUtils::GetOpDescFromOperator(node_op);
  return op_desc;
}
}  // namespace

rtStream EagerOpExecutionContext::GetStream() const {
  auto start_index = GetAdditionalInputStartIndex();
  GE_ASSERT_TRUE(start_index >= 0);

  const auto av = GetInput(start_index + static_cast<int64_t>(AdditionalInputIndex::kStream));
  GE_ASSERT_NOTNULL(av);
  return av->GetValue<rtStream>();
}

Tensor *EagerOpExecutionContext::MallocOutputTensor(size_t index, const StorageShape &shape,
                                                    const StorageFormat &format, ge::DataType dtype) {
  auto additional_start_index = GetAdditionalInputStartIndex();
  GE_ASSERT_TRUE(additional_start_index >= 0);
  auto gert_allocator = GetInputValue<GertAllocator *>(additional_start_index +
                                                       static_cast<int64_t>(AdditionalInputIndex::kDeviceAllocator));
  GE_ASSERT_NOTNULL(gert_allocator);

  auto op_desc = GetOpDescPtr(*this);
  if (op_desc != nullptr) {
    auto output_name = op_desc->GetOutputNameByIndex(index);
    GE_ASSERT_TRUE(op_desc->GetInputIndexByName(output_name) == -1, "[MallocOutputTensor] output name exists in input");
  }

  auto output_tensor = GetOutputPointer<Tensor>(index);
  GE_ASSERT_NOTNULL(output_tensor);

  SetTensorDesc(shape, format, dtype, output_tensor);
  const auto &storage_shape = shape.GetStorageShape();
  const TensorData &tensor_data = output_tensor->GetTensorData();
  uint64_t aligned_tensor_size = 0U;
  GE_ASSERT_SUCCESS(CalcAlignedSizeByShape(storage_shape, dtype, aligned_tensor_size));
  // 静态场景下内存地址已赋值且尺寸足够, 不需要去Malloc
  // 注意：静态图逻辑地址可能是合法的0（偏移），不能用 GetAddr() != nullptr 判断
  // 动态 shape 场景下本接口每轮执行都会被调用，输出 Tensor 随节点 context 跨轮驻留，
  // 已有内存可能是上一轮按更小 shape 分配的；尺寸不足时必须重新分配，否则算子会按本轮
  // shape 向过小的缓冲区写出界，且输出拷贝阶段会因 buffer 不足失败。
  // 复用时要求容量覆盖对齐后的尺寸（含设备 padding），仅覆盖逻辑字节数时仍需重新分配。
  // 未提供 kContextInfo 槽（has_static_model_flag 为 false）时仅对应 OM2 静态图路径，直接按静态图复用。
  // 已知限制：TensorData::Free() 不重置 size_，调用方主动释放过该输出内存时本判据无法识别。
  uint64_t is_static_model = 0U;
  const bool has_static_model_flag = GetContextValue(ContextParam::kStaticModel, is_static_model);
  if ((!has_static_model_flag) || (is_static_model == kIsStaticModel)) {
    GELOGD(
        "MallocOutputTensor: op=%s, output_index=%zu, static model, reuse existing tensor_data. existing_size=%zu "
        "bytes, aligned_tensor_size=%" PRIu64 " bytes, has_static_model_flag=%d",
        GetNodeName(), index, tensor_data.GetSize(), aligned_tensor_size, static_cast<int32_t>(has_static_model_flag));
    return output_tensor;
  }
  if ((tensor_data.GetSize() > 0U) && (tensor_data.GetSize() >= static_cast<size_t>(aligned_tensor_size))) {
    GELOGD(
        "MallocOutputTensor: op=%s, output_index=%zu, existing tensor_data is sufficient, reuse it. existing_size=%zu "
        "bytes, aligned_tensor_size=%" PRIu64 " bytes",
        GetNodeName(), index, tensor_data.GetSize(), aligned_tensor_size);
    return output_tensor;
  }
  // 已有输出内存不可复用时，申请新内存并共享给 output_tensor。
  auto new_tensor_data = gert_allocator->MallocTensorDataFromL1(aligned_tensor_size);
  GE_ASSERT_TRUE((new_tensor_data.GetAddr() != nullptr) && (new_tensor_data.GetSize() > 0U),
                 "Malloc output tensor data failed, size: %" PRIu64 " bytes", aligned_tensor_size);
  GE_ASSERT_SUCCESS(output_tensor->MutableTensorData().ShareFrom(new_tensor_data));
  GELOGD("MallocOutputTensor: op=%s, output_index=%zu, aligned_tensor_size=%" PRIu64 ", size=%zu", GetNodeName(), index,
         aligned_tensor_size, output_tensor->GetTensorData().GetSize());
  return output_tensor;
}

Tensor *EagerOpExecutionContext::MakeOutputRefInput(size_t output_index, size_t input_index) const {
  auto additional_start_index = GetAdditionalInputStartIndex();
  GE_ASSERT_TRUE(additional_start_index >= 0);

  auto op_desc = GetOpDescPtr(*this);
  if (op_desc != nullptr) {
    auto input_name = op_desc->GetInputNameByIndex(input_index);
    auto output_name = op_desc->GetOutputNameByIndex(output_index);
    GE_ASSERT_TRUE(input_name == output_name, "[MakeOutputRefInput] output name does not exist in input");
  }
  auto *output_tensor = const_cast<Tensor *>(GetOutputPointer<Tensor>(output_index));
  GE_ASSERT_NOTNULL(output_tensor);

  auto input_tensor = GetInputPointer<Tensor>(input_index);
  GE_ASSERT_NOTNULL(input_tensor);
  SetTensorDesc(input_tensor->GetShape(), input_tensor->GetFormat(), input_tensor->GetDataType(), output_tensor);
  output_tensor->MutableTensorData().ShareFrom(input_tensor->GetTensorData());
  return output_tensor;
}

void *EagerOpExecutionContext::MallocWorkSpace(size_t size) {
  auto additional_input_index = GetAdditionalInputStartIndex();
  GE_ASSERT_TRUE(additional_input_index >= 0);
  auto gert_allocator = GetInputValue<GertAllocator *>(additional_input_index +
                                                       static_cast<int64_t>(AdditionalInputIndex::kDeviceAllocator));
  GE_ASSERT_NOTNULL(gert_allocator);

  auto additional_output_start = GetAdditionalOutputStartIndex();
  GE_ASSERT_TRUE(additional_output_start >= 0);
  auto memory_vec = GetOutputPointer<std::vector<GertMemBlock *>>(
      static_cast<size_t>(additional_output_start) + static_cast<size_t>(AdditionalOutputIndex::kWorkSpace));
  GE_ASSERT_NOTNULL(memory_vec);

  size_t aligned_size = size;
  GE_ASSERT_TRUE(!ge::RoundUpOverflow(size, kMemAlignment, aligned_size));
  auto mem_block = gert_allocator->Malloc(aligned_size);
  GE_ASSERT_NOTNULL(mem_block);
  (void)memory_vec->emplace_back(mem_block);
  return mem_block->GetAddr();
}

const KernelArgs *EagerOpExecutionContext::MallocReadOnlyDevArgs(void *host_args, size_t args_size) const {
  auto additional_output_start = GetAdditionalOutputStartIndex();
  GE_ASSERT_TRUE(additional_output_start >= 0);

  auto *chain = GetOutput(static_cast<size_t>(additional_output_start) +
                          static_cast<size_t>(AdditionalOutputIndex::kArgsHandler));
  GE_ASSERT_NOTNULL(chain);
  auto *handler = chain->GetValue<ArgsHandler *>();
  GE_ASSERT_NOTNULL(handler);

  return handler->MallocReadOnlyDevArgs(host_args, args_size);
}

bool EagerOpExecutionContext::GetContextValue(ContextParam key, uint64_t &value) const {
  const auto additional_output_start = GetAdditionalOutputStartIndex();
  if (additional_output_start < 0) {
    return false;
  }

  const auto *chain = GetOutput(static_cast<size_t>(additional_output_start) +
                                static_cast<size_t>(AdditionalOutputIndex::kContextInfo));
  if (chain == nullptr) {
    return false;
  }
  const auto *context_info = chain->GetValue<CustomOpContextInfo *>();
  if (context_info == nullptr) {
    return false;
  }
  return context_info->GetContextValue(key, value);
}

ge::graphStatus EagerOpExecutionContext::GetOption(const ge::AscendString &option_key,
                                                   ge::AscendString &option_value) const {
  std::string option_str;
  const auto ret = ge::GetContext().GetOption(option_key.GetString(), option_str);
  option_value = ge::AscendString(option_str.c_str());
  return ret;
}

rtStream EagerOpExecutionContext::RequestAttachedStream(const ge::AscendString &key, uint32_t flags) {
  const auto additional_output_start = GetAdditionalOutputStartIndex();
  GE_ASSERT_TRUE(additional_output_start >= 0);

  // 与GetContextValue同路径：统一从上下文伴生对象取"框架注入的上下文能力"
  const auto *chain = GetOutput(static_cast<size_t>(additional_output_start) +
                                static_cast<size_t>(AdditionalOutputIndex::kContextInfo));
  GE_ASSERT_NOTNULL(chain);
  auto *context_info = chain->GetValue<CustomOpContextInfo *>();
  GE_ASSERT_NOTNULL(context_info);

  // 未装入provider属正常降级场景（如声明式算子），静默返回nullptr
  auto *provider = context_info->GetAttachedStreamProvider();
  if (provider == nullptr) {
    return nullptr;
  }
  return provider->RequestAttachedStream(key, flags);
}

}  // namespace gert
