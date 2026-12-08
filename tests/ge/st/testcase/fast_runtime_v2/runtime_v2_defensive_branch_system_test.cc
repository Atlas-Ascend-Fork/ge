/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <optional>
#include "faker/kernel_run_context_facker.h"
#include "faker/continuous_vector_builder.h"
#include "exe_graph/runtime/continuous_vector.h"
#include "faker/node_faker.h"
#include "faker/fake_value.h"
#include "common/share_graph.h"
#include "common/bg_test.h"
#include "faker/global_data_faker.h"
#include "faker/exe_graph_model_level_data_faker.h"
#include "faker/model_data_faker.h"
#include "stub/gert_runtime_stub.h"
#include "register/kernel_registry.h"
#include "register/op_impl_registry.h"
#include "register/op_tiling_registry.h"
#include "register/ffts_node_calculater_registry.h"
#include "engine/node_converter_utils.h"
#include "engine/aicore/kernel/aicore_update_kernel.h"
#include "engine/aicore/kernel/rt_ffts_plus_launch_args.h"
#include "engine/ffts_plus/converter/ffts_plus_proto_transfer.h"
#include "kernel/common_kernel_impl/tiling.h"
#include "kernel/memory/caching_mem_allocator.h"
#include "kernel/memory/single_stream_l2_allocator.h"
#include "kernel/memory/mem_block.h"
#include "kernel/gert_event.h"
#include "kernel/memory/multi_stream_l2_allocator.h"
#include "faker/multi_stream_allocator_faker.h"
#include "kernel/memory/multi_stream_mem_block_helper.h"
#include "kernel/common_kernel_impl/sink_node_bin.h"
#include "graph_builder/bg_tiling.h"
#include "core/builder/model_v2_executor_builder.h"
#include "common/dump/exception_dumper.h"
#include "subscriber/dumper/executor_dumper.h"
#include "ge/ut/ge/runtime/fast_v2/core/model_v2_executor_unittest.h"
#include "ge/ut/ge/runtime/fast_v2/common/model_v2_executor_test_helper.h"
#include "ge_graph_dsl/graph_dsl.h"
#include "graph/utils/execute_graph_utils.h"
#include "graph/utils/op_desc_utils.h"
#include "graph/utils/node_utils.h"

namespace gert {
using namespace kernel;
namespace {
FftsPlusProtoTransfer BuildFftsProtoTransferForCtxCheck() {
  static std::vector<uintptr_t> io_addrs;
  static std::vector<size_t> mode_addr_idx;
  static std::vector<void *> ext_args;
  static const ge::RuntimeParam runtime_param;
  return FftsPlusProtoTransfer(0U, io_addrs, runtime_param, ext_args, mode_addr_idx);
}

rtFftsPlusComCtx_t *BuildComCtx(std::vector<uint8_t> &com_ctx_buf) {
  com_ctx_buf.assign(sizeof(rtFftsPlusComCtx_t), 0U);
  return reinterpret_cast<rtFftsPlusComCtx_t *>(com_ctx_buf.data());
}

domi::TaskDef BuildTeTaskDef(const ge::ModelTaskType task_type) {
  domi::TaskDef task_def;
  task_def.set_type(static_cast<uint32_t>(task_type));
  domi::KernelDef *kernel_def = task_def.mutable_kernel();
  kernel_def->set_stub_func("stub_func");
  kernel_def->set_args_size(64);
  std::string args(64U, '1');
  kernel_def->set_args(args.data(), 64U);
  domi::KernelContext *context = kernel_def->mutable_context();
  context->set_op_index(0);
  context->set_kernel_type(static_cast<uint32_t>(ge::ccKernelType::TE));
  return task_def;
}

struct SdmaDataLenHolderForSt {
  size_t tail_len;
  size_t non_tail_len;
};

// 分配器与内存块的生命周期需要覆盖 GertTensorData 的使用范围，因此由用例持有
struct WorkspaceHolder {
  std::optional<memory::CachingMemAllocator> stub_allocator;
  std::optional<ge::MemBlock> mem_block;
  std::optional<memory::SingleStreamL2Allocator> l2_allocator;
  std::optional<memory::MultiStreamMemBlock> ms_block;
  GertTensorData gtd;
};

void InitWorkspaceHolder(WorkspaceHolder &holder, const uint64_t block_size) {
  constexpr uint64_t stub_mem_hbm_addr = 0x22;
  holder.stub_allocator.emplace(0, 1);
  holder.mem_block.emplace(*holder.stub_allocator, reinterpret_cast<void *>(stub_mem_hbm_addr), block_size);
  holder.l2_allocator.emplace(&*holder.stub_allocator);
  holder.ms_block.emplace();
  holder.ms_block->ReInit(&*holder.l2_allocator, &*holder.mem_block,
                          memory::BlockAllocType(memory::BlockAllocType::kNorm, 0U));
  holder.gtd = GertTensorData(holder.ms_block->GetAddr(), holder.ms_block->GetSize(), TensorPlacement::kOnDeviceHbm, 0);
}

// 多流分配器及回收 block 的持有者，用于构造内存回收事件
struct L2AllocatorHolderForSt {
  struct BlockInfo {
    explicit BlockInfo(memory::MultiStreamMemBlock *block_in) : block(block_in), addr(block_in->GetAddr()) {}
    void *GetAddr() const {
      return addr;
    }
    memory::MultiStreamMemBlock *get() const {
      return block;
    }
    memory::MultiStreamMemBlock *block;
    void *addr;
  };

