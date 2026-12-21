/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <gtest/gtest.h>
#include <algorithm>
#include <map>
#include <memory>
#include <vector>
#include "acl/acl_rt.h"
#include "common/share_graph.h"
#include "faker/ge_model_builder.h"
#include "faker/space_registry_faker.h"
#include "graph/ge_context.h"
#include "graph/utils/op_type_utils.h"
#include "graph/utils/tensor_utils_ex.h"
#include "hybrid/executor/hybrid_model_rt_v2_executor.h"
#include "stub/gert_runtime_stub.h"

using namespace ge;
using namespace hybrid;
using namespace gert;

namespace {
constexpr size_t kMergeAlignSize = 512U;
constexpr uint64_t kDefaultFusionThreshold = 128U * 1024U;
constexpr uint64_t kMaxFusionThreshold = 32U * 1024U * 1024U;
constexpr size_t kSmallInputBytes = 1024U;
using MergeReason = HybridModelRtV2Executor::InputMergeContext::FallbackReason;

size_t RoundUpToAlign(const size_t size) {
  return (size + kMergeAlignSize - 1U) / kMergeAlignSize * kMergeAlignSize;
}

void FillPattern(uint8_t *const buf, const size_t size, const uint8_t seed) {
  for (size_t i = 0U; i < size; ++i) {
    buf[i] = static_cast<uint8_t>(seed + i);
  }
}

gert::Tensor MakeTensor(const std::vector<int64_t> &dims, const gert::TensorPlacement placement, void *const addr,
                        const size_t size) {
  gert::Tensor tensor;
  tensor.MutableOriginShape().SetDimNum(dims.size());
  tensor.MutableStorageShape().SetDimNum(dims.size());
  for (size_t i = 0U; i < dims.size(); ++i) {
    tensor.MutableOriginShape().SetDim(i, dims[i]);
    tensor.MutableStorageShape().SetDim(i, dims[i]);
  }
  tensor.SetDataType(ge::DT_FLOAT);
  tensor.SetPlacement(placement);
  tensor.MutableTensorData().SetAddr(addr, nullptr);
  tensor.MutableTensorData().SetSize(size);
  return tensor;
}

void AppendTensor(std::vector<gert::Tensor> &tensors, const std::vector<int64_t> &dims,
                  const gert::TensorPlacement placement, void *const addr, const size_t size) {
  tensors.emplace_back(MakeTensor(dims, placement, addr, size));
}

InputData MakeInputData(const std::vector<DataBuffer> &blobs) {
  InputData input_data;
  for (const auto &blob : blobs) {
    input_data.blobs.emplace_back(blob);
    input_data.shapes.emplace_back(std::vector<int64_t>{1, 1, 1, static_cast<int64_t>(blob.length / 4U)});
  }
  return input_data;
}

bool MarkInputNodeAsHostModelInput(const ge::ComputeGraphPtr &graph, const int32_t input_index) {
  for (const auto &node : graph->GetDirectNode()) {
    int32_t node_index = -1;
    (void)ge::AttrUtils::GetInt(node->GetOpDesc(), ge::ATTR_NAME_INDEX, node_index);
    if (OpTypeUtils::IsDataNode(node->GetType()) && (node_index == input_index)) {
      (void)ge::AttrUtils::SetBool(node->GetOpDesc(), ge::ATTR_NAME_HOST_TENSOR_AS_MODEL_INPUT, true);
      return true;
    }
  }
  return false;
}

void SetSecondInputShapeRange(const ComputeGraphPtr &graph) {
  const auto data2 = graph->FindNode("data2");
  ASSERT_NE(data2, nullptr);
  ASSERT_EQ(data2->GetOpDesc()->MutableOutputDesc(0)->SetShapeRange({{1, 16}, {1, 16}, {1, 16}}), GRAPH_SUCCESS);
}

size_t SecondInputMaxRoundUpBytes() {
  const GeTensorDesc max_desc(GeShape({16, 16, 16}), FORMAT_NCHW, DT_FLOAT);
  int64_t max_bytes = 0;
  EXPECT_EQ(TensorUtilsEx::GetTensorMemorySizeInBytesWithAutoPadding(max_desc, max_bytes), GRAPH_SUCCESS);
  return RoundUpToAlign(static_cast<size_t>(max_bytes));
}

void SetOptions(const std::map<std::string, std::string> &options) {
  ge::GetThreadLocalContext().SetSessionOption(options);
  ge::GetThreadLocalContext().SetGraphOption(options);
}

std::unique_ptr<HybridModelRtV2Executor> BuildRt2Executor(const ComputeGraphPtr &graph,
                                                          std::shared_ptr<HybridModel> &model,
                                                          const rtStream_t stream) {
  graph->TopologicalSorting();
  GeModelBuilder builder(graph);
  auto ge_root_model = builder.FakeTbeBin({"Add"}).BuildGeRootModel();
  model = std::make_shared<HybridModel>(ge_root_model);
  model->root_graph_item_.reset(new GraphItem);
  model->root_graph_ = ge_root_model->GetRootGraph();
  EXPECT_EQ(model->Init(), SUCCESS);
  std::unique_ptr<HybridModelRtV2Executor> executor(new HybridModelRtV2Executor(model.get(), 0, stream));
  EXPECT_EQ(executor->Init(), SUCCESS);
  return executor;
}

size_t CountMemcpyBySrc(const std::vector<GeFakeRtMemcpyArgs> &records, const void *const src) {
  return static_cast<size_t>(std::count_if(
      records.begin(), records.end(), [src](const GeFakeRtMemcpyArgs &record) { return record.src_address == src; }));
}

size_t CountMemcpyToDst(const std::vector<GeFakeRtMemcpyArgs> &records, const void *const dst, const size_t len) {
  return static_cast<size_t>(
      std::count_if(records.begin(), records.end(), [dst, len](const GeFakeRtMemcpyArgs &record) {
        return (record.dst_address == dst) && (record.copy_len == len);
      }));
}

// 记录每次同步拷贝完成后目的内存的内容快照，用于校验合并块内的数据排布
class InputMergeAclStub : public AclRuntimeStubImpl {
 public:
  bool fail_memcpy = false;
  std::map<size_t, std::vector<std::vector<uint8_t>>> dst_snapshots;

