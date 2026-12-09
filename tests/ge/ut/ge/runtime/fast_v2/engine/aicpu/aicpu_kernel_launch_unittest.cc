/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <vector>
#include <map>
#include <gtest/gtest.h>
#include <kernel/memory/mem_block.h>
#include "stub/gert_runtime_stub.h"
#include "faker/kernel_run_context_facker.h"
#include "register/kernel_registry.h"
#include "aicpu_engine_struct.h"
#include "engine/aicpu/kernel/aicpu_args_handler.h"
#include "engine/aicpu/kernel/aicpu_bin_handler.h"
#include "engine/aicpu/kernel/aicpu_ext_info_handle.h"
#include "engine/aicpu/kernel/aicpu_resource_manager.h"
#include "graph/op_desc.h"
#include "graph/compute_graph.h"
#include "graph/op_kernel_bin.h"
#include "aicpu_task_struct.h"
#include "faker/aicpu_ext_info_faker.h"
#include "kernel/memory/host_mem_allocator.h"
#include "core/utils/rt2_tensor_utils.h"
#include "graph/load/model_manager/model_manager.h"
#include "subscriber/dumper/executor_dumper.h"

namespace gert {
using AicpuExtInfo = aicpu::FWKAdapter::ExtInfo;
using AicpuShapeAndType = aicpu::FWKAdapter::ShapeAndType;
using CustAICPUKernelPtr = std::shared_ptr<ge::OpKernelBin>;

namespace {
struct AicpuTaskStruct {
  aicpu::AicpuParamHead head;
  uint64_t io_addrp[6];
} __attribute__((packed));

class TaskIdAclStub : public AclRuntimeStubImpl {
 public:
  aclError aclrtGetThreadLastTaskIdAndStreamId(uint32_t *task_id, uint32_t *stream_id) override {
    ++query_count;
    *task_id = 0x1234ABCDU;
    *stream_id = 37U;
    return result;
  }

  aclError result = ACL_SUCCESS;
  uint32_t query_count = 0U;
};

class CpuFuncAclStub : public AclRuntimeStubImpl {
 public:
  aclError aclrtGetCurrentContext(aclrtContext *context) override {
    *context = current_context;
    return ACL_SUCCESS;
  }

  aclError aclrtBinaryLoadFromData(const void *data, size_t length, const aclrtBinaryLoadOptions *options,
                                   aclrtBinHandle *bin_handle) override {
    (void)data;
    (void)length;
    (void)options;
    *bin_handle = reinterpret_cast<void *>(reinterpret_cast<uintptr_t>(current_context) + 0x2000UL);
    return ACL_SUCCESS;
  }

  aclError aclrtRegisterCpuFunc(const aclrtBinHandle handle, const char *func_name, const char *kernel_name,
                                aclrtFuncHandle *func_handle) override {
    calls.emplace_back("Register");
    if (register_result != ACL_SUCCESS) {
      return register_result;
    }
    // Runtime deduplicates by kernel_name, even when func_name differs.
    const auto result = registered_funcs[handle].emplace(kernel_name, func_name);
    *func_handle = &result.first->second;
    last_func_handle = *func_handle;
    device_ready = true;
    return ACL_SUCCESS;
  }

  aclError aclrtLaunchKernelWithHostArgs(aclrtFuncHandle func_handle, uint32_t, aclrtStream, aclrtLaunchKernelCfg *,
                                         void *, size_t, aclrtPlaceHolderInfo *, size_t) override {
    EXPECT_TRUE(device_ready);
    EXPECT_EQ(func_handle, last_func_handle);
    EXPECT_FALSE(calls.empty());
    if (!calls.empty()) {
      EXPECT_EQ(calls.back(), "Register");
    }
    calls.emplace_back("Launch");
    if (!device_ready || func_handle == nullptr || func_handle != last_func_handle) {
      return ACL_ERROR_FAILURE;
    }
    launched_funcs.push_back(*reinterpret_cast<std::string *>(func_handle));
    device_ready = false;
    return launch_result;
  }

  aclError aclrtBinaryUnLoad(aclrtBinHandle bin_handle) override {
    (void)bin_handle;
    return ACL_SUCCESS;
  }

  aclrtContext current_context = reinterpret_cast<void *>(1UL);
  std::map<aclrtBinHandle, std::map<std::string, std::string>> registered_funcs;
  std::vector<std::string> calls;
  std::vector<std::string> launched_funcs;
  aclError register_result = ACL_SUCCESS;
  aclError launch_result = ACL_SUCCESS;
  aclrtFuncHandle last_func_handle = nullptr;
  bool device_ready = false;
};

class CpuFallbackRuntimeStub : public RuntimeStubImpl {
 public:
  rtError_t rtAicpuKernelLaunchExWithArgs(uint32_t kernel_type, const char *, uint32_t block_dim,
                                          const rtAicpuArgsEx_t *args, rtSmDesc_t *, rtStream_t,
                                          uint32_t flag) override {
    ++launch_count;
    last_kernel_type = kernel_type;
    last_flag = flag;
    EXPECT_EQ(block_dim, 1U);
    EXPECT_NE(args, nullptr);
    if (args != nullptr) {
      const auto buffer = static_cast<const char *>(args->args);
      last_function.assign(buffer + args->kernelNameAddrOffset, args->soNameAddrOffset - args->kernelNameAddrOffset);
    }
    return launch_result;
  }

