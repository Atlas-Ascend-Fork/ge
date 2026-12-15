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
#include "graph/error_codes.h"
#include "graph/utils/tensor_utils_ex.h"
#include <gtest/gtest.h>
#include "faker/allocator_faker.h"
#include "exe_graph/runtime/storage_shape.h"
#include "register/kernel_registry.h"
#include "rt_external.h"
#include "faker/kernel_run_context_faker.h"
#include "framework/runtime/custom_op_context_info.h"
#include "operator_reg.h"

namespace ge {
REG_OP(node)
    .INPUT(x, TensorType::ALL())
    .INPUT(y, TensorType::ALL())
    .OUTPUT(x, TensorType::ALL())
    .OUTPUT(z, TensorType::ALL())
    .OP_END_FACTORY_REG(node);
}

class CustomOpAllocatorFaker : public gert::AllocatorFaker {
 public:
  gert::TensorData MallocTensorDataFromL1(size_t size) override {
    return gert::TensorData(MallocL1(size), nullptr, size, gert::kOnDeviceHbm);
  }

 private:
  std::vector<std::unique_ptr<uint8_t[]>> l1_blocks_;

  gert::TensorAddress MallocL1(size_t size) {
    if (size == 0) {
      return nullptr;
    }
    auto block = std::make_unique<uint8_t[]>(size);
    gert::TensorAddress tensor_address = block.get();

    l1_blocks_.emplace_back(std::move(block));

    return tensor_address;
  }
};
class SinkOnlyAllocatorFaker : public gert::AllocatorFaker {
 public:
  gert::TensorData MallocTensorDataFromL1(size_t /* size */) override {
    ++malloc_l1_call_count_;
    return gert::TensorData();
  }

  size_t GetMallocL1CallCount() const {
    return malloc_l1_call_count_;
  }

 private:
  size_t malloc_l1_call_count_{0U};
};
namespace gert {
class EagerOpExecutionContextUT : public testing::Test {
 public:
  void SetUp() override {
    BuildIn2Out2Case();
    BuildDynamicInputCase();
  }
  void TearDown() override {
    in_2_out_2_case_.Finalize();
    dynamic_input_case_.Finalize();
  }
  struct ContextTestCaseHolder {
    // allocator 最后释放
    CustomOpAllocatorFaker gert_allocator;
    std::vector<gert::Tensor> input_tensors;
    std::vector<gert::Tensor> output_tensors;
    std::shared_ptr<std::vector<gert::GertMemBlock *>> workspace_mems;
    int32_t stream_int;
    CustomOpContextInfo context_info;
    FakeKernelContextHolder context_holder;
    void Finalize() {
      // release workspace
      for (auto mem_block : *workspace_mems) {
        mem_block->Free(0);
      }
    }
  };

 protected:
  ContextTestCaseHolder in_2_out_2_case_;
  ContextTestCaseHolder dynamic_input_case_;