 protected:
  aclError aclrtMemcpy(void *dst, size_t dest_max, const void *src, size_t src_count,
                       aclrtMemcpyKind kind) override final {
    if (fail_memcpy) {
      return ACL_ERROR_RT_INTERNAL_ERROR;
    }
    const aclError ret = AclRuntimeStubImpl::aclrtMemcpy(dst, dest_max, src, src_count, kind);
    if ((ret == ACL_SUCCESS) && (dst != nullptr)) {
      const auto *dst_bytes = static_cast<const uint8_t *>(dst);
      dst_snapshots[src_count].emplace_back(std::vector<uint8_t>(dst_bytes, dst_bytes + src_count));
    }
    return ret;
  }
};

class NullAllocator : public Allocator {
 public:
  MemBlock *Malloc(size_t size) override {
    (void)size;
    ++malloc_cnt;
    return nullptr;
  }
  MemBlock *MallocAdvise(size_t size, void *addr) override {
    (void)addr;
    return Malloc(size);
  }
  void Free(MemBlock *block) override {
    delete block;
  }
  uint32_t malloc_cnt = 0U;
};

class SmallBlockAllocator final : public Allocator {
 public:
  MemBlock *Malloc(size_t size) override final {
    buffer.resize(size);
    return new MemBlock(*this, buffer.data(), size / 2U);
  }
  MemBlock *MallocAdvise(size_t size, void *addr) override final {
    (void)addr;
    return Malloc(size);
  }
  void Free(MemBlock *block) override final {
    freed = true;
    delete block;
  }
  std::vector<uint8_t> buffer;
  bool freed = false;
};

bool HasMergedSnapshot(const std::map<size_t, std::vector<std::vector<uint8_t>>> &snapshots, const size_t len,
                       const std::vector<std::pair<size_t, std::vector<uint8_t>>> &expected) {
  const auto iter = snapshots.find(len);
  if (iter == snapshots.end()) {
    return false;
  }
  for (const auto &snapshot : iter->second) {
    bool matched = true;
    for (const auto &item : expected) {
      matched = matched && (snapshot.size() >= (item.first + item.second.size())) &&
                std::equal(item.second.begin(), item.second.end(), snapshot.begin() + item.first);
    }
    if (matched) {
      return true;
    }
  }
  return false;
}
}  // namespace

class UtestHybridRt2ExecutorInputMerge : public testing::Test {
 protected:
  void SetUp() override {
    SetOptions({{OPTION_EXEC_INPUT_FUSION_SIZE, std::to_string(kDefaultFusionThreshold)}});
    gert::SpaceRegistryFaker::CreateDefaultSpaceRegistryImpl2();
    RTS_STUB_SETUP();
  }
  void TearDown() override {
    SetOptions({});
    RuntimeStub::Reset();
    RTS_STUB_TEARDOWN();
  }
};