  void FakeStream0LocalRecycleBlocks(const size_t num) {
    for (size_t i = 0U; i < num; ++i) {
      auto block = allocators.AllocBlock(0, 1024);
      block->NewAccessStream(0, 1);
      block->Free(0);
      stream_0_local_recycle_blocks.emplace_back(block.release());
    }
  }

  void FakeStream0BorrowRecycleBlocks(const size_t num) {
    for (size_t i = 0U; i < num; ++i) {
      auto block = allocators.AllocBlock(1, 1024);
      block->NewAccessStream(1, 0);
      block->Free(1);
      block->SyncLocalRecycleStatus(1, 0);
      block->Free(0);
      stream_0_borrow_recycle_blocks.emplace_back(block.release());
    }
  }

  memory::MultiStreamAllocatorFaker::Holder allocators;
  std::vector<BlockInfo> stream_0_local_recycle_blocks;
  std::vector<BlockInfo> stream_0_borrow_recycle_blocks;
};

L2AllocatorHolderForSt BuildL2AllocatorHolder() {
  L2AllocatorHolderForSt holder;
  holder.allocators = memory::MultiStreamAllocatorFaker().StreamNum(4).Build();
  holder.FakeStream0LocalRecycleBlocks(2);
  holder.FakeStream0BorrowRecycleBlocks(2);
  return holder;
}

std::unique_ptr<uint8_t[]> CreateWorkspaceVector(const size_t ws_num, GertTensorData &workspace_gtd) {
  auto work_space = ContinuousVector::Create<GertTensorData *>(ws_num);
  auto work_space_vector = reinterpret_cast<ContinuousVector *>(work_space.get());
  work_space_vector->SetSize(ws_num);
  auto work_space_ptr = reinterpret_cast<GertTensorData **>(work_space_vector->MutableData());
  for (size_t i = 0; i < work_space_vector->GetSize(); i++) {
    work_space_ptr[i] = &workspace_gtd;
  }
  return work_space;
}

std::vector<char> CreateRtArgsHostBuffer() {
  RtFFTSKernelLaunchArgs::ComputeNodeDesc node_desc;
  node_desc.max_tiling_data = 63;
  node_desc.max_tail_tiling_data = 0;
  node_desc.addr_num = 0;
  node_desc.input_num = 2;
  node_desc.output_num = 1;
  node_desc.workspace_cap = 8;
  node_desc.thread_num_max = 1;
  size_t total_size = 0;
  ge::NodePtr tmp_node = std::make_shared<ge::Node>();
  auto rt_arg = RtFFTSKernelLaunchArgs::Create(tmp_node, node_desc, total_size);
  const auto *rt_arg_begin = reinterpret_cast<const char *>(rt_arg.get());
  return std::vector<char>(rt_arg_begin, rt_arg_begin + total_size);
}
}  // namespace

class RuntimeV2DefensiveBranchSt : public bg::BgTest {};

// lowering 类用例需要预先存在图帧
class RuntimeV2DefensiveBranchFrameSt : public bg::BgTestAutoCreateFrame {};

/**
 * 用例描述：检查执行图的 PCIe 直通标志及查询失败时的回退。
 * 预置条件：图中包含 CheckPcieThrough 节点，ACL 测试桩提供主机地址范围。
 * 测试步骤：依次模拟命中起始地址、数量查询失败、范围为空、范围查询失败和输入等于结束地址。
 * 预期结果：图均执行成功，只有命中起始地址时标志为 true。
 */
TEST_F(RuntimeV2DefensiveBranchFrameSt, CheckPcieThrough_UsesHostAddressRangesAndFallsBackOnQueryFailure) {
  class PcieRangeStub : public AclRuntimeStubImpl {
   public:
    MOCK_METHOD(aclError, aclrtHostGetDevicePointerAddrRange, (aclrtAddrRange *, uint32_t *), (override));
  };
  uint8_t buffer[2] = {};
  aclrtAddrRange range{buffer, buffer + 1};
  auto acl_stub = std::make_unique<PcieRangeStub>();
  const auto one_range = testing::DoAll(testing::SetArgPointee<1>(1U), testing::Return(ACL_SUCCESS));
  const auto fill_range = testing::DoAll(testing::SetArgPointee<0>(range), testing::Return(ACL_SUCCESS));
  EXPECT_CALL(*acl_stub, aclrtHostGetDevicePointerAddrRange(nullptr, testing::NotNull()))
      .WillOnce(one_range)
      .WillOnce(testing::Return(ACL_ERROR_RT_FEATURE_NOT_SUPPORT))
      .WillOnce(testing::DoAll(testing::SetArgPointee<1>(0U), testing::Return(ACL_SUCCESS)))
      .WillOnce(one_range)
      .WillOnce(one_range);
  EXPECT_CALL(*acl_stub, aclrtHostGetDevicePointerAddrRange(testing::NotNull(), testing::Pointee(1U)))
      .WillOnce(fill_range)
      .WillOnce(testing::Return(ACL_ERROR_RT_FEATURE_NOT_SUPPORT))
      .WillOnce(fill_range);
  GertRuntimeStub runtime_stub(std::make_unique<RuntimeStubImpl>(), false, std::move(acl_stub));

  auto check = bg::ValueHolder::CreateSingleDataOutput("CheckPcieThrough", {bg::ValueHolder::CreateFeed(0)});
  auto frame = bg::ValueHolder::PopGraphFrame({check}, {}, "NetOutput");
  ASSERT_NE(frame, nullptr);
  auto graph = frame->GetExecuteGraph();
  auto model_data = ExeGraphModelLevelDataFaker(graph).Build();
  ExeGraphExecutor executor;
  ASSERT_EQ(GraphExecutorBuilder(model_data.GetModelLevelData(), graph, &model_data.symbols_to_value)
                .Build(ExecutorType::kSequentialPriority, executor),
            ge::GRAPH_SUCCESS);
  ASSERT_EQ(executor.Load(), ge::GRAPH_SUCCESS);
  const auto *data = static_cast<const SequentialExecutionData *>(executor.GetExecutionData());
  ASSERT_EQ(data->output_num, 1U);
  const auto *output = reinterpret_cast<const Chain *>(data->output_values[0]);

  GertTensorData input(buffer, 1U, kOnDeviceHbm, 0);
  ASSERT_EQ(executor.SpecifyInput(&input, 0U), ge::GRAPH_SUCCESS);
  for (bool expected : {true, false, false, false}) {
    ASSERT_EQ(executor.Execute(), ge::GRAPH_SUCCESS);
    EXPECT_EQ(output->GetValue<bool>(), expected);
  }
  GertTensorData end(buffer + 1, 1U, kOnDeviceHbm, 0);
  ASSERT_EQ(executor.SpecifyInput(&end, 0U), ge::GRAPH_SUCCESS);
  ASSERT_EQ(executor.Execute(), ge::GRAPH_SUCCESS);
  EXPECT_FALSE(output->GetValue<bool>());
  ASSERT_EQ(executor.UnLoad(), ge::GRAPH_SUCCESS);
}

/**
 * 用例描述：执行器占用流资源时，外部 stream/event/notify allocator 只设置了其中一部分，校验参数检查生效
 * 预置条件：
 *   1. 接管 rts 与日志，注册 Fake kernel
 *   2. 由单节点图创建出未加载的 ModelV2Executor
 * 测试步骤：
 *   1. 构造只设置 stream allocator 的 ModelExecuteArg
 *   2. 调用 OccupyStreamResource
 * 预期结果：
 *   1. 返回 ge::PARAM_INVALID
 *   2. 没有占用任何流、事件、通知资源
 */
TEST_F(RuntimeV2DefensiveBranchSt, OccupyStreamResource_OccupyFailed_OnlyPartOfExternalAllocatorsAreSet) {
  GertRuntimeStub rts_stub;
  rts_stub.GetKernelStub().AllKernelRegisteredAndSuccess();
  (void)bg::ValueHolder::PopGraphFrame();
  auto executor = BuildExecutorFromSingleNode().executor;
  ASSERT_NE(executor, nullptr);

  StreamAllocator stream_allocator;
  EventAllocator event_allocator;
  NotifyAllocator notify_allocator;
  ModelExecuteArg arg;
  arg.external_stream_allocator = &stream_allocator;
  arg.external_event_allocator = nullptr;
  arg.external_notify_allocator = nullptr;
  TypedContinuousVector<rtStream_t> *streams = nullptr;
  TypedContinuousVector<rtEvent_t> *events = nullptr;
  TypedContinuousVector<rtNotify_t> *notifies = nullptr;
  ASSERT_EQ(ModelV2ExecutorTestHelper::OccupyStreamResource(executor.get(), arg, streams, events, notifies),
            ge::PARAM_INVALID);
  ASSERT_EQ(streams, nullptr);
  ASSERT_EQ(events, nullptr);
  ASSERT_EQ(notifies, nullptr);
}

/**
 * 用例描述：执行器未加载即执行，校验状态检查生效
 * 预置条件：
 *   1. 接管 rts 与日志，注册 Fake kernel
 *   2. 由单节点图创建 ModelV2Executor，不调用 Load
 * 测试步骤：
 *   1. 直接调用 Execute
 * 预期结果：
 *   1. Execute 返回值不等于 ge::GRAPH_SUCCESS
 */
TEST_F(RuntimeV2DefensiveBranchSt, Execute_ExecuteFailed_ExecutorIsNotLoaded) {
  GertRuntimeStub stub;
  stub.GetKernelStub().AllKernelRegisteredAndSuccess();
  (void)bg::ValueHolder::PopGraphFrame();
  auto model_executor = BuildExecutorFromSingleNode().executor;
  ASSERT_NE(model_executor, nullptr);

  auto outputs = FakeTensors({2}, 1);
  auto input0 =
      FakeValue<Tensor>(Tensor{{{256}, {256}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, kOnDeviceHbm, ge::DT_FLOAT16, 0});
  auto input1 =
      FakeValue<Tensor>(Tensor{{{256}, {256}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, kOnDeviceHbm, ge::DT_FLOAT16, 0});
  auto input2 = FakeValue<uint64_t>(0);
  ASSERT_NE(
      model_executor->Execute({input2.value}, std::vector<Tensor *>({input0.holder.get(), input1.holder.get()}).data(),
                              2, reinterpret_cast<Tensor **>(outputs.GetAddrList()), outputs.size()),
      ge::GRAPH_SUCCESS);
}

/**
 * 用例描述：兼容 tiling kernel 执行时 tiling 版本既不是 v3 也不是 v4，校验版本检查生效
 * 预置条件：
 *   1. 构造带单输入单输出算子的 KernelContext，tiling 版本输入为非法值
 * 测试步骤：
 *   1. 调用 CompatibleTilingLegacy 的 kernel 执行函数
 * 预期结果：
 *   1. 返回 ge::GRAPH_FAILED
 */
TEST_F(RuntimeV2DefensiveBranchSt, CompatibleTilingLegacy_RunFailed_TilingVersionIsUnsupported) {
  StorageShape input_shape{{1, 2, 2, 256}, {1, 1, 2, 2, 256}};
  StorageShape output_shape{{2, 2, 1, 256}, {2, 1, 2, 1, 256}};
  ge::OpDescPtr desc_ptr = std::make_shared<ge::OpDesc>("test", "Test");
  ASSERT_EQ(desc_ptr->AddInputDesc("x", ge::GeTensorDesc(ge::GeShape({1, -1, 16, 16}), ge::FORMAT_NCHW)),
            ge::GRAPH_SUCCESS);
  ASSERT_EQ(desc_ptr->AddOutputDesc("y", ge::GeTensorDesc(ge::GeShape({1, -1, 8, 8}), ge::FORMAT_NCHW)),
            ge::GRAPH_SUCCESS);
  desc_ptr->SetOpInferDepends({"x"});
  auto compute_graph = std::make_shared<ge::ComputeGraph>("test");
  auto test_node = compute_graph->AddNode(desc_ptr);
  auto op = ge::OpDescUtils::CreateOperatorFromNode(test_node);

  auto workspace_size_holder = ContinuousVector::Create<size_t>(8);
  auto ws_size = reinterpret_cast<ContinuousVector *>(workspace_size_holder.get());
  auto param = gert::TilingData::CreateCap(2048);
  // tiling version is neither v3 nor v4
  uint64_t tiling_version = static_cast<uint64_t>(kernel::TilingVersion::kInvalidVersion);
  auto run_context = gert::KernelRunContextFaker()
                         .NodeIoNum(1, 1)
                         .KernelIONum(6, TilingContext::kOutputNum)
                         .Inputs({&op, static_cast<void *>(nullptr), (void *)tiling_version,
                                  static_cast<void *>(nullptr), &input_shape, &output_shape})
                         .IrInputNum(1)
                         .NodeInputTd(0, ge::DT_FLOAT16, ge::FORMAT_NCHW, ge::FORMAT_NCHW)
                         .NodeOutputTd(0, ge::DT_FLOAT16, ge::FORMAT_NCHW, ge::FORMAT_NCHW)
                         .Build();
  run_context.GetContext<KernelContext>()->GetOutput(TilingContext::kOutputTilingData)->Set(param.get(), nullptr);
  run_context.GetContext<KernelContext>()->GetOutput(TilingContext::kOutputWorkspace)->Set(ws_size, nullptr);

  auto tiling_func = KernelRegistry::GetInstance().FindKernelFuncs("CompatibleTilingLegacy");
  ASSERT_NE(tiling_func, nullptr);
  ASSERT_NE(tiling_func->run_func(run_context), ge::GRAPH_SUCCESS);
}

/**
 * 用例描述：查询单节点 task def 时，AI Core task 数量超过支持上限，校验数量检查生效
 * 预置条件：
 *   1. 构造单节点图，并为节点注册 3 个 TE 类型的 kernel task
 * 测试步骤：
 *   1. 调用 GetTaskDef
 * 预期结果：
 *   1. 返回 nullptr
 */
TEST_F(RuntimeV2DefensiveBranchSt, GetTaskDef_ReturnsNull_AiCoreTaskNumExceedsLimit) {
  auto graph = ShareGraph::AicoreGraph();
  ASSERT_NE(graph, nullptr);
  auto node = graph->FindNode("add1");
  ASSERT_NE(node, nullptr);

  LoweringGlobalData global_data;
  global_data.AddCompiledResult(node, {{BuildTeTaskDef(ge::ModelTaskType::MODEL_TASK_KERNEL),
                                        BuildTeTaskDef(ge::ModelTaskType::MODEL_TASK_KERNEL),
                                        BuildTeTaskDef(ge::ModelTaskType::MODEL_TASK_KERNEL)}});
  const auto compile_result = global_data.FindCompiledResult(node);
  ASSERT_NE(compile_result, nullptr);
  ASSERT_EQ(GetTaskDef(node, compile_result, TaskDefType::kAICore), nullptr);
}

/**
 * 用例描述：查询单节点 task def 时，task 类型既不是 AI Core 也不是 AI CPU task，校验类型检查生效
 * 预置条件：
 *   1. 构造单节点图，并为节点注册 1 个事件记录 task
 * 测试步骤：
 *   1. 调用 GetTaskDef
 * 预期结果：
 *   1. 返回 nullptr
 */
TEST_F(RuntimeV2DefensiveBranchSt, GetTaskDef_ReturnsNull_TaskTypeIsUnsupported) {
  auto graph = ShareGraph::AicoreGraph();
  ASSERT_NE(graph, nullptr);
  auto node = graph->FindNode("add1");
  ASSERT_NE(node, nullptr);

  LoweringGlobalData global_data;
  global_data.AddCompiledResult(node, {{BuildTeTaskDef(ge::ModelTaskType::MODEL_TASK_EVENT_RECORD)}});
  const auto compile_result = global_data.FindCompiledResult(node);
  ASSERT_NE(compile_result, nullptr);
  ASSERT_EQ(GetTaskDef(node, compile_result, TaskDefType::kAICore), nullptr);
}

/**
 * 用例描述：初始化 FFTS AtStart 上下文时 successor 数量超过上限，校验数量检查生效
 * 预置条件：
 *   1. 构造 FftsPlusProtoTransfer，AtStart ctx 的 successor_list 比 RT_CTX_SUCCESSOR_NUM 多 1 个
 * 测试步骤：
 *   1. 调用 InitAtStartCtx
 * 预期结果：
 *   1. 返回 ge::FAILED
 */
TEST_F(RuntimeV2DefensiveBranchSt, InitAtStartCtx_InitFailed_SuccessorListExceedsLimit) {
  auto ffts_proto_transfer = BuildFftsProtoTransferForCtxCheck();
  domi::FftsPlusCtxDef ctx_def;
  auto at_start_ctx = ctx_def.mutable_at_start_ctx();
  for (int32_t i = 0; i <= static_cast<int32_t>(RT_CTX_SUCCESSOR_NUM); ++i) {
    at_start_ctx->add_successor_list(1U);
  }
  std::vector<uint8_t> com_ctx_buf;
  ASSERT_EQ(ffts_proto_transfer.InitAtStartCtx(ctx_def, BuildComCtx(com_ctx_buf)), ge::FAILED);
}

/**
 * 用例描述：初始化 FFTS AtEnd 上下文时 succ at start slot 数量超过上限，校验数量检查生效
 * 预置条件：
 *   1. 构造 FftsPlusProtoTransfer，AtEnd ctx 的 succ_at_start_slot 比 RT_CTX_SUCC_AT_START_SLOT_NUM 多 1 个
 * 测试步骤：
 *   1. 调用 InitAtEndCtx
 * 预期结果：
 *   1. 返回 ge::FAILED
 */
TEST_F(RuntimeV2DefensiveBranchSt, InitAtEndCtx_InitFailed_SuccAtStartSlotExceedsLimit) {
  auto ffts_proto_transfer = BuildFftsProtoTransferForCtxCheck();
  domi::FftsPlusCtxDef ctx_def;
  auto at_end_ctx = ctx_def.mutable_at_end_ctx();
  for (int32_t i = 0; i <= static_cast<int32_t>(RT_CTX_SUCC_AT_START_SLOT_NUM); ++i) {
    at_end_ctx->add_succ_at_start_slot(1U);
  }
  std::vector<uint8_t> com_ctx_buf;
  ASSERT_EQ(ffts_proto_transfer.InitAtEndCtx(ctx_def, BuildComCtx(com_ctx_buf)), ge::FAILED);
}

/**
 * 用例描述：初始化 FFTS AtEnd 上下文时 succ out label slot 数量超过上限，校验数量检查生效
 * 预置条件：
 *   1. 构造 FftsPlusProtoTransfer，AtEnd ctx 的 succ_out_label_slot 比 RT_CTX_SUCC_OUT_LABEL_SLOT_NUM 多 1 个
 * 测试步骤：
 *   1. 调用 InitAtEndCtx
 * 预期结果：
 *   1. 返回 ge::FAILED
 */
TEST_F(RuntimeV2DefensiveBranchSt, InitAtEndCtx_InitFailed_SuccOutLabelSlotExceedsLimit) {
  auto ffts_proto_transfer = BuildFftsProtoTransferForCtxCheck();
  domi::FftsPlusCtxDef ctx_def;
  auto at_end_ctx = ctx_def.mutable_at_end_ctx();
  for (int32_t i = 0; i <= static_cast<int32_t>(RT_CTX_SUCC_OUT_LABEL_SLOT_NUM); ++i) {
    at_end_ctx->add_succ_out_label_slot(1U);
  }
  std::vector<uint8_t> com_ctx_buf;
  ASSERT_EQ(ffts_proto_transfer.InitAtEndCtx(ctx_def, BuildComCtx(com_ctx_buf)), ge::FAILED);
}

/**
 * 用例描述：初始化 FFTS Label 上下文时 successor 数量超过上限，校验数量检查生效
 * 预置条件：
 *   1. 构造 FftsPlusProtoTransfer，Label ctx 的 successor_list 比 RT_CTX_SUCCESSOR_NUM 多 1 个
 * 测试步骤：
 *   1. 调用 InitLabelCtx
 * 预期结果：
 *   1. 返回 ge::FAILED
 */
TEST_F(RuntimeV2DefensiveBranchSt, InitLabelCtx_InitFailed_SuccessorListExceedsLimit) {
  auto ffts_proto_transfer = BuildFftsProtoTransferForCtxCheck();
  domi::FftsPlusCtxDef ctx_def;
  auto label_ctx = ctx_def.mutable_label_ctx();
  for (int32_t i = 0; i <= static_cast<int32_t>(RT_CTX_SUCCESSOR_NUM); ++i) {
    label_ctx->add_successor_list(1U);
  }
  std::vector<uint8_t> com_ctx_buf;
  ASSERT_EQ(ffts_proto_transfer.InitLabelCtx(ctx_def, BuildComCtx(com_ctx_buf)), ge::FAILED);
}

/**
 * 用例描述：初始化 FFTS 条件切换上下文时，第二个加载地址解析失败，校验失败分支生效
 * 预置条件：
 *   1. 构造 FftsPlusProtoTransfer，地址解析回调第一次调用成功、第二次调用失败
 *   2. 条件切换 ctx 使用默认取值（合法）
 * 测试步骤：
 *   1. 调用 InitCondSwitchCtx
 * 预期结果：
 *   1. 返回 ge::INTERNAL_ERROR
 */
TEST_F(RuntimeV2DefensiveBranchSt, InitCondSwitchCtx_InitFailed_LoadAddr1BaseIsInvalid) {
  auto ffts_proto_transfer = BuildFftsProtoTransferForCtxCheck();
  int32_t call_times = 0;
  ffts_proto_transfer.run_addr_handle_ = [&call_times](const uintptr_t logic_addr, uint8_t *&addr) -> ge::Status {
    (void)logic_addr;
    (void)addr;
    ++call_times;
    // the first address is resolved and the second one fails
    return (call_times == 1) ? ge::SUCCESS : ge::FAILED;
  };
  domi::FftsPlusCtxDef ctx_def;
  std::vector<uint8_t> com_ctx_buf;
  ASSERT_EQ(ffts_proto_transfer.InitCondSwitchCtx(ctx_def, BuildComCtx(com_ctx_buf)), ge::INTERNAL_ERROR);
  ASSERT_EQ(call_times, 2);
}

/**
 * 用例描述：CalcFftsThreadDataLen 节点执行完成后，trace 打印函数输出切片信息
 * 预置条件：
 *   1. 构造 CalcFftsThreadDataLen 的 KernelContext，输入包含 4 个相同 shape 的切片信息
 * 测试步骤：
 *   1. 调用 outputs_creator、run_func
 *   2. 调用 trace_printer
 * 预期结果：
 *   1. run_func 返回 ge::GRAPH_SUCCESS
 *   2. trace_printer 输出非空
 */
TEST_F(RuntimeV2DefensiveBranchSt, CalcFftsThreadDataLen_TraceNotEmpty_AfterRun) {
  auto funcs = KernelRegistry::GetInstance().FindKernelFuncs("CalcFftsThreadDataLen");
  ASSERT_NE(funcs, nullptr);
  ASSERT_NE(funcs->outputs_creator, nullptr);

  Shape shape({4, 2, 3});
  auto in_slice = ContinuousVector::Create<Shape>(12);
  auto in_slice_vec = reinterpret_cast<ContinuousVector *>(in_slice.get());
  in_slice_vec->SetSize(4);
  auto in_slice_ptr = reinterpret_cast<Shape *>(in_slice_vec->MutableData());
  for (size_t i = 0; i < in_slice_vec->GetSize(); i++) {
    in_slice_ptr[i] = shape;
  }
  bool slice_flag{true};
  uint32_t thread_dim{4};
  ge::DataType dt = ge::DT_FLOAT;
  auto context_holder = KernelRunContextFaker()
                            .KernelIONum(5U, 2U)
                            .Inputs({in_slice_vec, in_slice_vec, reinterpret_cast<void *>(dt),
                                     reinterpret_cast<void *>(slice_flag), reinterpret_cast<void *>(thread_dim)})
                            .Build();

  auto node = FastNodeFaker().Build();
  auto context = context_holder.GetContext<KernelContext>();
  ASSERT_EQ(funcs->outputs_creator(node, context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(funcs->run_func(context), ge::GRAPH_SUCCESS);
  ASSERT_FALSE(funcs->trace_printer(context).empty());

  auto mem_size = context->GetOutputPointer<size_t>(0UL);
  ASSERT_NE(mem_size, nullptr);
  ASSERT_EQ(*mem_size, 96U);
  auto data_len_holder = context->GetOutputPointer<SdmaDataLenHolderForSt>(1UL);
  ASSERT_NE(data_len_holder, nullptr);
  ASSERT_EQ(data_len_holder->non_tail_len, 96U);
  ASSERT_EQ(data_len_holder->tail_len, 96U);
}

/**
 * 用例描述：SwitchNotify 节点创建输出时，节点缺少 watcher 地址属性，校验属性检查生效
 * 预置条件：
 *   1. 构造包含 SwitchNotify 节点的执行图，节点不设置 watcher 地址属性
 *   2. 构造 1 输入 3 输出的 KernelContext
 * 测试步骤：
 *   1. 调用 SwitchNotify 的 outputs_creator
 * 预期结果：
 *   1. 返回值不等于 ge::GRAPH_SUCCESS
 */
TEST_F(RuntimeV2DefensiveBranchSt, CreateSwitchNotifyOutputs_CreateOutputsFailed_WatchAttrIsMissing) {
  const KernelRegistry::KernelFuncs *kernel = KernelRegistry::GetInstance().FindKernelFuncs("SwitchNotify");
  ASSERT_NE(kernel, nullptr);
  auto graph = []() {
    DEF_GRAPH(g) {
      CHAIN(NODE("input1", "Data")->NODE("switch_notify", "SwitchNotify")->NODE("signal", "WatcherPlaceholder"));
      CHAIN(NODE("switch_notify", "SwitchNotify")->EDGE(1, 0)->NODE("bp_true", "BranchPivot"));
      CHAIN(NODE("switch_notify", "SwitchNotify")->EDGE(2, 0)->NODE("bp_false", "BranchPivot"));
    };
    return ge::ToExecuteGraph(g);
  }();
  auto node = ge::ExecuteGraphUtils::FindNodeFromAllNodes(graph.get(), "switch_notify");
  ASSERT_NE(node, nullptr);

  auto run_context = KernelRunContextFaker().KernelIONum(1U, 3U).Build();
  ASSERT_NE(kernel->outputs_creator(node, run_context.GetContext<KernelContext>()), ge::GRAPH_SUCCESS);
}

/**
 * 用例描述：等待内存回收事件时，事件携带的 block 版本号与 block 当前版本号不一致，说明该事件已过时，对应 block 被忽略
 * 预置条件：
 *   1. 构造 4 条流的分配器，在流 0 上准备 2 个本地回收 block，并将第一个 block 的版本号加一
 * 测试步骤：
 *   1. 以携带这 2 个 block 的事件调用 WaitEvents 的执行函数
 * 预期结果：
 *   1. 执行返回 ge::GRAPH_SUCCESS
 *   2. 版本号已变化的 block 保持被占用状态，另一 block 不被置为占用
 */
TEST_F(RuntimeV2DefensiveBranchSt, WaitEvents_IgnoreOutDatedBlock_BlockVersionChanged) {
  auto event_ids = ContinuousVectorBuilder::Create<int64_t>({0, 2});
  auto rt_events = ContinuousVectorBuilder::Create<rtEvent_t>({(rtEvent_t)0x100, (rtEvent_t)0x200, (rtEvent_t)0x300});
  auto allocator_holder = BuildL2AllocatorHolder();
  memory::MultiStreamMemBlockHelper::PlusVersion(allocator_holder.stream_0_local_recycle_blocks.at(0).get());
  std::vector<GertEvent> events{
      {0,
       {0, 1},
       {ge::SmallVector<memory::VersionBlock, 10>{{0, allocator_holder.stream_0_local_recycle_blocks.at(0).get()},
                                                  {0, allocator_holder.stream_0_local_recycle_blocks.at(1).get()}},
        ge::SmallVector<memory::MultiStreamMemBlock *, 10>{}}},
      {1, {1, 3}, {ge::SmallVector<memory::VersionBlock, 10>{}, ge::SmallVector<memory::MultiStreamMemBlock *, 10>{}}},
      {2, {2, 1}, {ge::SmallVector<memory::VersionBlock, 10>{}, ge::SmallVector<memory::MultiStreamMemBlock *, 10>{}}},
  };
  auto context =
      KernelRunContextFaker()
          .Inputs({(rtStream_t)0x1000, event_ids.get(), &events, rt_events.get(), allocator_holder.allocators.at(1)})
          .Build();
  GertRuntimeStub runtime_stub;
  const auto funcs = KernelRegistry::GetInstance().FindKernelFuncs("WaitEvents");
  ASSERT_NE(funcs, nullptr);
  ASSERT_EQ(funcs->run_func(context), ge::GRAPH_SUCCESS);
  // 与 UT 中同一场景的预期保持一致
  EXPECT_TRUE(
      memory::MultiStreamMemBlockHelper::IsOccupied(allocator_holder.stream_0_local_recycle_blocks.at(0).get(), 1, 0));
  EXPECT_FALSE(
      memory::MultiStreamMemBlockHelper::IsOccupied(allocator_holder.stream_0_local_recycle_blocks.at(1).get(), 1, 0));
}

/**
 * 用例描述：FFTS 静态自动 shape 节点注册并下发 2 个 kernel 的 bin
 * 预置条件：
 *   1. 构造 SinkFFTSStaAutoNodeBin 的 KernelContext：kernel 数量为 2，并携带 bin 数据
 * 测试步骤：
 *   1. 调用 outputs_creator、run_func
 * 预期结果：
 *   1. 均返回 ge::GRAPH_SUCCESS
 */
TEST_F(RuntimeV2DefensiveBranchSt, SinkFFTSStaAutoNodeBin_SinkOk_TwoKernels) {
  const size_t kernel_num = 2UL;
  auto run_context = BuildKernelRunContext(9, 1);
  kernel::BinData bin_data;
  run_context.value_holder[0].Set(reinterpret_cast<void *>(kernel_num), nullptr);
  for (size_t i = 1; i < 4; ++i) {
    run_context.value_holder[i].Set((void *)"stub", nullptr);
  }
  run_context.value_holder[4].Set(&bin_data, nullptr);
  for (size_t i = 5; i < 8; ++i) {
    run_context.value_holder[i].Set((void *)"stub", nullptr);
  }
  run_context.value_holder[8].Set(&bin_data, nullptr);
  const auto funcs = KernelRegistry::GetInstance().FindKernelFuncs("SinkFFTSStaAutoNodeBin");
  ASSERT_NE(funcs, nullptr);
  ASSERT_EQ(funcs->outputs_creator(nullptr, run_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(funcs->run_func(run_context), ge::GRAPH_SUCCESS);
}

/**
 * 用例描述：旧版 tiling lowering 时没有算子空间注册表，走兼容 tiling 路径
 * 预置条件：
 *   1. 构造单节点图，LoweringGlobalData 不设置 space registry
 * 测试步骤：
 *   1. 调用 TilingLegacy
 * 预期结果：
 *   1. 返回的 value holder 数量等于 TilingContext 的输出数量
 */
TEST_F(RuntimeV2DefensiveBranchFrameSt, TilingLegacy_UseCompatibleTiling_SpaceRegistryIsAbsent) {
  auto graph = ShareGraph::AicoreGraph();
  ASSERT_NE(graph, nullptr);
  auto node = graph->FindNode("add1");
  ASSERT_NE(node, nullptr);

  LoweringGlobalData global_data;
  const bg::ValueHolderPtr platform_info = nullptr;
  auto tiling_ret = bg::TilingLegacy(node, {}, {}, platform_info, global_data);
  ASSERT_EQ(tiling_ret.size(), TilingContext::kOutputNum);
}

/**
 * 用例描述：静态 AI Core 参数更新 kernel 执行时，把输入输出地址与工作空间写入参数内存
 * 预置条件：
 *   1. 构造 FFTSUpdateStaAICoreArgs 的 KernelContext：3 个 workspace、2 输入 1 输出、参数内存
 * 测试步骤：
 *   1. 调用 outputs_creator、run_func
 * 预期结果：
 *   1. 均返回 ge::GRAPH_SUCCESS
 */
TEST_F(RuntimeV2DefensiveBranchSt, FFTSUpdateStaAICoreArgs_UpdateOk_HostArgs) {
  WorkspaceHolder workspace;
  InitWorkspaceHolder(workspace, 3U);
  auto work_space_vector = CreateWorkspaceVector(3UL, workspace.gtd);
  AICoreSinkRet sink_ret;
  std::vector<int8_t> device_data{1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
  GertTensorData tensor_data = {(uint8_t *)device_data.data(), 0U, kTensorPlacementEnd, -1};
  auto host_args = CreateRtArgsHostBuffer();
  std::vector<char> dev_mem(host_args.size());
  NodeMemPara node_para;
  node_para.host_addr = host_args.data();
  node_para.dev_addr = dev_mem.data();

  const size_t in_num = 2UL;
  const size_t out_num = 1UL;
  AICoreSubTaskFlush flush_data;
  std::vector<void *> inputs(static_cast<size_t>(StaArgsInKey::kNUM) + 3UL, nullptr);
  inputs[static_cast<size_t>(StaArgsInKey::WORKSPACE)] = work_space_vector.get();
  inputs[static_cast<size_t>(StaArgsInKey::SINK_RET)] = &sink_ret;
  inputs[static_cast<size_t>(StaArgsInKey::ARGS_PARA)] = &node_para;
  // GetInputValue 直接把输入槽中保存的值作为结果返回，因此这里存入数值本身而不是变量地址
  inputs[static_cast<size_t>(StaArgsInKey::IN_NUM)] = reinterpret_cast<void *>(in_num);
  inputs[static_cast<size_t>(StaArgsInKey::OUT_NUM)] = reinterpret_cast<void *>(out_num);
  inputs[static_cast<size_t>(StaArgsInKey::IO_START)] = &tensor_data;
  inputs[static_cast<size_t>(StaArgsInKey::IO_START) + 1] = &tensor_data;
  inputs[static_cast<size_t>(StaArgsInKey::IO_START) + 2] = &tensor_data;
  inputs[static_cast<size_t>(StaArgsInKey::IO_START) + 3] = &flush_data;
  auto run_context =
      KernelRunContextFaker()
          .KernelIONum(static_cast<size_t>(StaArgsInKey::kNUM) + 3UL, static_cast<size_t>(StaArgsOutKey::kNUM))
          .Inputs(inputs)
          .Build();
  auto context = run_context.GetContext<KernelContext>();
  const auto funcs = KernelRegistry::GetInstance().FindKernelFuncs("FFTSUpdateStaAICoreArgs");
  ASSERT_NE(funcs, nullptr);
  ASSERT_EQ(funcs->outputs_creator(nullptr, context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(funcs->run_func(context), ge::GRAPH_SUCCESS);
}

/**
 * 用例描述：静态 AI Core 参数更新后，把工作空间与参数内存信息填充到异常 dump 信息中
 * 预置条件：
 *   1. 构造 StaticManualUpdateExceptionDumpInfo 的 KernelContext：2 个 workspace、参数内存
 * 测试步骤：
 *   1. 调用 exception_dump_info_filler、run_func
 * 预期结果：
 *   1. 均返回 ge::GRAPH_SUCCESS
 */
TEST_F(RuntimeV2DefensiveBranchSt, StaticManualUpdateExceptionDumpInfo_FillOk_WorkspaceAndArgs) {
  WorkspaceHolder workspace;
  InitWorkspaceHolder(workspace, 100U);
  auto work_space_vector = CreateWorkspaceVector(2UL, workspace.gtd);
  auto host_args = CreateRtArgsHostBuffer();
  std::vector<char> dev_mem(host_args.size());
  NodeMemPara node_para;
  node_para.size = host_args.size();
  node_para.host_addr = host_args.data();
  node_para.dev_addr = dev_mem.data();

  std::vector<void *> inputs(static_cast<size_t>(ManualExceptionDumpKey::RESERVED), nullptr);
  inputs[static_cast<size_t>(ManualExceptionDumpKey::WORKSPACE)] = work_space_vector.get();
  inputs[static_cast<size_t>(ManualExceptionDumpKey::ARGS_PARA)] = &node_para;
  auto run_context = KernelRunContextFaker()
                         .KernelIONum(static_cast<size_t>(ManualExceptionDumpKey::RESERVED), 0U)
                         .Inputs(inputs)
                         .Build();
  auto context = run_context.GetContext<KernelContext>();
  ExceptionDumpUint dump_unit;
  ExecutorExceptionDumpInfoWrapper wrapper(&dump_unit);
  const auto funcs = KernelRegistry::GetInstance().FindKernelFuncs("StaticManualUpdateExceptionDumpInfo");
  ASSERT_NE(funcs, nullptr);
  ASSERT_EQ(funcs->exception_dump_info_filler(context, wrapper), ge::GRAPH_SUCCESS);
  ASSERT_EQ(funcs->run_func(context), ge::GRAPH_SUCCESS);
}
}  // namespace gert