  uint32_t launch_count = 0U;
  uint32_t last_kernel_type = 0U;
  uint32_t last_flag = 0U;
  std::string last_function;
  rtError_t launch_result = RT_ERROR_NONE;
};

std::shared_ptr<KernelRunContextHolder> BuildCustBinHandle(KernelRegistry &registry, const ge::OpDescPtr &op_desc,
                                                           const uint32_t kernel_type, std::string &so_name,
                                                           std::string &op_type) {
  auto context_owner = std::make_shared<KernelRunContextHolder>(BuildKernelRunContext(4, 2));
  auto &context = *context_owner;
  context.value_holder[0].Set(op_desc.get(), nullptr);
  context.value_holder[1].Set(op_type.data(), nullptr);
  context.value_holder[2].Set(reinterpret_cast<void *>(kernel_type), nullptr);
  context.value_holder[3].Set(so_name.data(), nullptr);
  const auto funcs = registry.FindKernelFuncs("BuildCCArgsBinHandle");
  EXPECT_EQ(funcs->outputs_creator(nullptr, context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(funcs->run_func(context), ge::GRAPH_SUCCESS);
  auto kernel_context = context.GetContext<KernelContext>();
  const auto bin_handle = kernel_context->GetOutputPointer<rtBinHandle>(0U);
  const auto lease = kernel_context->GetOutputPointer<CustAicpuBinLease>(1U);
  EXPECT_NE(bin_handle, nullptr);
  if (bin_handle != nullptr) {
    EXPECT_NE(*bin_handle, nullptr);
  }
  EXPECT_NE(lease, nullptr);
  return context_owner;
}

void ReleaseCustBinHandle(KernelRegistry &registry, const std::shared_ptr<KernelRunContextHolder> &owner) {
  auto context = BuildKernelRunContext(1, 0);
  context.value_holder[0].Set(owner->GetContext<KernelContext>()->GetOutputPointer<CustAicpuBinLease>(1U), nullptr);
  EXPECT_EQ(registry.FindKernelFuncs("ReleaseCustAicpuBinHandle")->run_func(context), ge::GRAPH_SUCCESS);
}

ge::graphStatus LaunchCustCCKernel(KernelRegistry &registry, rtBinHandle *bin_handle, std::string &function_name,
                                   std::string &node_type) {
  AicpuCCArgsHandler args_handler("temp", 1, false);
  AicpuTaskStruct args = {};
  args.head.length = sizeof(args);
  args.head.ioAddrNum = 1U;
  const std::string arg_data(reinterpret_cast<char *>(&args), sizeof(args));
  EXPECT_EQ(args_handler.BuildCCArgs(arg_data, function_name, "libcust_cpu_kernels.so", 0U), ge::GRAPH_SUCCESS);
  auto context = BuildKernelRunContext(8, 0);
  context.value_holder[0].Set(&args_handler, nullptr);
  context.value_holder[1].Set(nullptr, nullptr);
  context.value_holder[2].Set(reinterpret_cast<void *>(1U), nullptr);
  const auto kernel_type = static_cast<uint32_t>(ge::ccKernelType::CUST_AI_CPU);
  context.value_holder[3].Set(reinterpret_cast<void *>(kernel_type), nullptr);
  context.value_holder[5].Set(*bin_handle, nullptr);
  context.value_holder[6].Set(function_name.data(), nullptr);
  context.value_holder[7].Set(node_type.data(), nullptr);
  return registry.FindKernelFuncs("AicpuLaunchCCKernel")->run_func(context);
}

ge::OpDescPtr MakeCustOpDesc() {
  auto op_desc = std::make_shared<ge::OpDesc>("fourth_aicpu_op", "Add");
  auto bin = std::make_shared<ge::OpKernelBin>("fourth_aicpu_op", std::vector<char>(1U, 'a'));
  op_desc->SetExtAttr(ge::OP_EXTATTR_CUSTAICPU_KERNEL, bin);
  return op_desc;
}
}  // namespace

class AicpuKernelLaunchUT : public testing::Test {
 public:
  memory::HostMemAllocator host_mem_allocator_;
  memory::HostGertMemAllocator host_gert_mem_allocator_{&host_mem_allocator_};
  KernelRegistry &registry = KernelRegistry::GetInstance();
};

TEST_F(AicpuKernelLaunchUT, CustomWithoutBinaryPreservesLegacyMainAndMemcpyEntries) {
  auto rt_stub = std::make_unique<CpuFallbackRuntimeStub>();
  auto *fallback = rt_stub.get();
  auto acl_stub = std::make_unique<CpuFuncAclStub>();
  auto *cpu_func = acl_stub.get();
  GertRuntimeStub runtime_stub(std::move(rt_stub), true, std::move(acl_stub));
  rtBinHandle handle = nullptr;
  std::string node_type = "Custom";
  for (std::string function : {"RunCpuKernel", "RunCpuKernelMemCpy"}) {
    ASSERT_EQ(LaunchCustCCKernel(registry, &handle, function, node_type), ge::GRAPH_SUCCESS);
    EXPECT_EQ(fallback->last_function, function);
    EXPECT_EQ(fallback->last_kernel_type, static_cast<uint32_t>(rtKernelType_t::KERNEL_TYPE_AICPU_CUSTOM));
    EXPECT_EQ(fallback->last_flag, static_cast<uint32_t>(RT_KERNEL_CUSTOM_AICPU));
  }
  EXPECT_EQ(fallback->launch_count, 2U);
  EXPECT_TRUE(cpu_func->calls.empty());
  fallback->launch_result = static_cast<rtError_t>(1);
  std::string function = "RunCpuKernel";
  EXPECT_NE(LaunchCustCCKernel(registry, &handle, function, node_type), ge::GRAPH_SUCCESS);
  EXPECT_EQ(fallback->launch_count, 3U);
  EXPECT_TRUE(cpu_func->calls.empty());
}

TEST_F(AicpuKernelLaunchUT, test_run_launch_tf_kernel) {
  auto run_context = BuildKernelRunContext(2, 0);
  AicpuTfArgsHandler args_handler("temp", 1, false);
  std::string arg_data = "111";
  std::string task_info = "222";
  size_t ext_info_size = 20;
  args_handler.SetAsyncTimeout(0);
  args_handler.SetBlockOp(true);
  rtEvent_t rtEvent = reinterpret_cast<void *>(1);
  args_handler.SetRtEvent(rtEvent);
  args_handler.BuildTfArgs(arg_data, task_info, ext_info_size, 0, 0);
  run_context.value_holder[0].Set(&args_handler, nullptr);

  auto temp_addr = std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[20]);
  GertTensorData temp_buffer = {temp_addr.get(), 20, kOnHost, -1};
  run_context.value_holder[1].Set(&temp_buffer, nullptr);
  ASSERT_EQ(registry.FindKernelFuncs("UpdateAicpuIoAddr")->run_func(run_context), ge::GRAPH_SUCCESS);
  uint64_t *io_addrs = reinterpret_cast<uint64_t *>(args_handler.GetIoAddr());
  EXPECT_EQ(io_addrs[0], 0);
  temp_buffer.SetPlacement(kTensorPlacementEnd);
  ASSERT_EQ(registry.FindKernelFuncs("UpdateAicpuIoAddr")->run_func(run_context), ge::GRAPH_SUCCESS);
  EXPECT_NE(io_addrs[0], 0);

  auto run_context2 = BuildKernelRunContext(4, 0);
  run_context2.value_holder[0].Set(&args_handler, nullptr);
  rtStream_t stream = nullptr;
  run_context2.value_holder[1].Set(stream, nullptr);
  rtFuncHandle bin_handle = nullptr;
  run_context2.value_holder[2].Set(&bin_handle, nullptr);
  std::string node_type = "test_aicpu";
  run_context2.value_holder[3].Set(const_cast<char *>(node_type.c_str()), nullptr);
  ASSERT_EQ(registry.FindKernelFuncs("AicpuLaunchTfKernel")->run_func(run_context2), ge::GRAPH_SUCCESS);

  auto ret = registry.FindKernelFuncs("AicpuLaunchTfKernel")->trace_printer(run_context2);
  EXPECT_FALSE(ret.empty());
}

TEST_F(AicpuKernelLaunchUT, LaunchTraceUsesThreadLastTaskAndStreamIds) {
  auto acl_stub = std::make_unique<TaskIdAclStub>();
  auto *task_id_stub = acl_stub.get();
  GertRuntimeStub runtime_stub(std::make_unique<RuntimeStubImpl>(), true, std::move(acl_stub));
  AicpuTfArgsHandler args_handler("temp", 0, false);
  ASSERT_EQ(args_handler.BuildTfArgs("111", "222", 20, 0, 0), ge::GRAPH_SUCCESS);
  auto run_context = BuildKernelRunContext(4, 0);
  run_context.value_holder[0].Set(&args_handler, nullptr);
  run_context.value_holder[1].Set(nullptr, nullptr);
  run_context.value_holder[2].Set(reinterpret_cast<void *>(1UL), nullptr);
  run_context.value_holder[3].Set(nullptr, nullptr);

  for (const auto *kernel_name : {"AicpuLaunchTfKernel", "AicpuLaunchCCKernel"}) {
    const auto *funcs = registry.FindKernelFuncs(kernel_name);
    ASSERT_NE(funcs, nullptr);
    task_id_stub->result = ACL_SUCCESS;
    auto msgs = funcs->trace_printer(run_context);
    ASSERT_FALSE(msgs.empty());
    EXPECT_EQ(msgs.back(), "stream_id=37, task_id=43981, flip_num=4660, flip_task_id=305441741");

    task_id_stub->result = ACL_ERROR_FAILURE;
    msgs = funcs->trace_printer(run_context);
    ASSERT_FALSE(msgs.empty());
    EXPECT_TRUE(msgs.back().empty());
  }
  EXPECT_EQ(task_id_stub->query_count, 4U);
}

TEST_F(AicpuKernelLaunchUT, test_FillLaunchArgs) {
  std::string args(100, '0');
  AicpuTaskStruct aicpu_args;
  aicpu_args.head.length = args.size();
  aicpu_args.head.ioAddrNum = 1;
  ASSERT_EQ(memcpy_s(args.data(), args.size(), &aicpu_args, sizeof(AicpuTaskStruct)), EOK);
  AicpuCCArgsHandler args_handler("temp", 1, false);
  args_handler.BuildHostCCArgs(args, 1);

  auto run_context = BuildKernelRunContext(1, 0);
  run_context.value_holder[0].Set(&args_handler, nullptr);

  ExceptionDumpUint dump_unit;
  ExecutorExceptionDumpInfoWrapper wrapper(&dump_unit);
  ASSERT_EQ(registry.FindKernelFuncs("BuildHostCCArgs")->exception_dump_info_filler(run_context, wrapper),
            ge::GRAPH_SUCCESS);
  EXPECT_EQ(dump_unit.is_host_args, true);
}

TEST_F(AicpuKernelLaunchUT, test_create_and_destroy_session) {
  auto run_context = BuildKernelRunContext(1, 1);
  uint64_t session_id = 1;
  run_context.value_holder[0].Set(reinterpret_cast<void *>(session_id), nullptr);
  ASSERT_EQ(registry.FindKernelFuncs("EnsureCreateTfSession")->run_func(run_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(registry.FindKernelFuncs("EnsureCreateTfSession")->run_func(run_context), ge::GRAPH_SUCCESS);
}

TEST_F(AicpuKernelLaunchUT, test_calc_block_dim) {
  auto run_context = BuildKernelRunContext(2, 1);
  int32_t block_dim_index = 0;
  Shape shape({1});
  uint32_t block_dim = 0;
  run_context.value_holder[0].Set(reinterpret_cast<void *>(block_dim_index), nullptr);
  run_context.value_holder[1].Set(&shape, nullptr);
  run_context.value_holder[2].Set(reinterpret_cast<void *>(block_dim), nullptr);
  ASSERT_EQ(registry.FindKernelFuncs("CalcBlockDim")->run_func(run_context), ge::GRAPH_SUCCESS);
}

TEST_F(AicpuKernelLaunchUT, test_build_aicpu_args) {
  auto alloc_handle_context = BuildKernelRunContext(11, 1);
  auto ext_data = GetFakeExtInfo();
  auto ext_len = ext_data.size();
  std::string node_name = "Add";
  auto input_num = 2U;
  auto output_num = 1U;
  auto unknown_shape_type = ge::DEPEND_COMPUTE;
  auto host_args_addr = std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[500]);
  auto device_args_addr = std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[500]);
  uint64_t session_id = 0U;
  bool is_block_op = true;
  uint32_t event_id = 0;
  rtEvent_t rt_event = reinterpret_cast<void *>(0x05000);
  alloc_handle_context.value_holder[0].Set(const_cast<char *>(ext_data.c_str()), nullptr);
  alloc_handle_context.value_holder[1].Set(reinterpret_cast<void *>(ext_len), nullptr);
  alloc_handle_context.value_holder[2].Set(const_cast<char *>(node_name.c_str()), nullptr);
  alloc_handle_context.value_holder[3].Set(reinterpret_cast<void *>(input_num), nullptr);
  alloc_handle_context.value_holder[4].Set(reinterpret_cast<void *>(output_num), nullptr);
  alloc_handle_context.value_holder[5].Set(reinterpret_cast<void *>(unknown_shape_type), nullptr);
  alloc_handle_context.value_holder[6].Set(host_args_addr.get(), nullptr);
  alloc_handle_context.value_holder[7].Set(device_args_addr.get(), nullptr);
  alloc_handle_context.value_holder[8].Set(reinterpret_cast<void *>(session_id), nullptr);
  alloc_handle_context.value_holder[9].Set(reinterpret_cast<void *>(is_block_op), nullptr);
  alloc_handle_context.value_holder[10].Set(reinterpret_cast<void *>(event_id), nullptr);

  ASSERT_EQ(registry.FindKernelFuncs("BuildExtInfoHandle")->outputs_creator(nullptr, alloc_handle_context),
            ge::GRAPH_SUCCESS);
  ASSERT_EQ(registry.FindKernelFuncs("BuildExtInfoHandle")->run_func(alloc_handle_context), ge::GRAPH_SUCCESS);

  auto ext_handle = alloc_handle_context.GetContext<KernelContext>()->GetOutputPointer<AicpuExtInfoHandler>(0U);
  ASSERT_NE(ext_handle, nullptr);

  auto tf_run_context = BuildKernelRunContext(13, 1);
  static std::shared_ptr<STR_FWK_OP_KERNEL> str_fwkop_kernel_ptr;
  str_fwkop_kernel_ptr = std::make_shared<STR_FWK_OP_KERNEL>();
  str_fwkop_kernel_ptr->fwkKernelType = 0;  // FMK_KERNEL_TYPE_TF;
  aicpu::FWKAdapter::FWKOperateParam *str_tf_kernel = &(str_fwkop_kernel_ptr->fwkKernelBase.fwk_kernel);
  str_tf_kernel->opType = aicpu::FWKAdapter::FWK_ADPT_KERNEL_RUN;
  str_tf_kernel->sessionID = 2;
  str_tf_kernel->kernelID = 1;
  auto tf_args_len = sizeof(STR_FWK_OP_KERNEL) + 500;
  auto tf_args_addr = std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[tf_args_len]);
  size_t arg_size = sizeof(STR_FWK_OP_KERNEL);
  std::string task_info = "task_info";
  size_t task_size = task_info.size();
  auto ext_size = 20;
  auto io_num = 1;
  std::string op_name = "temp";
  bool need_device_ext = false;
  int64_t step_id = 0U;
  uint32_t async_timeout = 0;