/*
 * 用例描述: 同步 Execute(gert::Tensor) 入口，两个 host 小输入合并为一次 H2D
 *
 * 预期结果:
 * 1. 两个输入的 rt_inputs_ 指向执行器自有的 device 视图，地址间隔为 512B 对齐的切片大小
 * 2. 不再有逐输入的同步拷贝，合并块只对应一次同步 H2D，目的内存数据排布正确
 * 3. 合并计数为 1，实例未关闭
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, ExecuteGertTensor_MergesHostInputs) {
  std::unique_ptr<GertRuntimeStub> runtime_stub(
      new GertRuntimeStub(std::make_unique<RuntimeStubImpl>(), true, std::make_unique<InputMergeAclStub>()));
  auto &acl_stub = static_cast<InputMergeAclStub &>(runtime_stub->GetAclRuntimeStub());
  auto graph = ShareGraph::AicoreGraph();
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);

  std::vector<uint8_t> buf0(kSmallInputBytes);
  std::vector<uint8_t> buf1(kSmallInputBytes);
  FillPattern(buf0.data(), buf0.size(), 1U);
  FillPattern(buf1.data(), buf1.size(), 101U);
  std::vector<gert::Tensor> inputs;
  AppendTensor(inputs, {1, 1, 1, 256}, gert::kOnHost, buf0.data(), buf0.size());
  AppendTensor(inputs, {1, 1, 1, 256}, gert::kOnHost, buf1.data(), buf1.size());
  std::vector<gert::Tensor> outputs;
  HybridModelExecutor::CtrlArgs ctrl_args;
  ASSERT_EQ(executor->Execute(inputs, outputs, ctrl_args), SUCCESS);

  ASSERT_EQ(executor->rt_inputs_.size(), 2U);
  EXPECT_EQ(executor->rt_inputs_[0], &executor->inputs_holder_[0]);
  EXPECT_EQ(executor->rt_inputs_[1], &executor->inputs_holder_[1]);
  const auto *view0 = executor->rt_inputs_[0];
  const auto *view1 = executor->rt_inputs_[1];
  EXPECT_EQ(view0->GetPlacement(), gert::kOnDeviceHbm);
  EXPECT_EQ(view1->GetPlacement(), gert::kOnDeviceHbm);
  EXPECT_EQ(view0->GetSize(), RoundUpToAlign(kSmallInputBytes));
  EXPECT_EQ(view1->GetSize(), RoundUpToAlign(kSmallInputBytes));
  EXPECT_EQ(view0->GetOriginShape().GetDim(3), 256);
  EXPECT_EQ(static_cast<const uint8_t *>(view1->GetAddr()) - static_cast<const uint8_t *>(view0->GetAddr()),
            RoundUpToAlign(kSmallInputBytes));

  const auto &sync_records = acl_stub.GetRtMemcpySyncRecords();
  EXPECT_EQ(CountMemcpyBySrc(sync_records, buf0.data()), 0U);
  EXPECT_EQ(CountMemcpyBySrc(sync_records, buf1.data()), 0U);
  const size_t merged_size = 2U * RoundUpToAlign(kSmallInputBytes);
  EXPECT_EQ(CountMemcpyToDst(sync_records, view0->GetAddr(), merged_size), 1U);
  EXPECT_TRUE(
      HasMergedSnapshot(acl_stub.dst_snapshots, merged_size, {{0U, buf0}, {RoundUpToAlign(kSmallInputBytes), buf1}}));

  EXPECT_EQ(executor->merge_ctx_.merged_frame_count, 1U);
  EXPECT_EQ(executor->merge_ctx_.fallback_count, 0U);
  EXPECT_FALSE(executor->merge_ctx_.disabled);
}

/*
 * 用例描述: 同步 Execute(InputData) 入口，两个 host 小输入合并为一次 H2D，形状照抄输入
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, ExecuteInputData_MergesHostInputs) {
  GertRuntimeStub runtime_stub;
  auto graph = ShareGraph::AicoreGraph();
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);

  std::vector<uint8_t> buf0(600U);
  std::vector<uint8_t> buf1(1000U);
  FillPattern(buf0.data(), buf0.size(), 3U);
  FillPattern(buf1.data(), buf1.size(), 55U);
  const InputData input_data =
      MakeInputData({DataBuffer(buf0.data(), buf0.size(), false), DataBuffer(buf1.data(), buf1.size(), false)});
  HybridModelExecutor::ExecuteArgs args;
  ASSERT_EQ(executor->Execute(input_data, args), SUCCESS);

  ASSERT_EQ(executor->rt_inputs_.size(), 2U);
  EXPECT_EQ(executor->rt_inputs_[0], &executor->inputs_holder_[0]);
  EXPECT_EQ(executor->rt_inputs_[1], &executor->inputs_holder_[1]);
  EXPECT_EQ(executor->rt_inputs_[0]->GetPlacement(), gert::kOnDeviceHbm);
  EXPECT_EQ(executor->rt_inputs_[1]->GetPlacement(), gert::kOnDeviceHbm);
  EXPECT_EQ(executor->rt_inputs_[0]->GetSize(), RoundUpToAlign(600U));
  EXPECT_EQ(executor->rt_inputs_[1]->GetSize(), RoundUpToAlign(1000U));
  EXPECT_EQ(executor->rt_inputs_[0]->GetStorageShape().GetDim(3), 150);
  EXPECT_EQ(executor->rt_inputs_[1]->GetOriginShape().GetDim(3), 250);

  const auto &sync_records = runtime_stub.GetAclRuntimeStub().GetRtMemcpySyncRecords();
  EXPECT_EQ(CountMemcpyBySrc(sync_records, buf0.data()), 0U);
  EXPECT_EQ(CountMemcpyBySrc(sync_records, buf1.data()), 0U);
  const size_t merged_size = RoundUpToAlign(600U) + RoundUpToAlign(1000U);
  EXPECT_EQ(CountMemcpyToDst(sync_records, executor->rt_inputs_[0]->GetAddr(), merged_size), 1U);
  EXPECT_EQ(executor->merge_ctx_.merged_frame_count, 1U);
}

/*
 * 用例描述: 阈值边界，输入大小等于阈值时合并，大于阈值时不合并
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, Threshold_Boundary) {
  GertRuntimeStub runtime_stub;
  SetOptions({{OPTION_EXEC_INPUT_FUSION_SIZE, std::to_string(kSmallInputBytes)}});
  auto graph = ShareGraph::AicoreGraph();
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);
  ASSERT_EQ(executor->merge_ctx_.fusion_threshold, kSmallInputBytes);

  std::vector<uint8_t> buf0(kSmallInputBytes);
  std::vector<uint8_t> buf1(kSmallInputBytes);
  std::vector<gert::Tensor> inputs;
  AppendTensor(inputs, {1, 1, 1, 256}, gert::kOnHost, buf0.data(), buf0.size());
  AppendTensor(inputs, {1, 1, 1, 256}, gert::kOnHost, buf1.data(), buf1.size());
  std::vector<gert::Tensor> outputs;
  HybridModelExecutor::CtrlArgs ctrl_args;
  ASSERT_EQ(executor->Execute(inputs, outputs, ctrl_args), SUCCESS);
  EXPECT_EQ(executor->merge_ctx_.merged_frame_count, 1U);

  const uint64_t smaller_threshold = kSmallInputBytes - 4U;
  executor->merge_ctx_.fusion_threshold = smaller_threshold;
  ASSERT_EQ(executor->Execute(inputs, outputs, ctrl_args), SUCCESS);
  EXPECT_EQ(executor->merge_ctx_.merged_frame_count, 1U);
  const auto &sync_records = runtime_stub.GetAclRuntimeStub().GetRtMemcpySyncRecords();
  EXPECT_EQ(CountMemcpyBySrc(sync_records, buf0.data()), 1U);
  EXPECT_EQ(CountMemcpyBySrc(sync_records, buf1.data()), 1U);
}

/*
 * 用例描述: 配置项未设置时默认关闭且不申请缓冲区；显式配置时按配置值生效（128KB 生效、负值与 0 关闭、超过上限截断为
 * 32MB）
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, FusionThreshold_ReadOptions) {
  auto graph = ShareGraph::AicoreGraph();
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  SetOptions({});
  {
    auto executor = BuildRt2Executor(graph, model, stream);
    ASSERT_NE(executor, nullptr);
    EXPECT_EQ(executor->merge_ctx_.fusion_threshold, 0U);
    EXPECT_EQ(executor->merge_ctx_.host_buffer_capacity, 0U);
    EXPECT_EQ(executor->merge_ctx_.host_buffer, nullptr);
    EXPECT_FALSE(executor->merge_ctx_.disabled);
  }
  SetOptions({{OPTION_EXEC_INPUT_FUSION_SIZE, std::to_string(kDefaultFusionThreshold)}});
  {
    auto executor = BuildRt2Executor(graph, model, stream);
    ASSERT_NE(executor, nullptr);
    EXPECT_EQ(executor->merge_ctx_.fusion_threshold, kDefaultFusionThreshold);
    EXPECT_EQ(executor->merge_ctx_.host_buffer_capacity, 2U * RoundUpToAlign(kDefaultFusionThreshold));
    EXPECT_NE(executor->merge_ctx_.host_buffer, nullptr);
    EXPECT_FALSE(executor->merge_ctx_.disabled);
  }
  SetOptions({{OPTION_EXEC_INPUT_FUSION_SIZE, "0"}});
  {
    auto executor = BuildRt2Executor(graph, model, stream);
    ASSERT_NE(executor, nullptr);
    EXPECT_EQ(executor->merge_ctx_.fusion_threshold, 0U);
    EXPECT_EQ(executor->merge_ctx_.host_buffer_capacity, 0U);
    EXPECT_EQ(executor->merge_ctx_.host_buffer, nullptr);
    EXPECT_FALSE(executor->merge_ctx_.disabled);
  }
  SetOptions({{OPTION_EXEC_INPUT_FUSION_SIZE, "-1"}});
  {
    auto executor = BuildRt2Executor(graph, model, stream);
    ASSERT_NE(executor, nullptr);
    EXPECT_EQ(executor->merge_ctx_.fusion_threshold, 0U);
    EXPECT_EQ(executor->merge_ctx_.host_buffer, nullptr);
  }
  SetOptions({{OPTION_EXEC_INPUT_FUSION_SIZE, std::to_string(kMaxFusionThreshold + 1U)}});
  {
    auto executor = BuildRt2Executor(graph, model, stream);
    ASSERT_NE(executor, nullptr);
    EXPECT_EQ(executor->merge_ctx_.fusion_threshold, kMaxFusionThreshold);
  }
}

/*
 * 用例描述: 缓冲区容量按输入描述的 shape range 最大值估算，无上界的维度按阈值兜底
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, HostBufferCapacity_UsesShapeRange) {
  auto graph = ShareGraph::AicoreGraph();
  auto data1 = graph->FindNode("data1");
  ASSERT_NE(data1, nullptr);
  ASSERT_EQ(data1->GetOpDesc()->MutableOutputDesc(0)->SetShapeRange({{1, 16}, {1, 16}, {1, 16}}), GRAPH_SUCCESS);
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);
  GeTensorDesc max_desc = *data1->GetOpDesc()->GetOutputDescPtr(0);
  max_desc.SetShape(GeShape({16, 16, 16}));
  int64_t data1_max_bytes = 0;
  ASSERT_EQ(TensorUtilsEx::GetTensorMemorySizeInBytesWithAutoPadding(max_desc, data1_max_bytes), GRAPH_SUCCESS);
  EXPECT_LT(static_cast<uint64_t>(data1_max_bytes), kDefaultFusionThreshold);
  EXPECT_EQ(executor->merge_ctx_.host_buffer_capacity,
            RoundUpToAlign(static_cast<size_t>(data1_max_bytes)) + kDefaultFusionThreshold);
}

/*
 * 用例描述: 大小固定（shape range 上下界相同）且超过阈值的输入不参与合并，不计入候选数和缓冲区容量
 *           （只剩 1 个候选时不申请缓冲区）；大小等于阈值的输入仍然计入
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, HostBufferCapacity_StaticOversizedInputExcluded) {
  auto graph = ShareGraph::AicoreGraph();
  auto data1 = graph->FindNode("data1");
  ASSERT_NE(data1, nullptr);
  ASSERT_EQ(data1->GetOpDesc()->MutableOutputDesc(0)->SetShapeRange({{64, 64}, {64, 64}, {64, 64}}), GRAPH_SUCCESS);
  SetSecondInputShapeRange(graph);
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);
  EXPECT_EQ(executor->merge_ctx_.host_buffer_capacity, 0U);
  EXPECT_EQ(executor->merge_ctx_.host_buffer, nullptr);
  EXPECT_FALSE(executor->merge_ctx_.disabled);

  auto graph_threshold = ShareGraph::AicoreGraph();
  auto data1_threshold = graph_threshold->FindNode("data1");
  ASSERT_NE(data1_threshold, nullptr);
  ASSERT_EQ(data1_threshold->GetOpDesc()->MutableOutputDesc(0)->SetShapeRange({{64, 64}, {64, 64}, {8, 8}}),
            GRAPH_SUCCESS);
  SetSecondInputShapeRange(graph_threshold);
  auto executor_threshold = BuildRt2Executor(graph_threshold, model, stream);
  ASSERT_NE(executor_threshold, nullptr);
  EXPECT_EQ(executor_threshold->merge_ctx_.host_buffer_capacity,
            RoundUpToAlign(kDefaultFusionThreshold) + SecondInputMaxRoundUpBytes());
  EXPECT_NE(executor_threshold->merge_ctx_.host_buffer, nullptr);
}

/*
 * 用例描述: shape range 下界已经超过阈值的输入不参与合并，不计入候选数和缓冲区容量（只剩 1 个候选时不申请缓冲区）；
 *           下界超过阈值而上界未知时同样排除
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, HostBufferCapacity_RangeMinOversizedInputExcluded) {
  auto graph = ShareGraph::AicoreGraph();
  auto data1 = graph->FindNode("data1");
  ASSERT_NE(data1, nullptr);
  ASSERT_EQ(data1->GetOpDesc()->MutableOutputDesc(0)->SetShapeRange({{64, 128}, {64, 128}, {64, 128}}), GRAPH_SUCCESS);
  SetSecondInputShapeRange(graph);
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);
  EXPECT_EQ(executor->merge_ctx_.host_buffer_capacity, 0U);
  EXPECT_EQ(executor->merge_ctx_.host_buffer, nullptr);
  EXPECT_FALSE(executor->merge_ctx_.disabled);

  auto graph_open = ShareGraph::AicoreGraph();
  auto data1_open = graph_open->FindNode("data1");
  ASSERT_NE(data1_open, nullptr);
  ASSERT_EQ(data1_open->GetOpDesc()->MutableOutputDesc(0)->SetShapeRange({{64, -1}, {64, 128}, {64, 128}}),
            GRAPH_SUCCESS);
  SetSecondInputShapeRange(graph_open);
  auto executor_open = BuildRt2Executor(graph_open, model, stream);
  ASSERT_NE(executor_open, nullptr);
  EXPECT_EQ(executor_open->merge_ctx_.host_buffer_capacity, 0U);
  EXPECT_EQ(executor_open->merge_ctx_.host_buffer, nullptr);
  EXPECT_FALSE(executor_open->merge_ctx_.disabled);
}

/*
 * 用例描述: 动态维没有 range 时下界按 1 计，已知维度已经超过阈值的输入同样不参与合并（只剩 1 个候选时不申请缓冲区）
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, HostBufferCapacity_UnknownRangeMinUsesKnownDims) {
  auto graph = ShareGraph::AicoreGraph();
  auto data1 = graph->FindNode("data1");
  ASSERT_NE(data1, nullptr);
  data1->GetOpDesc()->MutableOutputDesc(0)->SetShape(GeShape({-1, 4096, 4096}));
  ASSERT_EQ(data1->GetOpDesc()->MutableOutputDesc(0)->SetShapeRange({}), GRAPH_SUCCESS);
  SetSecondInputShapeRange(graph);
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);
  EXPECT_EQ(executor->merge_ctx_.host_buffer_capacity, 0U);
  EXPECT_EQ(executor->merge_ctx_.host_buffer, nullptr);
  EXPECT_FALSE(executor->merge_ctx_.disabled);
}

/*
 * 用例描述: 动态维没有 range 且已知维度很小时不能排除，容量仍按阈值预留
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, HostBufferCapacity_UnknownRangeMinSmallNotExcluded) {
  auto graph = ShareGraph::AicoreGraph();
  auto data1 = graph->FindNode("data1");
  ASSERT_NE(data1, nullptr);
  data1->GetOpDesc()->MutableOutputDesc(0)->SetShape(GeShape({-1, 1, 1}));
  ASSERT_EQ(data1->GetOpDesc()->MutableOutputDesc(0)->SetShapeRange({}), GRAPH_SUCCESS);
  SetSecondInputShapeRange(graph);
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);
  EXPECT_EQ(executor->merge_ctx_.host_buffer_capacity,
            RoundUpToAlign(kDefaultFusionThreshold) + SecondInputMaxRoundUpBytes());
  EXPECT_NE(executor->merge_ctx_.host_buffer, nullptr);
}

/*
 * 用例描述: 缓冲区容量超过 32MB 时不设上限，与 V1 一致，特性照常开启
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, HostBufferCapacity_NoTotalLimit) {
  SetOptions({{OPTION_EXEC_INPUT_FUSION_SIZE, std::to_string(kMaxFusionThreshold)}});
  auto graph = ShareGraph::AicoreGraph();
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);
  EXPECT_EQ(executor->merge_ctx_.fusion_threshold, kMaxFusionThreshold);
  EXPECT_EQ(executor->merge_ctx_.host_buffer_capacity, 2U * RoundUpToAlign(kMaxFusionThreshold));
  EXPECT_NE(executor->merge_ctx_.host_buffer, nullptr);
  EXPECT_FALSE(executor->merge_ctx_.disabled);
}

/*
 * 用例描述: host 标记输入不参与合并，仍以 host 内存进图；其余 host 输入走逐输入拷贝
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, HostModelInput_IsExcluded) {
  GertRuntimeStub runtime_stub;
  auto graph = ShareGraph::AicoreGraph();
  ASSERT_TRUE(MarkInputNodeAsHostModelInput(graph, 0));
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);
  EXPECT_EQ(executor->merge_ctx_.host_buffer, nullptr);
  EXPECT_EQ(executor->merge_ctx_.host_buffer_capacity, 0U);

  std::vector<uint8_t> buf0(kSmallInputBytes);
  std::vector<uint8_t> buf1(kSmallInputBytes);
  const InputData input_data =
      MakeInputData({DataBuffer(buf0.data(), buf0.size(), false), DataBuffer(buf1.data(), buf1.size(), false)});
  HybridModelExecutor::ExecuteArgs args;
  ASSERT_EQ(executor->Execute(input_data, args), SUCCESS);
  EXPECT_EQ(executor->merge_ctx_.merged_frame_count, 0U);
  EXPECT_EQ(executor->rt_inputs_[0]->GetPlacement(), gert::kOnHost);
  EXPECT_EQ(executor->rt_inputs_[0]->GetAddr(), buf0.data());
  EXPECT_EQ(executor->rt_inputs_[1]->GetPlacement(), gert::kOnDeviceHbm);
  const auto &sync_records = runtime_stub.GetAclRuntimeStub().GetRtMemcpySyncRecords();
  EXPECT_EQ(CountMemcpyBySrc(sync_records, buf1.data()), 1U);
}

/*
 * 用例描述: 1 个 host 输入加 1 个 device 输入时不成组，host 输入走原逐输入拷贝，device 输入原样透传
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, MixedHostDevice_NotMerged) {
  GertRuntimeStub runtime_stub;
  auto graph = ShareGraph::AicoreGraph();
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);

  std::vector<uint8_t> host_buf(kSmallInputBytes);
  std::vector<uint8_t> device_buf(kSmallInputBytes);
  std::vector<gert::Tensor> inputs;
  AppendTensor(inputs, {1, 1, 1, 256}, gert::kOnHost, host_buf.data(), host_buf.size());
  AppendTensor(inputs, {1, 1, 1, 256}, gert::kOnDeviceHbm, device_buf.data(), device_buf.size());
  std::vector<gert::Tensor> outputs;
  HybridModelExecutor::CtrlArgs ctrl_args;
  ASSERT_EQ(executor->Execute(inputs, outputs, ctrl_args), SUCCESS);
  EXPECT_EQ(executor->merge_ctx_.merged_frame_count, 0U);
  EXPECT_NE(executor->rt_inputs_[0]->GetAddr(), host_buf.data());
  EXPECT_EQ(executor->rt_inputs_[1]->GetAddr(), device_buf.data());
  const auto &sync_records = runtime_stub.GetAclRuntimeStub().GetRtMemcpySyncRecords();
  EXPECT_EQ(CountMemcpyBySrc(sync_records, host_buf.data()), 1U);
}

/*
 * 用例描述: host 执行模式与空输入不参与合并
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, HostExecModeAndEmptyInput_NotMerged) {
  GertRuntimeStub runtime_stub;
  auto graph = ShareGraph::AicoreGraph();
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);

  std::vector<uint8_t> buf0(kSmallInputBytes);
  std::vector<uint8_t> buf1(kSmallInputBytes);
  std::vector<gert::Tensor> inputs;
  AppendTensor(inputs, {1, 1, 1, 256}, gert::kOnHost, buf0.data(), buf0.size());
  AppendTensor(inputs, {0}, gert::kOnHost, buf1.data(), 0U);
  HybridModelRtV2Executor::InputMergeSource src{HybridModelRtV2Executor::InputMergeSource::Kind::kGertTensor, nullptr,
                                                &inputs};
  HybridModelRtV2Executor::InputMergePlan plan;
  executor->run_ctx_.host_exec_flag_ = true;
  ASSERT_EQ(executor->BuildInputMergePlan(src, plan), SUCCESS);
  EXPECT_FALSE(plan.Valid());
  executor->run_ctx_.host_exec_flag_ = false;
  ASSERT_EQ(executor->BuildInputMergePlan(src, plan), SUCCESS);
  EXPECT_FALSE(plan.Valid());
  EXPECT_EQ(plan.member_indexes.size(), 0U);
}

/*
 * 用例描述: 连续块申请失败时当帧回退逐输入拷贝，实例永久关闭，后续帧不再尝试合并
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, DeviceMallocFailure_FallbackAndDisableInstance) {
  GertRuntimeStub runtime_stub;
  auto graph = ShareGraph::AicoreGraph();
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);

  std::vector<uint8_t> buf0(kSmallInputBytes);
  std::vector<uint8_t> buf1(kSmallInputBytes);
  std::vector<gert::Tensor> inputs;
  AppendTensor(inputs, {1, 1, 1, 256}, gert::kOnHost, buf0.data(), buf0.size());
  AppendTensor(inputs, {1, 1, 1, 256}, gert::kOnHost, buf1.data(), buf1.size());
  HybridModelRtV2Executor::InputMergeSource src{HybridModelRtV2Executor::InputMergeSource::Kind::kGertTensor, nullptr,
                                                &inputs};
  HybridModelRtV2Executor::InputMergePlan plan;
  NullAllocator null_allocator;
  std::vector<MemBlock *> input_mem_block;
  EXPECT_FALSE(executor->MergeHostInputs(src, &null_allocator, input_mem_block, plan));
  EXPECT_TRUE(input_mem_block.empty());
  EXPECT_FALSE(plan.Valid());
  EXPECT_TRUE(executor->merge_ctx_.disabled);
  EXPECT_EQ(executor->merge_ctx_.last_fallback_reason, MergeReason::kAlloc);
  EXPECT_EQ(executor->merge_ctx_.fallback_count, 1U);

  EXPECT_FALSE(executor->MergeHostInputs(src, &null_allocator, input_mem_block, plan));
  EXPECT_EQ(null_allocator.malloc_cnt, 1U);

  std::vector<gert::Tensor> outputs;
  HybridModelExecutor::CtrlArgs ctrl_args;
  ASSERT_EQ(executor->Execute(inputs, outputs, ctrl_args), SUCCESS);
  EXPECT_EQ(executor->merge_ctx_.merged_frame_count, 0U);
  EXPECT_NE(executor->rt_inputs_[0]->GetAddr(), executor->rt_inputs_[1]->GetAddr());
  const auto &sync_records = runtime_stub.GetAclRuntimeStub().GetRtMemcpySyncRecords();
  EXPECT_EQ(CountMemcpyBySrc(sync_records, buf0.data()), 1U);
  EXPECT_EQ(CountMemcpyBySrc(sync_records, buf1.data()), 1U);
}

/*
 * 用例描述: 合并 H2D 拷贝失败时释放连续块，实例永久关闭，回退原因为拷贝失败
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, MemcpyFailure_FallbackAndDisableInstance) {
  std::unique_ptr<GertRuntimeStub> runtime_stub(
      new GertRuntimeStub(std::make_unique<RuntimeStubImpl>(), true, std::make_unique<InputMergeAclStub>()));
  auto &acl_stub = static_cast<InputMergeAclStub &>(runtime_stub->GetAclRuntimeStub());
  auto graph = ShareGraph::AicoreGraph();
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);

  std::vector<uint8_t> buf0(kSmallInputBytes);
  std::vector<uint8_t> buf1(kSmallInputBytes);
  std::vector<gert::Tensor> inputs;
  AppendTensor(inputs, {1, 1, 1, 256}, gert::kOnHost, buf0.data(), buf0.size());
  AppendTensor(inputs, {1, 1, 1, 256}, gert::kOnHost, buf1.data(), buf1.size());
  HybridModelRtV2Executor::InputMergeSource src{HybridModelRtV2Executor::InputMergeSource::Kind::kGertTensor, nullptr,
                                                &inputs};
  HybridModelRtV2Executor::InputMergePlan plan;
  auto *allocator = executor->allocator_manager_.GetAllocator(executor->run_ctx_.graph_name_, stream)
                        ->GetAllocator(gert::kOnDeviceHbm, static_cast<size_t>(gert::AllocatorUsage::kAllocNodeOutput));
  ASSERT_NE(allocator, nullptr);
  std::vector<MemBlock *> input_mem_block;
  acl_stub.fail_memcpy = true;
  EXPECT_FALSE(executor->MergeHostInputs(src, allocator, input_mem_block, plan));
  EXPECT_TRUE(input_mem_block.empty());
  EXPECT_FALSE(plan.Valid());
  EXPECT_TRUE(executor->merge_ctx_.disabled);
  EXPECT_EQ(executor->merge_ctx_.last_fallback_reason, MergeReason::kCopy);
  EXPECT_EQ(executor->merge_ctx_.fallback_count, 1U);
}

/*
 * 用例描述: 同步 InputData 入口与同步 gert::Tensor 入口交替调用后，rt_inputs_ 指针全部有效
 *
 * 预期结果:
 * 1. 两个入口执行后 rt_inputs_ 都指向 inputs_holder_，位置为 device
 * 2. 每次调用都触发合并
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, CrossEntryCalls_InputDataAndGertSync_KeepRtInputsValid) {
  GertRuntimeStub runtime_stub;
  auto graph = ShareGraph::AicoreGraph();
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);

  std::vector<uint8_t> buf0(kSmallInputBytes, 11U);
  std::vector<uint8_t> buf1(kSmallInputBytes, 22U);
  std::vector<gert::Tensor> gert_inputs;
  AppendTensor(gert_inputs, {1, 1, 1, 256}, gert::kOnHost, buf0.data(), buf0.size());
  AppendTensor(gert_inputs, {1, 1, 1, 256}, gert::kOnHost, buf1.data(), buf1.size());
  std::vector<gert::Tensor> gert_outputs;
  HybridModelExecutor::CtrlArgs ctrl_args;
  for (size_t round = 0U; round < 2U; ++round) {
    const InputData input_data =
        MakeInputData({DataBuffer(buf0.data(), buf0.size(), false), DataBuffer(buf1.data(), buf1.size(), false)});
    HybridModelExecutor::ExecuteArgs args;
    ASSERT_EQ(executor->Execute(input_data, args), SUCCESS);
    ASSERT_EQ(executor->rt_inputs_.size(), 2U);
    EXPECT_EQ(executor->rt_inputs_[0], &executor->inputs_holder_[0]);
    EXPECT_EQ(executor->rt_inputs_[1], &executor->inputs_holder_[1]);
    EXPECT_EQ(executor->rt_inputs_[0]->GetPlacement(), gert::kOnDeviceHbm);

    ASSERT_EQ(executor->Execute(gert_inputs, gert_outputs, ctrl_args), SUCCESS);
    ASSERT_EQ(executor->rt_inputs_.size(), 2U);
    EXPECT_EQ(executor->rt_inputs_[0], &executor->inputs_holder_[0]);
    EXPECT_EQ(executor->rt_inputs_[1], &executor->inputs_holder_[1]);
    EXPECT_EQ(executor->rt_inputs_[0]->GetPlacement(), gert::kOnDeviceHbm);
  }
  EXPECT_EQ(executor->merge_ctx_.merged_frame_count, 4U);
}

/*
 * 用例描述: ge.inputBatchCpy 开启时，合并组不再进入批量拷贝；合并关闭时仍走批量拷贝
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, BatchCopySwitch_MergedInputsSkipBatchMemcpy) {
  GertRuntimeStub runtime_stub;
  auto &acl_stub = runtime_stub.GetAclRuntimeStub();
  acl_stub.input_mem_copy_batch_count_ = 0;
  SetOptions({{configure_option::INPUT_BATCH_CPY, "1"}, {OPTION_EXEC_INPUT_FUSION_SIZE, "0"}});
  auto graph = ShareGraph::AicoreGraph();
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);
  ASSERT_TRUE(executor->run_ctx_.enable_input_batch_cpy_);

  std::vector<uint8_t> buf0(kSmallInputBytes);
  std::vector<uint8_t> buf1(kSmallInputBytes);
  std::vector<gert::Tensor> inputs;
  AppendTensor(inputs, {1, 1, 1, 256}, gert::kOnHost, buf0.data(), buf0.size());
  AppendTensor(inputs, {1, 1, 1, 256}, gert::kOnHost, buf1.data(), buf1.size());
  std::vector<gert::Tensor> outputs;
  HybridModelExecutor::CtrlArgs ctrl_args;
  ASSERT_EQ(executor->Execute(inputs, outputs, ctrl_args), SUCCESS);
  EXPECT_EQ(acl_stub.input_mem_copy_batch_count_, 2U);

  SetOptions({{configure_option::INPUT_BATCH_CPY, "1"}});
  executor->merge_ctx_.fusion_threshold = kDefaultFusionThreshold;
  executor->merge_ctx_.host_buffer_capacity = 2U * RoundUpToAlign(kDefaultFusionThreshold);
  executor->merge_ctx_.host_buffer.reset(new uint8_t[executor->merge_ctx_.host_buffer_capacity]);
  ASSERT_EQ(executor->Execute(inputs, outputs, ctrl_args), SUCCESS);
  EXPECT_EQ(executor->merge_ctx_.merged_frame_count, 1U);
  EXPECT_EQ(acl_stub.input_mem_copy_batch_count_, 2U);
  acl_stub.input_mem_copy_batch_count_ = 0;
}

/*
 * 用例描述: 模型的全部输入都是 host 标记输入时，没有可合并的输入，初始化不申请 host 合并缓冲区
 *
 * 预期结果:
 * 1. host 合并缓冲区为空，容量为 0，实例未置关闭标志
 * 2. 执行时不触发合并
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, AllInputsExcluded_NoHostBuffer) {
  GertRuntimeStub runtime_stub;
  auto graph = ShareGraph::AicoreGraph();
  ASSERT_TRUE(MarkInputNodeAsHostModelInput(graph, 0));
  ASSERT_TRUE(MarkInputNodeAsHostModelInput(graph, 1));
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);
  EXPECT_EQ(executor->merge_ctx_.host_buffer, nullptr);
  EXPECT_EQ(executor->merge_ctx_.host_buffer_capacity, 0U);
  EXPECT_FALSE(executor->merge_ctx_.disabled);

  std::vector<uint8_t> buf0(kSmallInputBytes);
  std::vector<uint8_t> buf1(kSmallInputBytes);
  const InputData input_data =
      MakeInputData({DataBuffer(buf0.data(), buf0.size(), false), DataBuffer(buf1.data(), buf1.size(), false)});
  HybridModelExecutor::ExecuteArgs args;
  ASSERT_EQ(executor->Execute(input_data, args), SUCCESS);
  EXPECT_EQ(executor->merge_ctx_.merged_frame_count, 0U);
}

/*
 * 用例描述: 先后两帧的合并输入由大变小时，传到设备的合并块里只有当前帧的数据，对齐填充区为 0
 *
 * 预期结果:
 * 1. 第二帧合并块中两个输入的数据正确
 * 2. 每个输入的数据末尾到 512B 对齐边界之间全部为 0，不残留第一帧的数据
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, PaddingZeroed_AfterSmallerFrame) {
  std::unique_ptr<GertRuntimeStub> runtime_stub(
      new GertRuntimeStub(std::make_unique<RuntimeStubImpl>(), true, std::make_unique<InputMergeAclStub>()));
  auto &acl_stub = static_cast<InputMergeAclStub &>(runtime_stub->GetAclRuntimeStub());
  auto graph = ShareGraph::AicoreGraph();
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);

  std::vector<uint8_t> big0(kSmallInputBytes, 0xABU);
  std::vector<uint8_t> big1(kSmallInputBytes, 0xCDU);
  std::vector<gert::Tensor> big_inputs;
  AppendTensor(big_inputs, {1, 1, 1, 256}, gert::kOnHost, big0.data(), big0.size());
  AppendTensor(big_inputs, {1, 1, 1, 256}, gert::kOnHost, big1.data(), big1.size());
  std::vector<gert::Tensor> outputs;
  HybridModelExecutor::CtrlArgs ctrl_args;
  ASSERT_EQ(executor->Execute(big_inputs, outputs, ctrl_args), SUCCESS);

  std::vector<uint8_t> scalar0(4U, 0x11U);
  std::vector<uint8_t> scalar1(4U, 0x22U);
  std::vector<gert::Tensor> small_inputs;
  AppendTensor(small_inputs, {1, 1, 1, 1}, gert::kOnHost, scalar0.data(), scalar0.size());
  AppendTensor(small_inputs, {1, 1, 1, 1}, gert::kOnHost, scalar1.data(), scalar1.size());
  ASSERT_EQ(executor->Execute(small_inputs, outputs, ctrl_args), SUCCESS);

  const size_t merged_size = 2U * kMergeAlignSize;
  const auto iter = acl_stub.dst_snapshots.find(merged_size);
  ASSERT_NE(iter, acl_stub.dst_snapshots.end());
  ASSERT_EQ(iter->second.size(), 1U);
  const auto &snapshot = iter->second.front();
  ASSERT_EQ(snapshot.size(), merged_size);
  const auto is_zero = [](const uint8_t value) { return value == 0U; };
  EXPECT_TRUE(std::equal(scalar0.begin(), scalar0.end(), snapshot.begin()));
  EXPECT_TRUE(std::all_of(snapshot.begin() + scalar0.size(), snapshot.begin() + kMergeAlignSize, is_zero));
  EXPECT_TRUE(std::equal(scalar1.begin(), scalar1.end(), snapshot.begin() + kMergeAlignSize));
  EXPECT_TRUE(std::all_of(snapshot.begin() + kMergeAlignSize + scalar1.size(), snapshot.end(), is_zero));
}

/*
 * 用例描述: 同步 gert::Tensor 入口连续两帧合并，合并视图都使用模型输入的数据类型和格式
 *
 * 预期结果:
 * 1. gert 输入自带的数据类型和格式与模型不同时，两次执行后合并视图仍是模型输入的描述
 * 2. 两帧都触发合并
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, GertSyncEntry_MergeKeepsModelDesc) {
  GertRuntimeStub runtime_stub;
  auto graph = ShareGraph::AicoreGraph();
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);
  const ge::DataType model_dtype = executor->inputs_holder_[0].GetDataType();
  const gert::StorageFormat model_format = executor->inputs_holder_[0].GetFormat();
  const ge::Format user_format =
      (model_format.GetStorageFormat() == ge::FORMAT_NCHW) ? ge::FORMAT_NHWC : ge::FORMAT_NCHW;

  std::vector<uint8_t> buf0(kSmallInputBytes);
  std::vector<uint8_t> buf1(kSmallInputBytes);
  std::vector<gert::Tensor> gert_inputs;
  AppendTensor(gert_inputs, {1, 1, 1, 256}, gert::kOnHost, buf0.data(), buf0.size());
  AppendTensor(gert_inputs, {1, 1, 1, 256}, gert::kOnHost, buf1.data(), buf1.size());
  for (auto &input : gert_inputs) {
    input.SetDataType(ge::DT_INT32);
    input.MutableFormat() = gert::StorageFormat(user_format, user_format, gert::ExpandDimsType());
  }
  std::vector<gert::Tensor> gert_outputs;
  HybridModelExecutor::CtrlArgs ctrl_args;
  ctrl_args.stream = stream;
  ASSERT_EQ(executor->Execute(gert_inputs, gert_outputs, ctrl_args), SUCCESS);
  EXPECT_EQ(executor->merge_ctx_.merged_frame_count, 1U);
  EXPECT_EQ(executor->inputs_holder_[0].GetDataType(), model_dtype);
  EXPECT_EQ(executor->inputs_holder_[0].GetFormat(), model_format);

  ASSERT_EQ(executor->Execute(gert_inputs, gert_outputs, ctrl_args), SUCCESS);
  EXPECT_EQ(executor->merge_ctx_.merged_frame_count, 2U);
  EXPECT_EQ(executor->inputs_holder_[0].GetDataType(), model_dtype);
  EXPECT_EQ(executor->inputs_holder_[0].GetFormat(), model_format);
  EXPECT_EQ(executor->inputs_holder_[1].GetDataType(), model_dtype);
}

/*
 * 用例描述: 字符串类型的 host 输入与其他小输入一样参与合并，不再被排除
 *
 * 预期结果:
 * 1. 初始化时字符串输入计入候选数和缓冲区容量，申请合并缓冲区
 * 2. 成组时字符串输入与 float 输入在同一个合并组内
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, StringInput_IsMergeCandidate) {
  auto graph = ShareGraph::AicoreGraph();
  auto data1 = graph->FindNode("data1");
  ASSERT_NE(data1, nullptr);
  data1->GetOpDesc()->MutableOutputDesc(0)->SetDataType(DT_STRING);
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);
  ASSERT_EQ(executor->inputs_holder_[0].GetDataType(), DT_STRING);
  EXPECT_EQ(executor->merge_ctx_.host_buffer_capacity, 2U * RoundUpToAlign(kDefaultFusionThreshold));
  EXPECT_NE(executor->merge_ctx_.host_buffer, nullptr);

  std::vector<uint8_t> str_buf(32U, 0x5AU);
  std::vector<uint8_t> float_buf(64U, 0xA5U);
  std::vector<gert::Tensor> inputs;
  AppendTensor(inputs, {1, 1, 1, 2}, gert::kOnHost, str_buf.data(), str_buf.size());
  AppendTensor(inputs, {1, 1, 1, 16}, gert::kOnHost, float_buf.data(), float_buf.size());
  inputs[0].SetDataType(DT_STRING);
  HybridModelRtV2Executor::InputMergePlan plan;
  const HybridModelRtV2Executor::InputMergeSource merge_src{
      HybridModelRtV2Executor::InputMergeSource::Kind::kGertTensor, nullptr, &inputs};
  ASSERT_EQ(executor->BuildInputMergePlan(merge_src, plan), SUCCESS);
  ASSERT_TRUE(plan.Valid());
  EXPECT_EQ(plan.member_indexes, (std::vector<size_t>{0U, 1U}));
}

/*
 * 用例描述: 元素个数已知的字符串输入按阈值预留缓冲区容量，内容较长时仍能与其他输入合并
 *
 * 预期结果:
 * 1. 缓冲区容量为字符串输入的阈值加上 float 输入按描述估算的大小
 * 2. 600 字节的字符串输入与 4 字节的 float 输入在同一个合并组内
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, StringInput_ReservesThresholdCapacity) {
  constexpr uint64_t kThreshold = 1024U;
  SetOptions({{OPTION_EXEC_INPUT_FUSION_SIZE, std::to_string(kThreshold)}});
  const auto graph = ShareGraph::AicoreGraph();
  const auto data1 = graph->FindNode("data1");
  const auto data2 = graph->FindNode("data2");
  ASSERT_NE(data1, nullptr);
  ASSERT_NE(data2, nullptr);
  data1->GetOpDesc()->MutableOutputDesc(0)->SetShape(GeShape({1}));
  data1->GetOpDesc()->MutableOutputDesc(0)->SetDataType(DT_STRING);
  data2->GetOpDesc()->MutableOutputDesc(0)->SetShape(GeShape({1}));
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  const auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);
  int64_t float_max_bytes = 0;
  ASSERT_EQ(TensorUtilsEx::GetTensorMemorySizeInBytesWithAutoPadding(GeTensorDesc(GeShape({1}), FORMAT_NCHW, DT_FLOAT),
                                                                     float_max_bytes),
            GRAPH_SUCCESS);
  EXPECT_LT(static_cast<uint64_t>(float_max_bytes), kThreshold);
  EXPECT_EQ(executor->merge_ctx_.host_buffer_capacity,
            RoundUpToAlign(kThreshold) + RoundUpToAlign(static_cast<size_t>(float_max_bytes)));

  std::vector<uint8_t> str_buf(600U, 0x5AU);
  std::vector<uint8_t> float_buf(4U, 0xA5U);
  std::vector<gert::Tensor> inputs;
  AppendTensor(inputs, {1}, gert::kOnHost, str_buf.data(), str_buf.size());
  AppendTensor(inputs, {1}, gert::kOnHost, float_buf.data(), float_buf.size());
  inputs[0].SetDataType(DT_STRING);
  const HybridModelRtV2Executor::InputMergeSource merge_src{
      HybridModelRtV2Executor::InputMergeSource::Kind::kGertTensor, nullptr, &inputs};
  HybridModelRtV2Executor::InputMergePlan plan;
  ASSERT_EQ(executor->BuildInputMergePlan(merge_src, plan), SUCCESS);
  EXPECT_TRUE(plan.Valid());
  EXPECT_EQ(plan.member_indexes, (std::vector<size_t>{0U, 1U}));
}

/*
 * 用例描述: 地址为空的输入不参与合并，也不关闭实例的合并功能
 *
 * 预期结果:
 * 1. 含空地址输入的一帧不成组，不申请合并块，实例未关闭
 * 2. 下一帧地址有效的输入照常合并
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, NullAddrInput_NotMergedAndNotDisabled) {
  const auto graph = ShareGraph::AicoreGraph();
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  const auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);

  std::vector<uint8_t> buf0(kSmallInputBytes);
  std::vector<uint8_t> buf1(kSmallInputBytes);
  std::vector<gert::Tensor> inputs;
  AppendTensor(inputs, {1, 1, 1, 256}, gert::kOnHost, buf0.data(), buf0.size());
  AppendTensor(inputs, {1, 1, 1, 256}, gert::kOnHost, nullptr, kSmallInputBytes);
  const HybridModelRtV2Executor::InputMergeSource merge_src{
      HybridModelRtV2Executor::InputMergeSource::Kind::kGertTensor, nullptr, &inputs};
  HybridModelRtV2Executor::InputMergePlan plan;
  NullAllocator null_allocator;
  std::vector<MemBlock *> input_mem_block;
  EXPECT_FALSE(executor->MergeHostInputs(merge_src, &null_allocator, input_mem_block, plan));
  EXPECT_FALSE(plan.Valid());
  EXPECT_EQ(null_allocator.malloc_cnt, 0U);
  EXPECT_FALSE(executor->merge_ctx_.disabled);

  inputs.pop_back();
  AppendTensor(inputs, {1, 1, 1, 256}, gert::kOnHost, buf1.data(), buf1.size());
  GertRuntimeStub runtime_stub;
  std::vector<gert::Tensor> outputs;
  HybridModelExecutor::CtrlArgs ctrl_args;
  ASSERT_EQ(executor->Execute(inputs, outputs, ctrl_args), SUCCESS);
  EXPECT_EQ(executor->merge_ctx_.merged_frame_count, 1U);
}

/*
 * 用例描述: 维度乘积溢出的输入按始终超过阈值处理，不计入候选数和缓冲区容量（只剩 1 个候选时不申请缓冲区）
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, HostBufferCapacity_DimProductOverflowExcluded) {
  constexpr int64_t kOverflowDim = 4294967296LL;
  const auto graph = ShareGraph::AicoreGraph();
  const auto data1 = graph->FindNode("data1");
  ASSERT_NE(data1, nullptr);
  data1->GetOpDesc()->MutableOutputDesc(0)->SetShape(GeShape({kOverflowDim, kOverflowDim}));
  SetSecondInputShapeRange(graph);
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  const auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);
  EXPECT_EQ(executor->merge_ctx_.host_buffer_capacity, 0U);
  EXPECT_EQ(executor->merge_ctx_.host_buffer, nullptr);
  EXPECT_FALSE(executor->merge_ctx_.disabled);
}

/*
 * 用例描述: 分配器返回的连续块容量小于申请的大小时，按分配失败处理，不执行合并拷贝
 *
 * 预期结果:
 * 1. 该帧回退逐输入拷贝，块已释放，实例永久关闭
 * 2. 关闭原因为分配失败
 */