 private:
  void BuildIn2Out2Case() {
    in_2_out_2_case_.input_tensors.resize(2);
    in_2_out_2_case_.input_tensors[0] = {{{8, 3, 224, 224}, {8, 1, 224, 224, 16}},   // shape
                                         {ge::FORMAT_NCHW, ge::FORMAT_NC1HWC0, {}},  // format
                                         kOnDeviceHbm,                               // placement
                                         ge::DT_FLOAT16,                             // data type
                                         (void *)0x12345};
    in_2_out_2_case_.input_tensors[1] = {{{2, 2, 3, 8}, {2, 2, 3, 8}},                // shape
                                         {ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ, {}},  // format
                                         kOnDeviceHbm,                                // placement
                                         ge::DT_FLOAT16,                              // data type
                                         (void *)0x234565};
    in_2_out_2_case_.output_tensors.resize(2);
    // 动态图场景：输出 tensor 由 CreateOutputTensors 构造，不预分配地址，size 为 0
    in_2_out_2_case_.output_tensors[0] = {{{8, 3, 224, 224}, {8, 1, 224, 224, 16}},    // shape
                                          {ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ, {}},  // format
                                          ge::DT_FLOAT16};                             // data type
    in_2_out_2_case_.output_tensors[1] = {{{8, 3, 224, 224}, {8, 1, 224, 224, 16}},    // shape
                                          {ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ, {}},  // format
                                          ge::DT_FLOAT16};                             // data type
    in_2_out_2_case_.stream_int = 1;
    in_2_out_2_case_.workspace_mems = std::make_shared<std::vector<gert::GertMemBlock *>>();
    in_2_out_2_case_.workspace_mems->reserve(1UL);
    in_2_out_2_case_.context_info.SetStaticModel(false);

    in_2_out_2_case_.context_holder =
        EagerOpExecutionContextFaker()
            .IrInstanceNum({1, 1})
            //.IrOutputInstanceNum({1, 1})
            .NodeIoNum(2, 2)
            .NodeInputTd(0, ge::DT_FLOAT16, ge::FORMAT_NCHW, ge::FORMAT_NC1HWC0)
            .NodeInputTd(1, ge::DT_FLOAT16, ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ)
            .NodeOutputTd(0, ge::DT_FLOAT16, ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ)
            .NodeOutputTd(1, ge::DT_FLOAT16, ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ)
            .InputTensor({&in_2_out_2_case_.input_tensors[0], &in_2_out_2_case_.input_tensors[1]})
            .OutputTensor({&in_2_out_2_case_.output_tensors[0], &in_2_out_2_case_.output_tensors[1]})
            .OutputMem(in_2_out_2_case_.workspace_mems)
            .ContextInfo(in_2_out_2_case_.context_info)
            .Allocator(&in_2_out_2_case_.gert_allocator)
            .Stream(static_cast<void *>(&in_2_out_2_case_.stream_int))
            .Build();
  }
  void BuildDynamicInputCase() {
    dynamic_input_case_.input_tensors.resize(2);
    dynamic_input_case_.input_tensors[0] = {{{8, 3, 224, 224}, {8, 1, 224, 224, 16}},   // shape
                                            {ge::FORMAT_NCHW, ge::FORMAT_NC1HWC0, {}},  // format
                                            kOnDeviceHbm,                               // placement
                                            ge::DT_FLOAT16,                             // data type
                                            (void *)0x12345};
    dynamic_input_case_.input_tensors[1] = {{{2, 2, 3, 8}, {2, 2, 3, 8}},                // shape
                                            {ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ, {}},  // format
                                            kOnDeviceHbm,                                // placement
                                            ge::DT_FLOAT16,                              // data type
                                            (void *)0x234565};
    dynamic_input_case_.output_tensors.resize(2);
    // 动态图场景：输出 tensor 由 CreateOutputTensors 构造，不预分配地址，size 为 0
    dynamic_input_case_.output_tensors[0] = {{{8, 3, 224, 224}, {8, 1, 224, 224, 16}},    // shape
                                             {ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ, {}},  // format
                                             ge::DT_FLOAT16};                             // data type
    dynamic_input_case_.output_tensors[1] = {{{8, 3, 224, 224}, {8, 1, 224, 224, 16}},    // shape
                                             {ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ, {}},  // format
                                             ge::DT_FLOAT16};                             // data type
    dynamic_input_case_.stream_int = 1;
    dynamic_input_case_.workspace_mems = std::make_shared<std::vector<gert::GertMemBlock *>>();
    dynamic_input_case_.workspace_mems->reserve(1UL);
    dynamic_input_case_.context_info.SetStaticModel(false);

    dynamic_input_case_.context_holder =
        EagerOpExecutionContextFaker()
            .IrInstanceNum({0, 2})
            //.IrOutputInstanceNum({1, 1})
            .NodeIoNum(2, 2)
            .NodeInputTd(0, ge::DT_FLOAT16, ge::FORMAT_NCHW, ge::FORMAT_NC1HWC0)
            .NodeInputTd(1, ge::DT_FLOAT16, ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ)
            .NodeOutputTd(0, ge::DT_FLOAT16, ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ)
            .NodeOutputTd(1, ge::DT_FLOAT16, ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ)
            .InputTensor({&dynamic_input_case_.input_tensors[0], &dynamic_input_case_.input_tensors[1]})
            .OutputTensor({&dynamic_input_case_.output_tensors[0], &dynamic_input_case_.output_tensors[1]})
            .OutputMem(dynamic_input_case_.workspace_mems)
            .ContextInfo(dynamic_input_case_.context_info)
            .Allocator(&dynamic_input_case_.gert_allocator)
            .Stream(static_cast<void *>(&dynamic_input_case_.stream_int))
            .Build();
  }
};

TEST_F(EagerOpExecutionContextUT, GetInputTensor) {
  auto context = in_2_out_2_case_.context_holder.GetContext<EagerOpExecutionContext>();

  ASSERT_NE(context, nullptr);
  auto tensor_1_in_context = context->GetInputTensor(0);
  ASSERT_NE(tensor_1_in_context, nullptr);
  EXPECT_EQ(tensor_1_in_context->GetOriginShape(), in_2_out_2_case_.input_tensors[0].GetOriginShape());
  EXPECT_EQ(tensor_1_in_context->GetStorageFormat(), in_2_out_2_case_.input_tensors[0].GetStorageFormat());
  EXPECT_EQ(tensor_1_in_context->GetAddr(), in_2_out_2_case_.input_tensors[0].GetAddr());

  auto tensor_2_in_context = context->GetInputTensor(1);
  ASSERT_NE(tensor_2_in_context, nullptr);
  EXPECT_EQ(tensor_2_in_context->GetOriginShape(), in_2_out_2_case_.input_tensors[1].GetOriginShape());
  EXPECT_EQ(tensor_2_in_context->GetStorageFormat(), in_2_out_2_case_.input_tensors[1].GetStorageFormat());
  EXPECT_EQ(tensor_2_in_context->GetAddr(), in_2_out_2_case_.input_tensors[1].GetAddr());

  EXPECT_EQ(context->GetStream(), &in_2_out_2_case_.stream_int);

  auto tensor_index_out_range_in_context = context->GetInputTensor(2);
  EXPECT_EQ(tensor_index_out_range_in_context, nullptr);
}

TEST_F(EagerOpExecutionContextUT, GetRequiredInputTensor) {
  auto context = in_2_out_2_case_.context_holder.GetContext<EagerOpExecutionContext>();

  ASSERT_NE(context, nullptr);
  auto tensor_1_in_context = context->GetRequiredInputTensor(0);
  ASSERT_NE(tensor_1_in_context, nullptr);
  EXPECT_EQ(tensor_1_in_context->GetOriginShape(), in_2_out_2_case_.input_tensors[0].GetOriginShape());
  EXPECT_EQ(tensor_1_in_context->GetStorageFormat(), in_2_out_2_case_.input_tensors[0].GetStorageFormat());
  EXPECT_EQ(tensor_1_in_context->GetAddr(), in_2_out_2_case_.input_tensors[0].GetAddr());
}

TEST_F(EagerOpExecutionContextUT, GetOptionalInputTensor) {
  auto dynamic_input_context = dynamic_input_case_.context_holder.GetContext<EagerOpExecutionContext>();
  ASSERT_NE(dynamic_input_context, nullptr);
  auto tensor_0_in_context = dynamic_input_context->GetOptionalInputTensor(0);
  ASSERT_EQ(tensor_0_in_context, nullptr);

  auto context = in_2_out_2_case_.context_holder.GetContext<EagerOpExecutionContext>();
  ASSERT_NE(context, nullptr);
  auto tensor_1_in_context = context->GetOptionalInputTensor(0);
  ASSERT_NE(tensor_1_in_context, nullptr);
  EXPECT_EQ(tensor_1_in_context->GetOriginShape(), in_2_out_2_case_.input_tensors[0].GetOriginShape());
  EXPECT_EQ(tensor_1_in_context->GetStorageFormat(), in_2_out_2_case_.input_tensors[0].GetStorageFormat());
  EXPECT_EQ(tensor_1_in_context->GetAddr(), in_2_out_2_case_.input_tensors[0].GetAddr());
}

TEST_F(EagerOpExecutionContextUT, GetDynamicInputTensor) {
  auto context = dynamic_input_case_.context_holder.GetContext<EagerOpExecutionContext>();

  ASSERT_NE(context, nullptr);
  ASSERT_NE(context->GetIrInputInstanceInfo(1), nullptr);
  EXPECT_EQ(context->GetIrInputInstanceInfo(1)->GetInstanceNum(), 2U);
  auto tensor_1_in_context = context->GetDynamicInputTensor(1, 1);
  ASSERT_NE(tensor_1_in_context, nullptr);
  EXPECT_EQ(tensor_1_in_context->GetOriginShape(), dynamic_input_case_.input_tensors[1].GetOriginShape());
  EXPECT_EQ(tensor_1_in_context->GetStorageFormat(), dynamic_input_case_.input_tensors[1].GetStorageFormat());
  EXPECT_EQ(tensor_1_in_context->GetAddr(), dynamic_input_case_.input_tensors[1].GetAddr());
}

TEST_F(EagerOpExecutionContextUT, MallocOutputTensorOk) {
  auto context = in_2_out_2_case_.context_holder.GetContext<EagerOpExecutionContext>();

  ASSERT_NE(context, nullptr);
  // origin shape 占 24B，storage shape 占 48B，跨越不同的 32B 对齐档位。
  std::initializer_list<int64_t> origin_shape = {2, 1, 3, 2};
  std::initializer_list<int64_t> storage_shape = {1, 2, 3, 4};
  const auto expected_size = 64U + static_cast<size_t>(ge::TensorUtilsEx::GetPaddingSize());
  auto output_tensor0 = context->MallocOutputTensor(1, {origin_shape, storage_shape},
                                                    {ge::FORMAT_ND, ge::FORMAT_ND, ExpandDimsType()}, ge::DT_FLOAT16);
  ASSERT_NE(output_tensor0, nullptr);
  EXPECT_EQ(output_tensor0->GetOriginShape(), origin_shape);
  EXPECT_EQ(output_tensor0->GetStorageShape(), storage_shape);
  EXPECT_EQ(output_tensor0->GetOriginFormat(), ge::FORMAT_ND);
  EXPECT_EQ(output_tensor0->GetStorageFormat(), ge::FORMAT_ND);
  EXPECT_EQ(output_tensor0->GetDataType(), ge::DT_FLOAT16);
  EXPECT_EQ(output_tensor0->GetSize(), expected_size);
  EXPECT_NE(output_tensor0->GetAddr(), nullptr);

  auto output_tensor_0_in_context = context->GetOutputTensor(1);
  ASSERT_NE(output_tensor_0_in_context, nullptr);
  EXPECT_EQ(output_tensor_0_in_context->GetOriginShape(), origin_shape);
  EXPECT_EQ(output_tensor_0_in_context->GetStorageShape(), storage_shape);
  EXPECT_EQ(output_tensor_0_in_context->GetOriginFormat(), ge::FORMAT_ND);
  EXPECT_EQ(output_tensor_0_in_context->GetStorageFormat(), ge::FORMAT_ND);
  EXPECT_EQ(output_tensor_0_in_context->GetDataType(), ge::DT_FLOAT16);
  EXPECT_EQ(output_tensor_0_in_context->GetSize(), expected_size);
  EXPECT_NE(output_tensor_0_in_context->GetAddr(), nullptr);
}

TEST_F(EagerOpExecutionContextUT, MallocOutputError) {
  auto context = in_2_out_2_case_.context_holder.GetContext<EagerOpExecutionContext>();

  ASSERT_NE(context, nullptr);
  std::initializer_list<int64_t> origin_shape = {2, 1, 3, 4};
  std::initializer_list<int64_t> storage_shape = {1, 2, 3, 4};
  auto output_tensor = context->MallocOutputTensor(0, {origin_shape, storage_shape},
                                                   {ge::FORMAT_ND, ge::FORMAT_ND, ExpandDimsType()}, ge::DT_FLOAT16);
  EXPECT_EQ(output_tensor, nullptr);
}

TEST_F(EagerOpExecutionContextUT, MallocOutputTensorNotReuseWorkspaceAddr) {
  auto context = in_2_out_2_case_.context_holder.GetContext<EagerOpExecutionContext>();
  ASSERT_NE(context, nullptr);
  ASSERT_EQ(in_2_out_2_case_.output_tensors[1].GetAddr(), nullptr);

  auto output_tensor = context->MallocOutputTensor(1, {{2, 2}, {2, 2}},
                                                   {ge::FORMAT_ND, ge::FORMAT_ND, ExpandDimsType()}, ge::DT_FLOAT16);
  ASSERT_NE(output_tensor, nullptr);
  auto output_addr = output_tensor->GetAddr();
  ASSERT_NE(output_addr, nullptr);
  EXPECT_EQ(output_tensor->GetSize(), 32U + static_cast<size_t>(ge::TensorUtilsEx::GetPaddingSize()));
  EXPECT_EQ(in_2_out_2_case_.workspace_mems->size(), 0UL);

  auto workspace_addr = context->MallocWorkSpace(512UL);
  ASSERT_NE(workspace_addr, nullptr);
  EXPECT_NE(output_addr, workspace_addr);
  EXPECT_EQ(in_2_out_2_case_.workspace_mems->size(), 1UL);
}

TEST_F(EagerOpExecutionContextUT, MallocFreeWorkSpaceOk) {
  auto context = in_2_out_2_case_.context_holder.GetContext<EagerOpExecutionContext>();
  ASSERT_NE(context, nullptr);

  auto block0 = context->MallocWorkSpace(1024);
  ASSERT_NE(block0, nullptr);

  auto block1 = context->MallocWorkSpace(1024);
  ASSERT_NE(block1, nullptr);

  auto kernel_context = reinterpret_cast<KernelContext *>(context);
  auto memory_vec = kernel_context->GetOutputPointer<std::vector<GertMemBlock *>>(context->GetComputeNodeOutputNum());
  ASSERT_NE(memory_vec, nullptr);
  EXPECT_EQ(memory_vec->size(), 2UL);
}

TEST_F(EagerOpExecutionContextUT, MakeOutputRefInput) {
  auto context = in_2_out_2_case_.context_holder.GetContext<EagerOpExecutionContext>();
  ASSERT_NE(context, nullptr);
  auto output_tensor = context->MakeOutputRefInput(0, 0);
  ASSERT_NE(output_tensor, nullptr);
  EXPECT_EQ(output_tensor->GetOriginShape(), in_2_out_2_case_.input_tensors[0].GetOriginShape());
  EXPECT_EQ(output_tensor->GetStorageFormat(), in_2_out_2_case_.input_tensors[0].GetStorageFormat());
  EXPECT_EQ(output_tensor->GetAddr(), in_2_out_2_case_.input_tensors[0].GetAddr());
}

TEST_F(EagerOpExecutionContextUT, MakeOutputRefInputError) {
  auto context = in_2_out_2_case_.context_holder.GetContext<EagerOpExecutionContext>();
  ASSERT_NE(context, nullptr);
  auto output_tensor = context->MakeOutputRefInput(1, 0);
  ASSERT_EQ(output_tensor, nullptr);
}

TEST_F(EagerOpExecutionContextUT, MallocOutputTensorReusesStaticOutputAtZeroOffset) {
  in_2_out_2_case_.context_info.SetStaticModel(true);
  auto *context = in_2_out_2_case_.context_holder.GetContext<EagerOpExecutionContext>();
  ASSERT_NE(context, nullptr);
  auto &existing_output = in_2_out_2_case_.output_tensors[1];
  // 静态图预赋值的逻辑偏移 0 和 48B 逻辑容量在调用后均应保留。
  constexpr size_t kLogicalSize = 48U;
  ASSERT_EQ(existing_output.GetAddr(), nullptr);
  existing_output.MutableTensorData().SetSize(kLogicalSize);

  auto *output = context->MallocOutputTensor(1, {{2, 1, 3, 4}, {1, 2, 3, 4}},
                                             {ge::FORMAT_ND, ge::FORMAT_ND, ExpandDimsType()}, ge::DT_FLOAT16);
  ASSERT_EQ(output, &existing_output);
  EXPECT_EQ(output->GetAddr(), nullptr);
  EXPECT_EQ(output->GetSize(), kLogicalSize);
}

TEST_F(EagerOpExecutionContextUT, MallocOutputTensorReallocatesWhenOnlyLogicalSizeFits) {
  auto *context = in_2_out_2_case_.context_holder.GetContext<EagerOpExecutionContext>();
  ASSERT_NE(context, nullptr);
  auto &existing_output = in_2_out_2_case_.output_tensors[1];
  constexpr size_t kLogicalSize = 48U;
  existing_output.MutableTensorData() = in_2_out_2_case_.gert_allocator.MallocTensorDataFromL1(kLogicalSize);
  const auto *existing_addr = existing_output.GetAddr();
  ASSERT_NE(existing_addr, nullptr);
  ASSERT_EQ(existing_output.GetSize(), kLogicalSize);

  auto *output = context->MallocOutputTensor(1, {{2, 1, 3, 4}, {1, 2, 3, 4}},
                                             {ge::FORMAT_ND, ge::FORMAT_ND, ExpandDimsType()}, ge::DT_FLOAT16);
  ASSERT_EQ(output, &existing_output);
  EXPECT_NE(output->GetAddr(), nullptr);
  EXPECT_NE(output->GetAddr(), existing_addr);
  EXPECT_EQ(output->GetSize(), 64U + static_cast<size_t>(ge::TensorUtilsEx::GetPaddingSize()));
}

// 已有容量大于对齐后容量时同样复用，且地址、size 均保持不变
TEST_F(EagerOpExecutionContextUT, MallocOutputTensorReuseWhenCapacityExceedsAlignedSize) {
  auto *context = in_2_out_2_case_.context_holder.GetContext<EagerOpExecutionContext>();
  ASSERT_NE(context, nullptr);
  auto &existing_output = in_2_out_2_case_.output_tensors[1];
  // 1024 个 float16 元素上一轮申请的 2048B + padding，本轮 24 个元素只需 64B + padding
  const auto large_capacity = 2048U + static_cast<size_t>(ge::TensorUtilsEx::GetPaddingSize());
  existing_output.MutableTensorData() = in_2_out_2_case_.gert_allocator.MallocTensorDataFromL1(large_capacity);
  const auto *existing_addr = existing_output.GetAddr();
  ASSERT_NE(existing_addr, nullptr);
  ASSERT_EQ(existing_output.GetSize(), large_capacity);

  auto *output = context->MallocOutputTensor(1, {{2, 1, 3, 4}, {1, 2, 3, 4}},
                                             {ge::FORMAT_ND, ge::FORMAT_ND, ExpandDimsType()}, ge::DT_FLOAT16);
  ASSERT_EQ(output, &existing_output);
  EXPECT_EQ(output->GetAddr(), existing_addr);
  EXPECT_EQ(output->GetSize(), large_capacity);
}

// 非零地址的预赋值缓冲区，容量恰好等于对齐后容量时也复用，不被 GetAddr() != nullptr 误导为需重新分配
TEST_F(EagerOpExecutionContextUT, MallocOutputTensorReuseExactAlignedCapacityAtNonZeroOffset) {
  in_2_out_2_case_.context_info.SetStaticModel(true);
  auto *context = in_2_out_2_case_.context_holder.GetContext<EagerOpExecutionContext>();
  ASSERT_NE(context, nullptr);
  auto &existing_output = in_2_out_2_case_.output_tensors[1];
  // 模拟静态图逻辑偏移 0x1000，容量恰好等于 48B 向上对齐再加 padding
  auto *kStaticOffset = reinterpret_cast<void *>(0x1000ULL);
  const auto aligned_capacity = 64U + static_cast<size_t>(ge::TensorUtilsEx::GetPaddingSize());
  existing_output.MutableTensorData() = gert::TensorData(kStaticOffset, nullptr, aligned_capacity, gert::kOnDeviceHbm);
  ASSERT_EQ(existing_output.GetAddr(), kStaticOffset);

  auto *output = context->MallocOutputTensor(1, {{2, 1, 3, 4}, {1, 2, 3, 4}},
                                             {ge::FORMAT_ND, ge::FORMAT_ND, ExpandDimsType()}, ge::DT_FLOAT16);
  ASSERT_EQ(output, &existing_output);
  EXPECT_EQ(output->GetAddr(), kStaticOffset);
  EXPECT_EQ(output->GetSize(), aligned_capacity);
}

// 动态 shape 场景：本接口每轮执行都会被调用，shape 变大时必须重新分配输出内存。
// 否则算子会按本轮 shape 向上一轮的旧缓冲区写出界（TensorData::Free() 不重置 size_，
// 仅凭 GetSize() > 0 判断会把过小的内存误判为可复用）。
TEST_F(EagerOpExecutionContextUT, MallocOutputTensorReallocWhenShapeGrows) {
  auto context = in_2_out_2_case_.context_holder.GetContext<EagerOpExecutionContext>();
  ASSERT_NE(context, nullptr);

  const auto padding_size = static_cast<size_t>(ge::TensorUtilsEx::GetPaddingSize());
  // 第 1 轮：24 个 float16 元素（逻辑 48B，向上对齐至 64B 后加 padding）
  auto *first = context->MallocOutputTensor(1, {{2, 1, 3, 4}, {1, 2, 3, 4}},
                                            {ge::FORMAT_ND, ge::FORMAT_ND, ExpandDimsType()}, ge::DT_FLOAT16);
  ASSERT_NE(first, nullptr);
  const auto *first_addr = first->GetAddr();
  ASSERT_NE(first_addr, nullptr);
  EXPECT_EQ(first->GetSize(), 64U + padding_size);

  // 第 2 轮：shape 增大到 1024 个元素（2048B + padding），必须重新分配
  auto *grown = context->MallocOutputTensor(1, {{1024}, {1024}}, {ge::FORMAT_ND, ge::FORMAT_ND, ExpandDimsType()},
                                            ge::DT_FLOAT16);
  ASSERT_NE(grown, nullptr);
  EXPECT_NE(grown->GetAddr(), first_addr);
  EXPECT_EQ(grown->GetSize(), 2048U + padding_size);
  EXPECT_EQ(grown->GetShapeSize(), 1024);

  // 第 3 轮：shape 变回小尺寸，已有内存足够，复用而不重新分配
  const auto *grown_addr = grown->GetAddr();
  auto *shrunk = context->MallocOutputTensor(1, {{2, 1, 3, 4}, {1, 2, 3, 4}},
                                             {ge::FORMAT_ND, ge::FORMAT_ND, ExpandDimsType()}, ge::DT_FLOAT16);
  ASSERT_NE(shrunk, nullptr);
  EXPECT_EQ(shrunk->GetAddr(), grown_addr);
  EXPECT_EQ(shrunk->GetSize(), 2048U + padding_size);
  EXPECT_EQ(shrunk->GetShapeSize(), 24);
}

// 模拟 OM2 静态路径：附加输出仅含 kWorkSpace/kArgsHandler 两槽、不含 kContextInfo 槽，
// 直接按静态图复用预赋值输出，不触发 SinkOnlyAllocator 重分配。
TEST_F(EagerOpExecutionContextUT, MallocOutputTensorReuseLogicalSizeWithoutContextInfoSlot) {
  SinkOnlyAllocatorFaker sink_allocator;
  int32_t stream_int = 1;
  std::vector<gert::GertMemBlock *> workspace_mems;
  std::vector<gert::Tensor> outputs(2);
  constexpr size_t kLogicalSize = 48U;
  auto *const preallocated_addr = reinterpret_cast<void *>(0x2000ULL);
  outputs[1] = {{{1, 2, 3, 4}, {1, 2, 3, 4}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, ge::DT_FLOAT16};
  outputs[1].MutableTensorData() = gert::TensorData(preallocated_addr, nullptr, kLogicalSize, gert::kOnDeviceHbm);

  // 附加输出仅 2 槽（kWorkSpace=0, kArgsHandler=1），与 OM2 BuildKernelContextHolder 布局一致
  auto context_holder =
      KernelRunContextFaker()
          .KernelIONum(2U + static_cast<size_t>(EagerOpExecutionContext::AdditionalInputIndex::kNum), 2U + 2U)
          .NodeIoNum(2U, 2U)
          .IrInstanceNum({1U, 1U})
          .Inputs({&in_2_out_2_case_.input_tensors[0], &in_2_out_2_case_.input_tensors[1], &sink_allocator,
                   static_cast<void *>(&stream_int)})
          .Outputs({&outputs[0], &outputs[1], &workspace_mems, nullptr})
          .Build();
  auto *context = context_holder.GetContext<EagerOpExecutionContext>();
  ASSERT_NE(context, nullptr);

  uint64_t is_static_model = 0U;
  EXPECT_FALSE(context->GetContextValue(ContextParam::kStaticModel, is_static_model));

  auto *output = context->MallocOutputTensor(1U, {{2, 1, 3, 4}, {1, 2, 3, 4}},
                                             {ge::FORMAT_ND, ge::FORMAT_ND, ExpandDimsType()}, ge::DT_FLOAT16);
  ASSERT_EQ(output, &outputs[1]);
  EXPECT_EQ(output->GetAddr(), preallocated_addr);
  EXPECT_EQ(output->GetSize(), kLogicalSize);
  EXPECT_EQ(output->GetOriginShape(), Shape({2, 1, 3, 4}));
  EXPECT_EQ(output->GetStorageShape(), Shape({1, 2, 3, 4}));
  EXPECT_EQ(output->GetDataType(), ge::DT_FLOAT16);
  EXPECT_EQ(sink_allocator.GetMallocL1CallCount(), 0U);
}

// kContextInfo 槽为空指针且预赋值逻辑偏移为 0（合法静态偏移）时，按静态图直接复用而不重分配
TEST_F(EagerOpExecutionContextUT, MallocOutputTensorReuseZeroOffsetWhenContextInfoIsNull) {
  SinkOnlyAllocatorFaker sink_allocator;
  int32_t stream_int = 1;
  auto workspace_mems = std::make_shared<std::vector<gert::GertMemBlock *>>();
  std::vector<gert::Tensor> outputs(2);
  constexpr size_t kLogicalSize = 48U;
  outputs[1] = {{{1, 2, 3, 4}, {1, 2, 3, 4}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, ge::DT_FLOAT16};
  outputs[1].MutableTensorData().SetSize(kLogicalSize);

  auto context_holder = EagerOpExecutionContextFaker()
                            .IrInstanceNum({1U, 1U})
                            .NodeIoNum(2U, 2U)
                            .InputTensor({&in_2_out_2_case_.input_tensors[0], &in_2_out_2_case_.input_tensors[1]})
                            .OutputTensor({&outputs[0], &outputs[1]})
                            .OutputMem(workspace_mems)
                            .Allocator(&sink_allocator)
                            .Stream(static_cast<void *>(&stream_int))
                            .Build();
  auto *context = context_holder.GetContext<EagerOpExecutionContext>();
  ASSERT_NE(context, nullptr);

  auto *output = context->MallocOutputTensor(1U, {{2, 1, 3, 4}, {1, 2, 3, 4}},
                                             {ge::FORMAT_ND, ge::FORMAT_ND, ExpandDimsType()}, ge::DT_FLOAT16);
  ASSERT_EQ(output, &outputs[1]);
  EXPECT_EQ(output->GetAddr(), nullptr);
  EXPECT_EQ(output->GetSize(), kLogicalSize);
  EXPECT_EQ(sink_allocator.GetMallocL1CallCount(), 0U);
}

// 无 kContextInfo 槽时即使输出为 0 字节空 Tensor（size == 0），也直接按静态图复用而不触发分配
TEST_F(EagerOpExecutionContextUT, MallocOutputTensorReuseEmptyOutputWithoutContextInfoSlot) {
  SinkOnlyAllocatorFaker sink_allocator;
  int32_t stream_int = 1;
  std::vector<gert::GertMemBlock *> workspace_mems;
  std::vector<gert::Tensor> outputs(2);
  outputs[1] = {{{0, 4}, {0, 4}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, ge::DT_FLOAT16};

  auto context_holder =
      KernelRunContextFaker()
          .KernelIONum(2U + static_cast<size_t>(EagerOpExecutionContext::AdditionalInputIndex::kNum), 2U + 2U)
          .NodeIoNum(2U, 2U)
          .IrInstanceNum({1U, 1U})
          .Inputs({&in_2_out_2_case_.input_tensors[0], &in_2_out_2_case_.input_tensors[1], &sink_allocator,
                   static_cast<void *>(&stream_int)})
          .Outputs({&outputs[0], &outputs[1], &workspace_mems, nullptr})
          .Build();
  auto *context = context_holder.GetContext<EagerOpExecutionContext>();
  ASSERT_NE(context, nullptr);

  auto *output = context->MallocOutputTensor(1U, {{0, 4}, {0, 4}}, {ge::FORMAT_ND, ge::FORMAT_ND, ExpandDimsType()},
                                             ge::DT_FLOAT16);
  ASSERT_EQ(output, &outputs[1]);
  EXPECT_EQ(output->GetAddr(), nullptr);
  EXPECT_EQ(output->GetSize(), 0U);
  EXPECT_EQ(sink_allocator.GetMallocL1CallCount(), 0U);
}

}  // namespace gert
