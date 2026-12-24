/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef OM2_KERNEL_MEMORY_H_
#define OM2_KERNEL_MEMORY_H_

namespace om2 {
namespace {
namespace builtin {
#if defined(OM2_RUNTIME_GERT_TENSOR_DATA)
static inline aclError InitEmptyBatchHbmOutput(gert::Chain &chain, size_t) {
  auto storage = gert::ContinuousVector::Create<gert::GertTensorData *>(0U);
  if (storage == nullptr) {
    return kFailed;
  }
  reinterpret_cast<gert::ContinuousVector *>(storage.get())->SetSize(0U);
  chain.SetWithDefaultDeleter<uint8_t[]>(storage.release());
  return kOk;
}

static inline aclError InitLightweightBatchHbmOutput(gert::Chain &chain, size_t) {
  const auto *funcs = gert::KernelRegistry::GetInstance().FindKernelFuncs("AllocBatchHbm");
  if (funcs == nullptr || funcs->outputs_creator == nullptr) {
    return kFailed;
  }
  // KernelRunContext already contains one value slot; no trailing allocation is needed.
  gert::KernelContext context{};
  auto *run_context = context.GetContext();
  run_context->input_size = 0U;
  run_context->output_size = 1U;
  run_context->output_start = run_context->values;
  run_context->values[0U] = reinterpret_cast<AsyncAnyValue *>(&chain);
  if (funcs->outputs_creator(nullptr, &context) != ge::GRAPH_SUCCESS) {
    return kFailed;
  }
  auto *addrs = chain.GetPointer<gert::TypedContinuousVector<gert::GertTensorData *>>();
  if (addrs == nullptr) {
    return kFailed;
  }
  addrs->SetSize(0U);
  return kOk;
}
#endif

}  // namespace builtin
}  // namespace

#if defined(OM2_RUNTIME_FREE_BATCH)
OM2_PRIVATE int32_t FreeLightweightBatchHbm(gert::Chain &chain) {
  auto *addrs = chain.GetPointer<gert::TypedContinuousVector<gert::GertTensorData *>>();
  if (addrs == nullptr) {
    return kFailed;
  }
  if (OM2_LIKELY(addrs->GetSize() == 0U)) {
    return kOk;
  }
  auto **data = addrs->MutableData();
  if (data == nullptr) {
    return kFailed;
  }
  for (size_t i = 0U; i < addrs->GetSize(); ++i) {
    if (data[i] != nullptr) {
      (void)data[i]->Free();
    }
  }
  addrs->SetSize(0U);
  return kOk;
}
#endif

#if defined(OM2_RUNTIME_ALLOC_BATCH)
OM2_PRIVATE int32_t AllocLightweightBatchHbm(const gert::Chain &allocator_chain, const gert::Chain &sizes_chain,
                                             gert::Chain &addrs_chain) {
  auto *allocator = allocator_chain.GetValue<gert::GertAllocator *>();
  const auto *sizes = sizes_chain.GetPointer<gert::TypedContinuousVector<size_t>>();
  auto *addrs = addrs_chain.GetPointer<gert::TypedContinuousVector<gert::GertTensorData *>>();
  if (allocator == nullptr || sizes == nullptr || addrs == nullptr) {
    return kFailed;
  }
  if (OM2_LIKELY((sizes->GetSize() == 0U) && (addrs->GetSize() == 0U))) {
    return kOk;
  }
  if (sizes->GetSize() > addrs->GetCapacity()) {
    return kFailed;
  }
  if (FreeLightweightBatchHbm(addrs_chain) != kOk) {
    return kFailed;
  }
  const auto *sizes_data = sizes->GetData();
  auto **addrs_data = addrs->MutableData();
  if (sizes_data == nullptr || addrs_data == nullptr) {
    return kFailed;
  }
  for (size_t i = 0U; i < sizes->GetSize(); ++i) {
    const auto placement = allocator->GetPlacement();
    if (sizes_data[i] == 0U) {
      // GertTensorData's owning constructor is hidden in Release runtimes.
      (void)addrs_data[i]->Free();
      (void)addrs_data[i]->MutableTensorData().SetAddr(nullptr, nullptr);
      addrs_data[i]->SetSize(0U);
      addrs_data[i]->SetPlacement(placement);
      addrs->SetSize(i + 1U);
      continue;
    }
    *addrs_data[i] = allocator->MallocTensorData(sizes_data[i]);
    addrs->SetSize(i + 1U);
    if (addrs_data[i]->GetGertMemBlock() == nullptr || addrs_data[i]->GetAddr() == nullptr) {
      (void)addrs_data[i]->Free();
      addrs->SetSize(i);
      (void)FreeLightweightBatchHbm(addrs_chain);
      return kFailed;
    }
  }
  return kOk;
}
#endif

#if defined(OM2_RUNTIME_FREE_MEMORY)
OM2_PRIVATE int32_t FreeLightweightMemory(gert::Chain &chain) {
  auto *data = chain.GetPointer<gert::GertTensorData>();
  return data == nullptr ? kFailed : ToAclStatus(data->Free());
}
#endif

#if defined(OM2_RUNTIME_FREE_TENSOR)
OM2_PRIVATE int32_t FreeLightweightTensorMemory(gert::Chain &chain) {
  auto *tensor = chain.GetPointer<gert::Tensor>();
  return tensor == nullptr ? kFailed : ToAclStatus(tensor->MutableTensorData().Free());
}
#endif

}  // namespace om2

#endif  // OM2_KERNEL_MEMORY_H_