TEST_F(UtestHybridRt2ExecutorInputMerge, DeviceMallocInsufficientBlock_FallbackAndDisableInstance) {
  GertRuntimeStub runtime_stub;
  const auto graph = ShareGraph::AicoreGraph();
  std::shared_ptr<HybridModel> model;
  rtStream_t stream = (void *)0x01;
  const auto executor = BuildRt2Executor(graph, model, stream);
  ASSERT_NE(executor, nullptr);

  std::vector<uint8_t> buf0(kSmallInputBytes);
  std::vector<uint8_t> buf1(kSmallInputBytes);
  std::vector<gert::Tensor> inputs;
  AppendTensor(inputs, {1, 1, 1, 256}, gert::kOnHost, buf0.data(), buf0.size());
  AppendTensor(inputs, {1, 1, 1, 256}, gert::kOnHost, buf1.data(), buf1.size());
  const HybridModelRtV2Executor::InputMergeSource merge_src{
      HybridModelRtV2Executor::InputMergeSource::Kind::kGertTensor, nullptr, &inputs};
  HybridModelRtV2Executor::InputMergePlan plan;
  SmallBlockAllocator small_block_allocator;
  std::vector<MemBlock *> input_mem_block;
  EXPECT_FALSE(executor->MergeHostInputs(merge_src, &small_block_allocator, input_mem_block, plan));
  EXPECT_FALSE(plan.Valid());
  EXPECT_TRUE(input_mem_block.empty());
  EXPECT_TRUE(small_block_allocator.freed);
  EXPECT_TRUE(executor->merge_ctx_.disabled);
  EXPECT_EQ(executor->merge_ctx_.last_fallback_reason, MergeReason::kAlloc);
  EXPECT_EQ(executor->merge_ctx_.fallback_count, 1U);
}