  tf_run_context.value_holder[0].Set(reinterpret_cast<void *>(io_num), nullptr);
  tf_run_context.value_holder[1].Set(op_name.data(), nullptr);
  tf_run_context.value_holder[2].Set(reinterpret_cast<void *>(need_device_ext), nullptr);
  tf_run_context.value_holder[3].Set(str_fwkop_kernel_ptr.get(), nullptr);
  tf_run_context.value_holder[4].Set(reinterpret_cast<void *>(arg_size), nullptr);
  tf_run_context.value_holder[5].Set(reinterpret_cast<void *>(ext_size), nullptr);
  tf_run_context.value_holder[6].Set(reinterpret_cast<void *>(is_block_op), nullptr);
  tf_run_context.value_holder[7].Set(rt_event, nullptr);
  tf_run_context.value_holder[8].Set(reinterpret_cast<void *>(async_timeout), nullptr);
  tf_run_context.value_holder[9].Set(task_info.data(), nullptr);
  tf_run_context.value_holder[10].Set(reinterpret_cast<void *>(task_size), nullptr);
  tf_run_context.value_holder[11].Set(reinterpret_cast<void *>(session_id), nullptr);
  tf_run_context.value_holder[12].Set(reinterpret_cast<void *>(step_id), nullptr);
  ASSERT_EQ(registry.FindKernelFuncs("BuildTfArgs")->outputs_creator(nullptr, tf_run_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(registry.FindKernelFuncs("BuildTfArgs")->run_func(tf_run_context), ge::GRAPH_SUCCESS);

  auto cc_run_context = BuildKernelRunContext(13, 1);
  std::string so_name = "libcpu_kernels.so";
  std::string kernel_name = "RunCpuKernel";
  const auto kernel_name_size = kernel_name.size();
  const auto so_name_size = so_name.size();

  std::string args(100, '0');
  AicpuTaskStruct aicpu_args;
  aicpu_args.head.length = args.size();
  aicpu_args.head.ioAddrNum = 1;
  ASSERT_EQ(memcpy_s(args.data(), args.size(), &aicpu_args, sizeof(AicpuTaskStruct)), EOK);

  cc_run_context.value_holder[0].Set(reinterpret_cast<void *>(io_num), nullptr);
  cc_run_context.value_holder[1].Set(op_name.data(), nullptr);
  cc_run_context.value_holder[2].Set(reinterpret_cast<void *>(need_device_ext), nullptr);
  cc_run_context.value_holder[3].Set(args.data(), nullptr);
  cc_run_context.value_holder[4].Set(reinterpret_cast<void *>(args.size()), nullptr);
  cc_run_context.value_holder[5].Set(reinterpret_cast<void *>(ext_size), nullptr);
  cc_run_context.value_holder[6].Set(reinterpret_cast<void *>(is_block_op), nullptr);
  cc_run_context.value_holder[7].Set(rt_event, nullptr);
  tf_run_context.value_holder[8].Set(reinterpret_cast<void *>(async_timeout), nullptr);
  cc_run_context.value_holder[9].Set(const_cast<char *>(kernel_name.c_str()), nullptr);
  cc_run_context.value_holder[10].Set(reinterpret_cast<void *>(kernel_name_size), nullptr);
  cc_run_context.value_holder[11].Set(const_cast<char *>(so_name.c_str()), nullptr);
  cc_run_context.value_holder[12].Set(reinterpret_cast<void *>(so_name_size), nullptr);
  ASSERT_EQ(registry.FindKernelFuncs("BuildCCArgs")->outputs_creator(nullptr, cc_run_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(registry.FindKernelFuncs("BuildCCArgs")->run_func(cc_run_context), ge::GRAPH_SUCCESS);

  auto host_run_context = BuildKernelRunContext(6, 1);
  host_run_context.value_holder[0].Set(reinterpret_cast<void *>(io_num), nullptr);
  host_run_context.value_holder[1].Set(op_name.data(), nullptr);
  host_run_context.value_holder[2].Set(reinterpret_cast<void *>(need_device_ext), nullptr);
  host_run_context.value_holder[3].Set(args.data(), nullptr);
  host_run_context.value_holder[4].Set(reinterpret_cast<void *>(args.size()), nullptr);
  host_run_context.value_holder[5].Set(reinterpret_cast<void *>(ext_size), nullptr);

  ASSERT_EQ(registry.FindKernelFuncs("BuildHostCCArgs")->outputs_creator(nullptr, host_run_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(registry.FindKernelFuncs("BuildHostCCArgs")->run_func(host_run_context), ge::GRAPH_SUCCESS);
}

TEST_F(AicpuKernelLaunchUT, test_run_launch_cc_kernel_with_block) {
  rtFuncHandle bin_handle = nullptr;
  AicpuCCArgsHandler args_handler("temp", 1, false);
  std::string arg_data = "111";
  std::string so_name = "libcpu_kernels.so";
  std::string kernel_name = "RunCpuKernel";
  size_t ext_info_size = 200;
  args_handler.BuildCCArgs(arg_data, kernel_name, so_name, ext_info_size);
  args_handler.SetBlockOp(true);
  rtEvent_t rt_event = reinterpret_cast<void *>(0x01);
  args_handler.SetRtEvent(rt_event);

  rtStream_t stream = nullptr;
  uint32_t kernel_type = 6;

  auto run_context2 = BuildKernelRunContext(8, 0);
  run_context2.value_holder[0].Set(&args_handler, nullptr);
  run_context2.value_holder[1].Set(stream, nullptr);
  run_context2.value_holder[2].Set(reinterpret_cast<void *>(1), nullptr);
  run_context2.value_holder[3].Set(reinterpret_cast<void *>(kernel_type), nullptr);
  run_context2.value_holder[5].Set(&bin_handle, nullptr);
  run_context2.value_holder[6].Set(nullptr, nullptr);
  std::string node_type = "test_aicpu";
  run_context2.value_holder[7].Set(const_cast<char *>(node_type.c_str()), nullptr);
  ASSERT_EQ(registry.FindKernelFuncs("AicpuLaunchCCKernel")->run_func(run_context2), ge::GRAPH_SUCCESS);
  auto ret = registry.FindKernelFuncs("AicpuLaunchCCKernel")->trace_printer(run_context2);
  EXPECT_FALSE(ret.empty());
}

TEST_F(AicpuKernelLaunchUT, test_alloc_hostcpu_output_memory) {
  size_t size = 1;
  auto run_context = BuildKernelRunContext(2, 1);
  run_context.value_holder[0].Set((void *)size, nullptr);
  run_context.value_holder[1].Set((void *)(&host_gert_mem_allocator_), nullptr);

  ASSERT_EQ(registry.FindKernelFuncs("AllocHostCpuOutputMemory")->outputs_creator(nullptr, run_context),
            ge::GRAPH_SUCCESS);
  ASSERT_EQ(registry.FindKernelFuncs("AllocHostCpuOutputMemory")->run_func(run_context), ge::GRAPH_SUCCESS);
}

TEST_F(AicpuKernelLaunchUT, test_creat_event) {
  auto tmp_graph = std::make_shared<ge::ComputeGraph>("tmp_graph");
  auto tmp_op_desc = std::make_shared<ge::OpDesc>("tmp_opdesc", "Dequeue");
  ASSERT_NE(tmp_graph, nullptr);
  ASSERT_NE(tmp_op_desc, nullptr);
  auto node = tmp_graph->AddNode(tmp_op_desc);
  ASSERT_NE(node, nullptr);
  auto run_context = BuildKernelRunContext(0, 2);
  ASSERT_EQ(registry.FindKernelFuncs("CreateEvent")->run_func(run_context), ge::GRAPH_SUCCESS);

  auto event = run_context.GetContext<KernelContext>()->GetOutputPointer<rtEvent_t>(0U);
  (void)run_context.GetContext<KernelContext>()->GetOutputPointer<uint32_t>(1U);
  ASSERT_NE(event, nullptr);
  auto run_context2 = BuildKernelRunContext(1, 0);
  run_context2.value_holder[0].Set(*event, nullptr);
  ASSERT_EQ(registry.FindKernelFuncs("DestroyEvent")->run_func(run_context2), ge::GRAPH_SUCCESS);
}

TEST_F(AicpuKernelLaunchUT, test_run_new_launch_cc_kernel) {
  rtFuncHandle tmp_function_handle = nullptr;
  rtFuncHandle bin_handle = &tmp_function_handle;
  AicpuCCArgsHandler args_handler("temp", 1, false);
  std::string arg_data = "111";
  std::string so_name = "libcpu_kernels.so";
  std::string kernel_name = "RunCpuKernel";
  size_t ext_info_size = 200;
  args_handler.BuildCCArgs(arg_data, kernel_name, so_name, ext_info_size);
  args_handler.SetBlockOp(true);
  rtEvent_t rt_event = reinterpret_cast<void *>(0x01);
  args_handler.SetRtEvent(rt_event);

  rtStream_t stream = nullptr;
  uint32_t kernel_type = 6;

  auto run_context2 = BuildKernelRunContext(8, 0);
  run_context2.value_holder[0].Set(&args_handler, nullptr);
  run_context2.value_holder[1].Set(stream, nullptr);
  run_context2.value_holder[2].Set(reinterpret_cast<void *>(1), nullptr);
  run_context2.value_holder[3].Set(reinterpret_cast<void *>(kernel_type), nullptr);
  run_context2.value_holder[5].Set(&bin_handle, nullptr);
  run_context2.value_holder[6].Set(nullptr, nullptr);
  std::string node_type = "test_aicpu";
  run_context2.value_holder[7].Set(const_cast<char *>(node_type.c_str()), nullptr);
  ASSERT_EQ(registry.FindKernelFuncs("AicpuLaunchCCKernel")->run_func(run_context2), ge::GRAPH_SUCCESS);
  auto ret = registry.FindKernelFuncs("AicpuLaunchCCKernel")->trace_printer(run_context2);
  EXPECT_FALSE(ret.empty());
}

TEST_F(AicpuKernelLaunchUT, test_run_new_launch_tf_kernel) {
  auto run_context = BuildKernelRunContext(2, 0);
  AicpuTfArgsHandler args_handler("temp", 1, false);
  std::string arg_data = "111";
  std::string task_info = "222";
  size_t ext_info_size = 20;
  args_handler.SetAsyncTimeout(0);
  args_handler.SetBlockOp(true);
  rtEvent_t rtEvent = reinterpret_cast<void *>(1);
  args_handler.SetRtEvent(rtEvent);
  args_handler.BuildTfArgs(arg_data, task_info, ext_info_size, 0, 0);
  run_context.value_holder[0].Set(&args_handler, nullptr);

  auto temp_addr = std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[20]);
  GertTensorData temp_buffer = {temp_addr.get(), 20, kOnHost, -1};
  run_context.value_holder[1].Set(&temp_buffer, nullptr);
  ASSERT_EQ(registry.FindKernelFuncs("UpdateAicpuIoAddr")->run_func(run_context), ge::GRAPH_SUCCESS);
  uint64_t *io_addrs = reinterpret_cast<uint64_t *>(args_handler.GetIoAddr());
  EXPECT_EQ(io_addrs[0], 0);
  temp_buffer.SetPlacement(kTensorPlacementEnd);
  ASSERT_EQ(registry.FindKernelFuncs("UpdateAicpuIoAddr")->run_func(run_context), ge::GRAPH_SUCCESS);
  EXPECT_NE(io_addrs[0], 0);

  auto run_context2 = BuildKernelRunContext(4, 0);
  run_context2.value_holder[0].Set(&args_handler, nullptr);
  rtStream_t stream = nullptr;
  run_context2.value_holder[1].Set(stream, nullptr);
  rtFuncHandle tmp_function_handle = nullptr;
  rtFuncHandle bin_handle = &tmp_function_handle;
  run_context2.value_holder[2].Set(&bin_handle, nullptr);
  std::string node_type = "test_aicpu";
  run_context2.value_holder[3].Set(const_cast<char *>(node_type.c_str()), nullptr);
  ASSERT_EQ(registry.FindKernelFuncs("AicpuLaunchTfKernel")->run_func(run_context2), ge::GRAPH_SUCCESS);

  auto ret = registry.FindKernelFuncs("AicpuLaunchTfKernel")->trace_printer(run_context2);
  EXPECT_FALSE(ret.empty());
}

TEST_F(AicpuKernelLaunchUT, test_expand_optional_input_addrs_keep_ir_order) {
  auto run_context =
      KernelRunContextFaker().KernelIONum(3, 3).NodeIoNum(2, 0).IrInputNum(3).IrInstanceNum({1U, 0U, 1U}).Build();

  auto input0_addr = std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[16]);
  auto input2_addr = std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[32]);
  ASSERT_NE(input0_addr, nullptr);
  ASSERT_NE(input2_addr, nullptr);
  GertTensorData input0 = {input0_addr.get(), 16U, kOnDeviceHbm, 0};
  GertTensorData input2 = {input2_addr.get(), 32U, kOnDeviceHbm, 0};
  auto empty_input_placement = kOnDeviceHbm;
  run_context.value_holder[0].Set(&input0, nullptr);
  run_context.value_holder[1].Set(&input2, nullptr);
  run_context.value_holder[2].Set(&empty_input_placement, nullptr);

  ASSERT_EQ(registry.FindKernelFuncs("ExpandAicpuOptionalInputAddrs")->outputs_creator(nullptr, run_context),
            ge::GRAPH_SUCCESS);
  ASSERT_EQ(registry.FindKernelFuncs("ExpandAicpuOptionalInputAddrs")->run_func(run_context), ge::GRAPH_SUCCESS);

  auto kernel_context = run_context.GetContext<KernelContext>();
  ASSERT_NE(kernel_context, nullptr);
  auto output0 = kernel_context->GetOutputPointer<GertTensorData>(0U);
  auto output1 = kernel_context->GetOutputPointer<GertTensorData>(1U);
  auto output2 = kernel_context->GetOutputPointer<GertTensorData>(2U);
  ASSERT_NE(output0, nullptr);
  ASSERT_NE(output1, nullptr);
  ASSERT_NE(output2, nullptr);

  EXPECT_EQ(output0->GetAddr(), input0.GetAddr());
  EXPECT_EQ(output0->GetSize(), input0.GetSize());
  EXPECT_EQ(output1->GetAddr(), nullptr);
  EXPECT_EQ(output1->GetSize(), 0U);
  EXPECT_EQ(output2->GetAddr(), input2.GetAddr());
  EXPECT_EQ(output2->GetSize(), input2.GetSize());
}

TEST_F(AicpuKernelLaunchUT, test_expand_optional_input_addrs_use_output_num_as_total_slots) {
  auto run_context =
      KernelRunContextFaker().KernelIONum(3, 3).NodeIoNum(3, 0).IrInputNum(2).IrInstanceNum({1U, 1U}).Build();

  auto input0_addr = std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[16]);
  auto input1_addr = std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[32]);
  ASSERT_NE(input0_addr, nullptr);
  ASSERT_NE(input1_addr, nullptr);
  GertTensorData input0 = {input0_addr.get(), 16U, kOnDeviceHbm, 0};
  GertTensorData input1 = {input1_addr.get(), 32U, kOnDeviceHbm, 0};
  auto empty_input_placement = kOnDeviceHbm;
  run_context.value_holder[0].Set(&input0, nullptr);
  run_context.value_holder[1].Set(&input1, nullptr);
  run_context.value_holder[2].Set(&empty_input_placement, nullptr);

  ASSERT_EQ(registry.FindKernelFuncs("ExpandAicpuOptionalInputAddrs")->outputs_creator(nullptr, run_context),
            ge::GRAPH_SUCCESS);
  ASSERT_EQ(registry.FindKernelFuncs("ExpandAicpuOptionalInputAddrs")->run_func(run_context), ge::GRAPH_SUCCESS);

  auto kernel_context = run_context.GetContext<KernelContext>();
  ASSERT_NE(kernel_context, nullptr);
  auto output0 = kernel_context->GetOutputPointer<GertTensorData>(0U);
  auto output1 = kernel_context->GetOutputPointer<GertTensorData>(1U);
  auto output2 = kernel_context->GetOutputPointer<GertTensorData>(2U);
  ASSERT_NE(output0, nullptr);
  ASSERT_NE(output1, nullptr);
  ASSERT_NE(output2, nullptr);

  EXPECT_EQ(output0->GetAddr(), input0.GetAddr());
  EXPECT_EQ(output0->GetSize(), input0.GetSize());
  EXPECT_EQ(output1->GetAddr(), input1.GetAddr());
  EXPECT_EQ(output1->GetSize(), input1.GetSize());
  EXPECT_EQ(output2->GetAddr(), nullptr);
  EXPECT_EQ(output2->GetSize(), 0U);
}

TEST_F(AicpuKernelLaunchUT, test_build_cc_bin_handle_without_custom_lease) {
  std::string node_type = "test_cc_aicpu";
  auto run_context = BuildKernelRunContext(4, 2);
  ge::OpDescPtr op_desc = std::make_shared<ge::OpDesc>(node_type, node_type);
  (void)ge::AttrUtils::SetBool(op_desc, "_cust_aicpu_flag", false);
  (void)ge::AttrUtils::SetStr(op_desc, "ops_json_path", "/test.json");
  run_context.value_holder[0].Set(op_desc.get(), nullptr);
  run_context.value_holder[1].Set(const_cast<char *>(node_type.c_str()), nullptr);
  const auto kernel_type = static_cast<uint32_t>(ge::ccKernelType::AI_CPU);
  run_context.value_holder[2].Set(reinterpret_cast<void *>(kernel_type), nullptr);
  std::string so_name = "libcpu_kernels.so";
  run_context.value_holder[3].Set(so_name.data(), nullptr);

  ASSERT_EQ(registry.FindKernelFuncs("BuildCCArgsBinHandle")->run_func(run_context), ge::GRAPH_SUCCESS);
  const auto context = run_context.GetContext<KernelContext>();
  ASSERT_NE(context->GetOutputPointer<rtBinHandle>(0U), nullptr);
  EXPECT_NE(*context->GetOutputPointer<rtBinHandle>(0U), nullptr);
  EXPECT_EQ(context->GetOutputPointer<CustAicpuBinLease>(1U), nullptr);
  ASSERT_TRUE(ge::AttrUtils::SetStr(op_desc, "ops_json_path", ""));
  ASSERT_EQ(registry.FindKernelFuncs("BuildCCArgsBinHandle")->run_func(run_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*context->GetOutputPointer<rtBinHandle>(0U), nullptr);
}

TEST_F(AicpuKernelLaunchUT, test_build_cust_cc_bin_handle_without_function_registration) {
  auto acl_stub = std::make_unique<CpuFuncAclStub>();
  auto *const acl_stub_ptr = acl_stub.get();
  GertRuntimeStub runtime_stub(std::make_unique<RuntimeStubImpl>(), true, std::move(acl_stub));
  std::string node_type = "test_cc_aicpu";
  vector<char> buffer(1, 'a');
  ge::OpKernelBinPtr bin = std::make_shared<ge::OpKernelBin>("op", std::move(buffer));
  auto run_context = BuildKernelRunContext(4, 2);
  ge::OpDescPtr op_desc = std::make_shared<ge::OpDesc>(node_type, node_type);
  (void)ge::AttrUtils::SetBool(op_desc, "_cust_aicpu_flag", true);
  op_desc->SetExtAttr(ge::OP_EXTATTR_CUSTAICPU_KERNEL, bin);
  run_context.value_holder[0].Set(op_desc.get(), nullptr);
  run_context.value_holder[1].Set(const_cast<char *>(node_type.c_str()), nullptr);
  const auto kernel_type = static_cast<uint32_t>(ge::ccKernelType::CUST_AI_CPU);
  run_context.value_holder[2].Set(reinterpret_cast<void *>(kernel_type), nullptr);
  std::string so_name = "libtest_cust.so";
  run_context.value_holder[3].Set(so_name.data(), nullptr);

  ASSERT_EQ(registry.FindKernelFuncs("BuildCCArgsBinHandle")->outputs_creator(nullptr, run_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(registry.FindKernelFuncs("BuildCCArgsBinHandle")->run_func(run_context), ge::GRAPH_SUCCESS);
  auto kernel_context = run_context.GetContext<KernelContext>();
  auto bin_handle = kernel_context->GetOutputPointer<rtBinHandle>(0U);
  auto lease = kernel_context->GetOutputPointer<CustAicpuBinLease>(1U);
  ASSERT_NE(bin_handle, nullptr);
  ASSERT_NE(*bin_handle, nullptr);
  ASSERT_NE(lease, nullptr);
  EXPECT_TRUE(acl_stub_ptr->calls.empty());
  EXPECT_TRUE(acl_stub_ptr->registered_funcs.empty());

  auto release_context = BuildKernelRunContext(1, 0);
  release_context.value_holder[0].Set(lease, nullptr);
  ASSERT_EQ(registry.FindKernelFuncs("ReleaseCustAicpuBinHandle")->run_func(release_context), ge::GRAPH_SUCCESS);
}

TEST_F(AicpuKernelLaunchUT, test_launch_cust_cc_functions_with_different_op_types_in_both_orders) {
  auto acl_stub = std::make_unique<CpuFuncAclStub>();
  auto *const acl_stub_ptr = acl_stub.get();
  GertRuntimeStub runtime_stub(std::make_unique<RuntimeStubImpl>(), true, std::move(acl_stub));
  const auto op_desc = MakeCustOpDesc();
  const auto kernel_type = static_cast<uint32_t>(ge::ccKernelType::CUST_AI_CPU);
  std::string so_name = "libfourth_aicpu.so";

  std::vector<std::string> op_types = {"Add", "MemCopy"};
  std::vector<std::string> func_names = {"RunCpuKernel", "RunCpuKernelMemCpy"};
  for (uintptr_t order = 0U; order < 2U; ++order) {
    acl_stub_ptr->current_context = reinterpret_cast<void *>(order + 1U);
    auto main_owner = BuildCustBinHandle(registry, op_desc, kernel_type, so_name, op_types[0]);
    auto memcpy_owner = BuildCustBinHandle(registry, op_desc, kernel_type, so_name, op_types[1]);
    auto main_bin = main_owner->GetContext<KernelContext>()->GetOutputPointer<rtBinHandle>(0U);
    auto memcpy_bin = memcpy_owner->GetContext<KernelContext>()->GetOutputPointer<rtBinHandle>(0U);
    ASSERT_NE(main_bin, nullptr);
    ASSERT_NE(memcpy_bin, nullptr);
    ASSERT_EQ(*main_bin, *memcpy_bin);
    for (size_t i = 0U; i < 2U; ++i) {
      const auto index = (i + order) % 2U;
      ASSERT_EQ(LaunchCustCCKernel(registry, index == 0U ? main_bin : memcpy_bin, func_names[index], op_types[index]),
                ge::GRAPH_SUCCESS);
      ASSERT_EQ(acl_stub_ptr->launched_funcs.size(), order * 2U + i + 1U);
      EXPECT_EQ(acl_stub_ptr->launched_funcs.back(), func_names[index]);
    }
    const auto &registered = acl_stub_ptr->registered_funcs.at(*main_bin);
    EXPECT_EQ(registered.size(), 2U);
    EXPECT_EQ(registered.at("Add"), func_names[0]);
    EXPECT_EQ(registered.at("MemCopy"), func_names[1]);
    EXPECT_NE(&registered.at("Add"), &registered.at("MemCopy"));
    ReleaseCustBinHandle(registry, main_owner);
    ReleaseCustBinHandle(registry, memcpy_owner);
  }
  EXPECT_EQ(acl_stub_ptr->calls, (std::vector<std::string>{"Register", "Launch", "Register", "Launch", "Register",
                                                           "Launch", "Register", "Launch"}));
}

TEST_F(AicpuKernelLaunchUT, test_launch_cust_cc_registers_each_time_after_readiness_invalidated) {
  auto acl_stub = std::make_unique<CpuFuncAclStub>();
  auto *const acl_stub_ptr = acl_stub.get();
  GertRuntimeStub runtime_stub(std::make_unique<RuntimeStubImpl>(), true, std::move(acl_stub));
  const auto op_desc = MakeCustOpDesc();
  const auto kernel_type = static_cast<uint32_t>(ge::ccKernelType::CUST_AI_CPU);
  std::string so_name = "libfourth_aicpu.so";
  std::string node_type = "Add";
  std::string function_name = "RunCpuKernel";
  auto owner = BuildCustBinHandle(registry, op_desc, kernel_type, so_name, node_type);
  EXPECT_TRUE(acl_stub_ptr->calls.empty());
  auto bin_handle = owner->GetContext<KernelContext>()->GetOutputPointer<rtBinHandle>(0U);
  for (size_t i = 0U; i < 2U; ++i) {
    acl_stub_ptr->device_ready = false;
    ASSERT_EQ(LaunchCustCCKernel(registry, bin_handle, function_name, node_type), ge::GRAPH_SUCCESS);
  }
  EXPECT_EQ(acl_stub_ptr->calls, (std::vector<std::string>{"Register", "Launch", "Register", "Launch"}));
  EXPECT_EQ(acl_stub_ptr->launched_funcs, (std::vector<std::string>{function_name, function_name}));
  EXPECT_EQ(acl_stub_ptr->registered_funcs.at(*bin_handle).size(), 1U);
  ReleaseCustBinHandle(registry, owner);
}

TEST_F(AicpuKernelLaunchUT, test_launch_cust_cc_registration_failure_suppresses_launch_without_fallback) {
  auto acl_stub = std::make_unique<CpuFuncAclStub>();
  auto *const acl_stub_ptr = acl_stub.get();
  auto rt_stub = std::make_unique<CpuFallbackRuntimeStub>();
  auto *const rt_stub_ptr = rt_stub.get();
  GertRuntimeStub runtime_stub(std::move(rt_stub), true, std::move(acl_stub));
  const auto op_desc = MakeCustOpDesc();
  const auto kernel_type = static_cast<uint32_t>(ge::ccKernelType::CUST_AI_CPU);
  std::string so_name = "libfourth_aicpu.so";
  std::string node_type = "Add";
  std::string function_name = "RunCpuKernel";
  auto owner = BuildCustBinHandle(registry, op_desc, kernel_type, so_name, node_type);
  EXPECT_TRUE(acl_stub_ptr->calls.empty());
  acl_stub_ptr->register_result = ACL_ERROR_FAILURE;
  auto bin_handle = owner->GetContext<KernelContext>()->GetOutputPointer<rtBinHandle>(0U);
  EXPECT_NE(LaunchCustCCKernel(registry, bin_handle, function_name, node_type), ge::GRAPH_SUCCESS);
  EXPECT_EQ(acl_stub_ptr->calls, (std::vector<std::string>{"Register"}));
  EXPECT_TRUE(acl_stub_ptr->launched_funcs.empty());
  EXPECT_TRUE(acl_stub_ptr->registered_funcs.empty());
  EXPECT_FALSE(acl_stub_ptr->device_ready);
  EXPECT_EQ(rt_stub_ptr->launch_count, 0U);
  ReleaseCustBinHandle(registry, owner);
}

TEST_F(AicpuKernelLaunchUT, CustomBinaryLaunchFailureDoesNotRetryThroughLegacyInterface) {
  auto acl_stub = std::make_unique<CpuFuncAclStub>();
  auto *cpu_func = acl_stub.get();
  auto rt_stub = std::make_unique<CpuFallbackRuntimeStub>();
  auto *fallback = rt_stub.get();
  GertRuntimeStub runtime_stub(std::move(rt_stub), true, std::move(acl_stub));
  rtBinHandle handle = reinterpret_cast<void *>(1U);
  std::string function = "RunCpuKernel";
  std::string node_type = "Custom";
  cpu_func->launch_result = ACL_ERROR_FAILURE;
  EXPECT_NE(LaunchCustCCKernel(registry, &handle, function, node_type), ge::GRAPH_SUCCESS);
  EXPECT_EQ(cpu_func->calls, (std::vector<std::string>{"Register", "Launch"}));
  EXPECT_EQ(fallback->launch_count, 0U);
}
}  // namespace gert
