/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

// OM2 溢出 dump 运行期动态开关单元测试。
// 覆盖：模型登记与摘除、检测任务注册/反注册、Reload/Unload、Node_OpDebug 刷新、
// 加载前解析、关闭后重开、失败路径与设备补偿。

#include <gtest/gtest.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <future>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "common/ge_common/ge_inner_error_codes.h"
#include "common/opskernel/ops_kernel_info_types.h"
#include "framework/runtime/dump/dump_callback_manager.h"
#include "framework/runtime/dump/dump_config.h"
#include "framework/runtime/dump/dump_transport_info.h"
#include "framework/runtime/dump/model_dump_manager.h"
#include "depends/ascendcl/src/ascendcl_stub.h"
#include "depends/runtime/src/runtime_stub.h"

using namespace testing;

namespace ge {
namespace dump {
namespace {

constexpr int32_t kAdumpSuccess = 0;
constexpr int32_t kAdumpFailed = -1;
constexpr uint32_t kModelId = 42U;
constexpr uint32_t kDeviceId = 3U;
constexpr uint32_t kTaskId = 7U;
constexpr uint32_t kStreamId = 8U;
constexpr uint32_t kAicpuLoadFlag = 1U;
const char *kOverflowOnConfig = R"({"dump":{"dump_path":"/tmp/om2_switch","dump_debug":"on"}})";
const char *kOverflowStepConfig =
    R"({"dump":{"dump_path":"/tmp/om2_switch_new","dump_debug":"on","dump_step":"0|1-3"}})";
const char *kDataDumpConfig =
    R"({"dump":{"dump_path":"/tmp/om2_data","dump_mode":"all","dump_level":"op",
              "dump_list":[{"model_name":"test_model"}]}})";

class SwitchAclStub : public AclRuntimeStub {
 public:
  std::map<void *, size_t> live;
  std::vector<std::pair<void *, size_t>> alloc_order;
  bool fail_alloc = false;
  bool fail_copy = false;
  aclError get_device_ret = ACL_SUCCESS;
  int32_t get_device_value = 0;
  aclError set_device_ret = ACL_SUCCESS;
  aclError reset_device_ret = ACL_SUCCESS;
  std::vector<int32_t> set_devices;
  std::vector<int32_t> reset_devices;

  aclError aclrtMalloc(void **ptr, size_t size, aclrtMemMallocPolicy) override {
    if (fail_alloc) {
      return ACL_ERROR_RT_INTERNAL_ERROR;
    }
    *ptr = new uint8_t[size]{};
    live[*ptr] = size;
    alloc_order.emplace_back(*ptr, size);
    return ACL_SUCCESS;
  }
  aclError aclrtFree(void *ptr) override {
    const auto iter = live.find(ptr);
    if (iter == live.end()) {
      ADD_FAILURE() << "Freeing unknown device memory.";
      return ACL_ERROR_RT_INTERNAL_ERROR;
    }
    live.erase(iter);
    delete[] static_cast<uint8_t *>(ptr);
    return ACL_SUCCESS;
  }
  aclError aclrtMemcpy(void *dst, size_t capacity, const void *src, size_t size, aclrtMemcpyKind kind) override {
    if ((kind != ACL_MEMCPY_HOST_TO_DEVICE) || (size > capacity) || (dst == nullptr) || (src == nullptr)) {
      ADD_FAILURE() << "Invalid aclrtMemcpy arguments.";
      return ACL_ERROR_RT_INTERNAL_ERROR;
    }
    if (fail_copy) {
      return ACL_ERROR_RT_INTERNAL_ERROR;
    }
    std::copy_n(static_cast<const uint8_t *>(src), size, static_cast<uint8_t *>(dst));
    return ACL_SUCCESS;
  }
  aclError aclrtGetDevice(int32_t *device_id) override {
    if (get_device_ret == ACL_SUCCESS) {
      *device_id = get_device_value;
    }
    return get_device_ret;
  }
  aclError aclrtSetDevice(int32_t device_id) override {
    set_devices.push_back(device_id);
    return set_device_ret;
  }
  aclError aclrtResetDevice(int32_t device_id) override {
    reset_devices.push_back(device_id);
    return reset_device_ret;
  }
};

class SwitchRuntimeStub : public RuntimeStub {
 public:
  std::vector<std::vector<uint8_t>> submissions;
  rtError_t load_result = RT_ERROR_NONE;
  rtError_t debug_register_result = RT_ERROR_NONE;
  uint32_t register_calls = 0U;
  uint32_t unregister_calls = 0U;
  uint32_t next_task_id = 100U;
  uint32_t next_stream_id = 200U;
  std::map<rtModel_t, const void *> registered_models;
  std::vector<std::string> events;
  size_t fail_submission = 0U;
  std::function<void()> on_unload;

  rtError_t rtDatadumpInfoLoad(const void *data, uint32_t size) override {
    const auto *bytes = static_cast<const uint8_t *>(data);
    submissions.emplace_back(bytes, bytes + size);
    DumpTransportInfo info;
    EXPECT_EQ(info.Deserialize(bytes, size), DumpTransStatus::kOk);
    events.emplace_back(info.GetModel().GetFlag() == 0U ? "unload" : "load");
    if ((info.GetModel().GetFlag() == 0U) && on_unload) {
      on_unload();
    }
    return (submissions.size() == fail_submission) ? static_cast<rtError_t>(1) : load_result;
  }
  rtError_t rtDebugRegister(rtModel_t model, uint32_t flag, const void *addr, uint32_t *streamId,
                            uint32_t *taskId) override {
    EXPECT_EQ(flag, kAllOverflow);
    events.emplace_back("register");
    ++register_calls;
    if (debug_register_result != RT_ERROR_NONE) {
      return debug_register_result;
    }
    if (taskId != nullptr) {
      *taskId = next_task_id++;
    }
    if (streamId != nullptr) {
      *streamId = next_stream_id++;
    }
    EXPECT_TRUE(registered_models.emplace(model, addr).second);
    return RT_ERROR_NONE;
  }
  rtError_t rtDebugUnRegister(rtModel_t model) override {
    events.emplace_back("unregister");
    ++unregister_calls;
    EXPECT_EQ(registered_models.erase(model), 1U);
    return RT_ERROR_NONE;
  }
};

class Om2DumpSwitchTest : public Test {
 protected:
  void SetUp() override {
    memory_ = std::make_shared<SwitchAclStub>();
    runtime_ = std::make_shared<SwitchRuntimeStub>();
    AclRuntimeStub::SetInstance(memory_);
    RuntimeStub::SetInstance(runtime_);
    DisableConfig();
  }

  void TearDown() override {
    DisableConfig();
    EXPECT_TRUE(runtime_->registered_models.empty());
    AclRuntimeStub::Reset();
    RuntimeStub::Reset();
    EXPECT_TRUE(memory_->live.empty());
  }

  static GertModelTaskDesc MakeTask(const char *op_name = "add1") {
    GertModelTaskDesc task{};
    task.op_name = op_name;
    task.task_id = kTaskId;
    task.stream_id = kStreamId;
    task.task_type = static_cast<uint32_t>(ModelTaskType::MODEL_TASK_KERNEL);
    return task;
  }

  static ModelDumpInfo MakeModelInfo(uint32_t model_id = kModelId, uint32_t device_id = kDeviceId) {
    ModelDumpInfo model{};
    model.model_id = model_id;
    model.model_name = "test_model";
    model.root_graph_name = "test_graph";
    model.device_id = device_id;
    model.rt_model_handle = reinterpret_cast<void *>(static_cast<uintptr_t>(0x100U + model_id));
    return model;
  }

  void EnableConfig(const char *config, int32_t expected = kAdumpSuccess) {
    ASSERT_EQ(DumpCallbackManager::EnableDumpCallback(0U, config, static_cast<int32_t>(std::strlen(config))), expected);
  }

  void DisableConfig(int32_t expected = kAdumpSuccess) {
    ASSERT_EQ(DumpCallbackManager::DisableDumpCallback(0U, nullptr, 0), expected);
  }

  void LoadModel(ModelDumpManager &manager, const GertModelTaskDesc &task, const ModelDumpInfo &model) {
    ASSERT_EQ(ModelDumpManager::ParseDumpConfig(), SUCCESS);
    ASSERT_EQ(manager.SetModelDumpInfo(model), SUCCESS);
    ASSERT_EQ(manager.PostprocessOm2TaskInfo(task), SUCCESS);
    ASSERT_EQ(manager.DispatchDumpInfo(), SUCCESS);
  }

  DumpTransportInfo DecodeTlv(size_t index) {
    DumpTransportInfo info;
    if (index >= runtime_->submissions.size()) {
      ADD_FAILURE() << "Missing dump frame " << index;
      return info;
    }
    EXPECT_EQ(info.Deserialize(runtime_->submissions[index].data(), runtime_->submissions[index].size()),
              DumpTransStatus::kOk);
    return info;
  }

  static const DumpTransTaskInfo *FindTask(const DumpTransportInfo &info, const std::string &op_name) {
    const size_t task_count = info.GetTaskCount();
    for (size_t i = 0U; i < task_count; ++i) {
      const DumpTransTaskInfo *task = nullptr;
      if ((info.GetTask(i, task) == DumpTransStatus::kOk) && (task != nullptr) && (task->GetOpName() == op_name)) {
        return task;
      }
    }
    return nullptr;
  }

  static uint64_t GetOutputAddress(const DumpTransTaskInfo &task) {
    const DumpTransOutputInfo *output = nullptr;
    EXPECT_EQ(task.GetOutput(0U, output), DumpTransStatus::kOk);
    return (output != nullptr) ? output->GetAddress() : 0U;
  }

  size_t CountLiveBySize(size_t size) const {
    size_t count = 0U;
    for (const auto &entry : memory_->live) {
      if (entry.second == size) {
        ++count;
      }
    }
    return count;
  }

  void *FindLiveBySize(size_t size, const void *exclude = nullptr) const {
    for (const auto &entry : memory_->live) {
      if ((entry.second == size) && (entry.first != exclude)) {
        return entry.first;
      }
    }
    return nullptr;
  }

  // 返回最近一次 2048B op_debug 分配之后紧邻的 8B p2p 地址
  void *FindLatestP2pAddress() const {
    size_t op_debug_index = memory_->alloc_order.size();
    for (size_t i = 0U; i < memory_->alloc_order.size(); ++i) {
      if (memory_->alloc_order[i].second == 2048U) {
        op_debug_index = i;
      }
    }
    if (op_debug_index == memory_->alloc_order.size()) {
      return nullptr;
    }
    for (size_t i = op_debug_index + 1U; i < memory_->alloc_order.size(); ++i) {
      if (memory_->alloc_order[i].second == 8U) {
        return memory_->alloc_order[i].first;
      }
    }
    return nullptr;
  }

  std::shared_ptr<SwitchAclStub> memory_;
  std::shared_ptr<SwitchRuntimeStub> runtime_;
};

TEST_F(Om2DumpSwitchTest, LoadOverflow_ShouldRegisterDetectionAndSendInitialFrame) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager manager(kModelId);
  LoadModel(manager, MakeTask(), MakeModelInfo());

  EXPECT_EQ(runtime_->register_calls, 1U);
  EXPECT_EQ(runtime_->registered_models.count(MakeModelInfo().rt_model_handle), 1U);
  ASSERT_EQ(runtime_->submissions.size(), 1U);

  const DumpTransportInfo info = DecodeTlv(0U);
  EXPECT_EQ(info.GetModel().GetModelId(), kModelId);
  EXPECT_EQ(info.GetModel().GetFlag(), kAicpuLoadFlag);
  EXPECT_NE(info.GetModel().GetDumpPath().find("/tmp/om2_switch/"), std::string::npos);
  EXPECT_NE(info.GetModel().GetStepIdAddr(), 0U);

  const DumpTransTaskInfo *op_debug = FindTask(info, "Node_OpDebug");
  ASSERT_NE(op_debug, nullptr);
  EXPECT_EQ(op_debug->GetTaskId(), 100U);
  EXPECT_EQ(op_debug->GetStreamId(), 200U);
  EXPECT_EQ(GetOutputAddress(*op_debug), reinterpret_cast<uint64_t>(FindLatestP2pAddress()));
  EXPECT_EQ(CountLiveBySize(2048U), 1U);
  EXPECT_EQ(CountLiveBySize(8U), 2U);
}

TEST_F(Om2DumpSwitchTest, Disable_ShouldUnloadUnregisterAndFreeDetectionBuffers) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager manager(kModelId);
  LoadModel(manager, MakeTask(), MakeModelInfo());
  DisableConfig();

  EXPECT_EQ(runtime_->unregister_calls, 1U);
  EXPECT_TRUE(runtime_->registered_models.empty());
  ASSERT_EQ(runtime_->submissions.size(), 2U);
  EXPECT_EQ(CountLiveBySize(2048U), 0U);
  EXPECT_EQ(CountLiveBySize(8U), 1U);

  const DumpTransportInfo unload = DecodeTlv(1U);
  EXPECT_EQ(unload.GetModel().GetModelId(), kModelId);
  EXPECT_EQ(unload.GetModel().GetFlag(), 0U);
  EXPECT_EQ(unload.GetTaskCount(), 1U);
  const DumpTransTaskInfo *task = nullptr;
  ASSERT_EQ(unload.GetTask(0U, task), DumpTransStatus::kOk);
  ASSERT_NE(task, nullptr);
  EXPECT_EQ(task->GetTaskId(), kTaskId);
  EXPECT_EQ(task->GetStreamId(), kStreamId);
  EXPECT_EQ(FindTask(unload, "Node_OpDebug"), nullptr);
}

TEST_F(Om2DumpSwitchTest, Reenable_ShouldReregisterAndRefreshNodeOpDebugAndReuseStepAddress) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager manager(kModelId);
  // 重开时加载阶段的任务描述已失效，普通任务应使用 SaveTask 保存的 workspace。
  {
    const uint64_t addresses[] = {0x123400U};
    const uint64_t sizes[] = {64U};
    auto task = MakeTask();
    task.workspace_num = 1U;
    task.workspace_addrs = addresses;
    task.workspace_sizes = sizes;
    LoadModel(manager, task, MakeModelInfo());
  }
  const DumpTransportInfo initial = DecodeTlv(0U);
  const uint64_t step_addr = initial.GetModel().GetStepIdAddr();
  const DumpTransTaskInfo *initial_op_debug = FindTask(initial, "Node_OpDebug");
  ASSERT_NE(initial_op_debug, nullptr);

  DisableConfig();
  EnableConfig(kOverflowStepConfig);

  EXPECT_EQ(runtime_->register_calls, 2U);
  EXPECT_EQ(runtime_->unregister_calls, 1U);
  EXPECT_EQ(runtime_->registered_models.count(MakeModelInfo().rt_model_handle), 1U);
  ASSERT_EQ(runtime_->submissions.size(), 3U);

  const DumpTransportInfo reloaded = DecodeTlv(2U);
  EXPECT_EQ(reloaded.GetModel().GetFlag(), kAicpuLoadFlag);
  EXPECT_NE(reloaded.GetModel().GetDumpPath().find("/tmp/om2_switch_new/"), std::string::npos);
  EXPECT_EQ(reloaded.GetModel().GetDumpStep(), "0|1-3");
  EXPECT_EQ(reloaded.GetModel().GetStepIdAddr(), step_addr);
  EXPECT_EQ(reloaded.GetTaskCount(), 2U);
  const auto *ordinary = FindTask(reloaded, "add1");
  ASSERT_NE(ordinary, nullptr);
  EXPECT_EQ(ordinary->GetTaskId(), kTaskId);
  EXPECT_EQ(ordinary->GetStreamId(), kStreamId);
  const DumpTransWorkspaceInfo *workspace = nullptr;
  ASSERT_EQ(ordinary->GetWorkspace(0U, workspace), DumpTransStatus::kOk);
  EXPECT_EQ(workspace->GetDataAddr(), 0x123400U);
  EXPECT_EQ(workspace->GetSize(), 64U);

  const DumpTransTaskInfo *op_debug = FindTask(reloaded, "Node_OpDebug");
  ASSERT_NE(op_debug, nullptr);
  EXPECT_EQ(op_debug->GetTaskId(), 101U);
  EXPECT_EQ(op_debug->GetStreamId(), 201U);
  EXPECT_EQ(GetOutputAddress(*op_debug), reinterpret_cast<uint64_t>(FindLatestP2pAddress()));
  EXPECT_EQ(CountLiveBySize(2048U), 1U);
}

TEST_F(Om2DumpSwitchTest, Unload_ShouldUseIndependentBufferAndKeepLoadBuffer) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager manager(kModelId);
  LoadModel(manager, MakeTask(), MakeModelInfo());
  ASSERT_EQ(runtime_->submissions.size(), 1U);
  const size_t load_payload_size = runtime_->submissions[0].size();
  void *load_buffer = FindLiveBySize(load_payload_size);
  ASSERT_NE(load_buffer, nullptr);

  DisableConfig();
  ASSERT_EQ(runtime_->submissions.size(), 2U);
  EXPECT_NE(memory_->live.find(load_buffer), memory_->live.end());
  const size_t unload_payload_size = runtime_->submissions[1].size();
  void *unload_buffer = FindLiveBySize(unload_payload_size, load_buffer);
  ASSERT_NE(unload_buffer, nullptr);
  EXPECT_NE(unload_buffer, load_buffer);
}

TEST_F(Om2DumpSwitchTest, Reload_ShouldNotChangeOrdinaryTaskNamedNodeOpDebug) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager manager(kModelId);
  LoadModel(manager, MakeTask("Node_OpDebug"), MakeModelInfo());
  DisableConfig();
  EnableConfig(kOverflowOnConfig);
  ASSERT_EQ(runtime_->submissions.size(), 3U);
  const auto frame = DecodeTlv(2U);
  const DumpTransTaskInfo *ordinary = nullptr;
  const DumpTransTaskInfo *debug = nullptr;
  ASSERT_EQ(frame.GetTask(0U, ordinary), DumpTransStatus::kOk);
  ASSERT_EQ(frame.GetTask(1U, debug), DumpTransStatus::kOk);
  EXPECT_EQ(ordinary->GetTaskId(), kTaskId);
  EXPECT_EQ(debug->GetTaskId(), 101U);
  EXPECT_EQ(GetOutputAddress(*debug), reinterpret_cast<uint64_t>(FindLatestP2pAddress()));
}

TEST_F(Om2DumpSwitchTest, Destroy_ShouldWaitForInFlightDisable) {
  EnableConfig(kOverflowOnConfig);
  void *handle = Om2DumpManagerCreate(kModelId);
  ASSERT_NE(handle, nullptr);
  LoadModel(*static_cast<ModelDumpManager *>(handle), MakeTask(), MakeModelInfo());
  std::promise<void> entered;
  std::promise<void> resume;
  auto release = resume.get_future();
  runtime_->on_unload = [&]() {
    entered.set_value();
    release.wait();
  };
  auto disable =
      std::async(std::launch::async, []() { return DumpCallbackManager::DisableDumpCallback(0U, nullptr, 0); });
  const auto reached = entered.get_future().wait_for(std::chrono::seconds(5));
  EXPECT_EQ(reached, std::future_status::ready);
  std::promise<void> started;
  auto destroy = std::async(std::launch::async, [&]() {
    started.set_value();
    Om2DumpManagerDestroy(handle);
  });
  started.get_future().wait();
  EXPECT_EQ(destroy.wait_for(std::chrono::milliseconds(20)), std::future_status::timeout);
  resume.set_value();
  EXPECT_EQ(disable.get(), kAdumpSuccess);
  destroy.get();
  runtime_->on_unload = nullptr;
  EnableConfig(kOverflowOnConfig);
  EXPECT_EQ(runtime_->events, (std::vector<std::string>{"register", "load", "unload", "unregister"}));
  EXPECT_TRUE(memory_->live.empty());
}

TEST_F(Om2DumpSwitchTest, Destroy_ShouldDetachAndReleaseResourcesEvenIfUnloadFails) {
  EnableConfig(kOverflowOnConfig);
  void *handle = Om2DumpManagerCreate(kModelId);
  ASSERT_NE(handle, nullptr);
  LoadModel(*static_cast<ModelDumpManager *>(handle), MakeTask(), MakeModelInfo());
  runtime_->load_result = static_cast<rtError_t>(1);
  Om2DumpManagerDestroy(handle);
  DisableConfig();
  EnableConfig(kOverflowOnConfig);
  EXPECT_EQ(runtime_->events, (std::vector<std::string>{"register", "load", "unload", "unregister"}));
  EXPECT_TRUE(memory_->live.empty());
}

TEST_F(Om2DumpSwitchTest, OnOnEnable_ShouldSkipCodeStream) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager manager(kModelId);
  LoadModel(manager, MakeTask(), MakeModelInfo());
  ASSERT_EQ(runtime_->submissions.size(), 1U);

  EnableConfig(kOverflowOnConfig);
  EXPECT_EQ(runtime_->submissions.size(), 1U);
  EXPECT_EQ(runtime_->register_calls, 1U);
  EXPECT_EQ(runtime_->registered_models.count(MakeModelInfo().rt_model_handle), 1U);
}

TEST_F(Om2DumpSwitchTest, UnloadFailure_ShouldKeepDetectionUntilNextDisable) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager manager(kModelId);
  LoadModel(manager, MakeTask(), MakeModelInfo());
  const auto live = memory_->live;
  runtime_->load_result = static_cast<rtError_t>(1);
  DisableConfig(kAdumpFailed);
  EXPECT_EQ(memory_->live, live);
  EXPECT_EQ(runtime_->unregister_calls, 0U);

  runtime_->load_result = RT_ERROR_NONE;
  DisableConfig();
  EXPECT_EQ(runtime_->events, (std::vector<std::string>{"register", "load", "unload", "unload", "unregister"}));
  EXPECT_EQ(CountLiveBySize(2048U), 0U);
}

TEST_F(Om2DumpSwitchTest, ReenableAfterUnloadFailure_ShouldKeepOldMappingUntilNextDisable) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager manager(kModelId);
  LoadModel(manager, MakeTask(), MakeModelInfo());
  const auto live = memory_->live;
  const auto p2p = FindLatestP2pAddress();
  const auto debug = FindLiveBySize(2048U);
  ASSERT_NE(p2p, nullptr);
  ASSERT_NE(debug, nullptr);
  const DumpTransportInfo initial = DecodeTlv(0U);
  const DumpTransTaskInfo *initial_op_debug = FindTask(initial, "Node_OpDebug");
  ASSERT_NE(initial_op_debug, nullptr);
  ASSERT_EQ(GetOutputAddress(*initial_op_debug), reinterpret_cast<uint64_t>(p2p));

  runtime_->load_result = static_cast<rtError_t>(1);
  DisableConfig(kAdumpFailed);
  ASSERT_EQ(memory_->live, live);
  const auto registered = runtime_->registered_models.find(MakeModelInfo().rt_model_handle);
  ASSERT_NE(registered, runtime_->registered_models.end());
  ASSERT_EQ(registered->second, debug);

  // 卸载失败后再次 Enable：沿用已注册的检测任务和旧映射，不重新注册也不重发。
  runtime_->load_result = RT_ERROR_NONE;
  EnableConfig(kOverflowStepConfig);
  EXPECT_EQ(runtime_->register_calls, 1U);
  EXPECT_EQ(runtime_->submissions.size(), 2U);
  EXPECT_EQ(memory_->live, live);
  const auto kept = runtime_->registered_models.find(MakeModelInfo().rt_model_handle);
  ASSERT_NE(kept, runtime_->registered_models.end());
  EXPECT_EQ(kept->second, debug);
  EXPECT_EQ(GetOutputAddress(*initial_op_debug), reinterpret_cast<uint64_t>(p2p));

  DisableConfig();
  EXPECT_EQ(runtime_->events, (std::vector<std::string>{"register", "load", "unload", "unload", "unregister"}));
  EXPECT_EQ(CountLiveBySize(2048U), 0U);
}

TEST_F(Om2DumpSwitchTest, FailedUnloadAllocationOrCopy_ShouldAllowAnotherDisable) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager manager(kModelId);
  LoadModel(manager, MakeTask(), MakeModelInfo());
  const auto live = memory_->live;
  memory_->fail_alloc = true;
  DisableConfig(kAdumpFailed);
  memory_->fail_alloc = false;
  EXPECT_EQ(memory_->live, live);
  memory_->fail_copy = true;
  DisableConfig(kAdumpFailed);
  memory_->fail_copy = false;
  EXPECT_EQ(memory_->live, live);
  EXPECT_EQ(runtime_->submissions.size(), 1U);
  EXPECT_EQ(runtime_->unregister_calls, 0U);
  DisableConfig();
  DisableConfig();
  EXPECT_EQ(runtime_->events, (std::vector<std::string>{"register", "load", "unload", "unregister"}));
  EXPECT_EQ(CountLiveBySize(2048U), 0U);
}

TEST_F(Om2DumpSwitchTest, DestroyAfterReenable_ShouldUnloadAndUnregisterOnce) {
  EnableConfig(kOverflowOnConfig);
  void *handle = Om2DumpManagerCreate(kModelId);
  ASSERT_NE(handle, nullptr);
  LoadModel(*static_cast<ModelDumpManager *>(handle), MakeTask(), MakeModelInfo());
  DisableConfig();
  EnableConfig(kOverflowStepConfig);
  Om2DumpManagerDestroy(handle);

  EXPECT_EQ(runtime_->events, (std::vector<std::string>{"register", "load", "unload", "unregister", "register", "load",
                                                        "unload", "unregister"}));
  EXPECT_TRUE(memory_->live.empty());
}

TEST_F(Om2DumpSwitchTest, DestroyDisabledModel_ShouldRemoveModelWithoutRepeatingUnload) {
  EnableConfig(kOverflowOnConfig);
  {
    ModelDumpManager manager(kModelId);
    LoadModel(manager, MakeTask(), MakeModelInfo());
    DisableConfig();
  }
  EnableConfig(kOverflowOnConfig);
  EXPECT_EQ(runtime_->events, (std::vector<std::string>{"register", "load", "unload", "unregister"}));
  EXPECT_TRUE(memory_->live.empty());
}

TEST_F(Om2DumpSwitchTest, FailedFirstModel_ShouldNotSkipOthersOrRepeatSuccessfulOperations) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager first(41U);
  ModelDumpManager second(42U);
  LoadModel(first, MakeTask("op1"), MakeModelInfo(41U));
  LoadModel(second, MakeTask("op2"), MakeModelInfo(42U));
  runtime_->fail_submission = 3U;
  DisableConfig(kAdumpFailed);
  ASSERT_EQ(runtime_->submissions.size(), 4U);
  EXPECT_EQ(runtime_->registered_models.size(), 1U);
  EXPECT_EQ(CountLiveBySize(2048U), 1U);
  DisableConfig();
  ASSERT_EQ(runtime_->submissions.size(), 5U);
  EXPECT_EQ(DecodeTlv(4U).GetModel().GetModelId(), DecodeTlv(2U).GetModel().GetModelId());
  EXPECT_TRUE(runtime_->registered_models.empty());

  runtime_->fail_submission = 6U;
  EnableConfig(kOverflowOnConfig, kAdumpFailed);
  ASSERT_EQ(runtime_->submissions.size(), 7U);
  EnableConfig(kOverflowOnConfig);
  ASSERT_EQ(runtime_->submissions.size(), 8U);
  EXPECT_EQ(DecodeTlv(7U).GetModel().GetModelId(), DecodeTlv(5U).GetModel().GetModelId());
  EXPECT_EQ(runtime_->register_calls, 4U);
}

TEST_F(Om2DumpSwitchTest, MixedModels_ShouldOnlySwitchOverflow) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager first(41U);
  ModelDumpManager second(42U);
  LoadModel(first, MakeTask("op1"), MakeModelInfo(41U));
  EnableConfig(kDataDumpConfig);
  LoadModel(second, MakeTask("op2"), MakeModelInfo(42U));
  DisableConfig();
  EnableConfig(kOverflowOnConfig);
  ASSERT_EQ(runtime_->submissions.size(), 4U);
  EXPECT_EQ(DecodeTlv(1U).GetModel().GetModelId(), 42U);
  EXPECT_EQ(DecodeTlv(2U).GetModel().GetModelId(), 41U);
  EXPECT_EQ(DecodeTlv(3U).GetModel().GetModelId(), 41U);
  EXPECT_EQ(runtime_->register_calls, 2U);
}

TEST_F(Om2DumpSwitchTest, ReloadFailure_ShouldKeepUnloadedAndRetryOnNextEnable) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager manager(kModelId);
  LoadModel(manager, MakeTask(), MakeModelInfo());
  DisableConfig();
  runtime_->load_result = static_cast<rtError_t>(1);
  EnableConfig(kOverflowOnConfig, kAdumpFailed);
  EXPECT_EQ(runtime_->register_calls, 2U);
  EXPECT_EQ(runtime_->submissions.size(), 3U);
  EXPECT_EQ(runtime_->registered_models.size(), 1U);

  runtime_->load_result = RT_ERROR_NONE;
  EnableConfig(kOverflowOnConfig);
  EXPECT_EQ(runtime_->register_calls, 2U);
  EXPECT_EQ(runtime_->submissions.size(), 4U);
  EXPECT_EQ(runtime_->registered_models.count(MakeModelInfo().rt_model_handle), 1U);
}

TEST_F(Om2DumpSwitchTest, RegisterFailure_ShouldSkipSendAndRetryOnNextEnable) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager manager(kModelId);
  LoadModel(manager, MakeTask(), MakeModelInfo());
  DisableConfig();
  runtime_->debug_register_result = static_cast<rtError_t>(1);
  EnableConfig(kOverflowOnConfig, kAdumpFailed);
  EXPECT_EQ(runtime_->register_calls, 2U);
  EXPECT_EQ(runtime_->submissions.size(), 2U);
  EXPECT_TRUE(runtime_->registered_models.empty());

  runtime_->debug_register_result = RT_ERROR_NONE;
  EnableConfig(kOverflowOnConfig);
  EXPECT_EQ(runtime_->register_calls, 3U);
  EXPECT_EQ(runtime_->submissions.size(), 3U);
  EXPECT_EQ(runtime_->registered_models.count(MakeModelInfo().rt_model_handle), 1U);
}

TEST_F(Om2DumpSwitchTest, EnableBeforeLoad_ShouldOnlyStageLatestConfig) {
  EnableConfig(kOverflowOnConfig);
  EnableConfig(kOverflowStepConfig);
  EXPECT_FALSE(DumpConfig::Instance().IsOverflowDumpEnabled());
  EXPECT_TRUE(DumpConfig::Instance().GetDumpPath().empty());

  ModelDumpManager manager(kModelId);
  LoadModel(manager, MakeTask(), MakeModelInfo());
  ASSERT_EQ(runtime_->submissions.size(), 1U);
  const auto frame = DecodeTlv(0U);
  EXPECT_NE(frame.GetModel().GetDumpPath().find("/tmp/om2_switch_new/"), std::string::npos);
  EXPECT_EQ(frame.GetModel().GetDumpStep(), "0|1-3");
}

TEST_F(Om2DumpSwitchTest, InvalidConfigBeforeLoad_ShouldFailOnlyAtParse) {
  EnableConfig("{");
  EXPECT_NE(ModelDumpManager::ParseDumpConfig(), SUCCESS);
  EXPECT_FALSE(DumpConfig::Instance().IsOverflowDumpEnabled());
  EnableConfig(kOverflowOnConfig);
  ASSERT_EQ(ModelDumpManager::ParseDumpConfig(), SUCCESS);
  EXPECT_TRUE(DumpConfig::Instance().IsOverflowDumpEnabled());
}

TEST_F(Om2DumpSwitchTest, InvalidFieldTypeAfterDisable_ShouldKeepDumpDisabledAndAllowRetry) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager manager(kModelId);
  LoadModel(manager, MakeTask(), MakeModelInfo());
  DisableConfig();

  EnableConfig(R"({"dump":{"dump_path":"/tmp/om2_switch","dump_debug":true}})", kAdumpFailed);
  EXPECT_EQ(runtime_->register_calls, 1U);
  EXPECT_EQ(runtime_->submissions.size(), 2U);
  ASSERT_EQ(ModelDumpManager::ParseDumpConfig(), SUCCESS);
  EXPECT_FALSE(DumpConfig::Instance().IsOverflowDumpEnabled());

  EnableConfig(kOverflowOnConfig);
  EXPECT_EQ(runtime_->register_calls, 2U);
  ASSERT_EQ(runtime_->submissions.size(), 3U);
  EXPECT_EQ(DecodeTlv(2U).GetModel().GetFlag(), kAicpuLoadFlag);
}

TEST_F(Om2DumpSwitchTest, DisableBeforeLoad_ShouldClearStagedConfigAndExceptionBits) {
  EnableConfig(kOverflowOnConfig);
  DisableConfig();
  ASSERT_EQ(ModelDumpManager::ParseDumpConfig(), SUCCESS);
  EXPECT_FALSE(DumpConfig::Instance().IsOverflowDumpEnabled());

  ASSERT_EQ(DumpCallbackManager::EnableDumpCallback(AIC_ERR_NORM_DUMP_BIT, nullptr, 0), kAdumpSuccess);
  EXPECT_FALSE(DumpConfig::Instance().IsExceptionDumpEnabled());
  ASSERT_EQ(ModelDumpManager::ParseDumpConfig(), SUCCESS);
  EXPECT_TRUE(DumpConfig::Instance().IsExceptionDumpEnabled());
  DisableConfig();
  ASSERT_EQ(ModelDumpManager::ParseDumpConfig(), SUCCESS);
  EXPECT_FALSE(DumpConfig::Instance().IsExceptionDumpEnabled());
}

TEST_F(Om2DumpSwitchTest, SameConfigAfterDisable_ShouldReopenOnlyModelLoadedWithOverflow) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager first(kModelId);
  LoadModel(first, MakeTask(), MakeModelInfo());
  DisableConfig();

  ModelDumpManager second(kModelId + 1U);
  LoadModel(second, MakeTask(), MakeModelInfo(kModelId + 1U));
  ASSERT_EQ(runtime_->register_calls, 1U);
  ASSERT_EQ(runtime_->submissions.size(), 2U);
  EXPECT_EQ(DecodeTlv(1U).GetModel().GetFlag(), 0U);

  EnableConfig(kOverflowOnConfig);
  EXPECT_EQ(runtime_->register_calls, 2U);
  ASSERT_EQ(runtime_->submissions.size(), 3U);
  const auto reloaded = DecodeTlv(2U);
  EXPECT_EQ(reloaded.GetModel().GetFlag(), kAicpuLoadFlag);
  EXPECT_EQ(reloaded.GetModel().GetModelId(), kModelId);
  EXPECT_NE(FindTask(reloaded, "Node_OpDebug"), nullptr);
}

TEST_F(Om2DumpSwitchTest, LoadAfterReloadFailure_ShouldNotRetryExistingModel) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager first(kModelId);
  LoadModel(first, MakeTask(), MakeModelInfo());
  DisableConfig();
  runtime_->debug_register_result = static_cast<rtError_t>(1);
  EnableConfig(kOverflowStepConfig, kAdumpFailed);
  runtime_->debug_register_result = RT_ERROR_NONE;

  ModelDumpManager second(kModelId + 1U);
  LoadModel(second, MakeTask(), MakeModelInfo(kModelId + 1U));
  ASSERT_EQ(runtime_->submissions.size(), 3U);
  const auto loaded = DecodeTlv(2U);
  EXPECT_EQ(loaded.GetModel().GetModelId(), kModelId + 1U);
  EXPECT_EQ(loaded.GetModel().GetDumpStep(), "0|1-3");
  EnableConfig(kOverflowStepConfig);
  ASSERT_EQ(runtime_->submissions.size(), 4U);
  EXPECT_EQ(DecodeTlv(3U).GetModel().GetModelId(), kModelId);
}

TEST_F(Om2DumpSwitchTest, LoadWithoutOverflow_ShouldNotRegisterDetectionOnReload) {
  EnableConfig(kDataDumpConfig);
  ModelDumpManager manager(kModelId);
  LoadModel(manager, MakeTask(), MakeModelInfo());
  ASSERT_EQ(runtime_->submissions.size(), 1U);

  EnableConfig(kOverflowOnConfig);
  DisableConfig();
  EXPECT_EQ(runtime_->register_calls, 0U);
  EXPECT_EQ(runtime_->unregister_calls, 0U);
  EXPECT_EQ(runtime_->submissions.size(), 1U);
}

TEST_F(Om2DumpSwitchTest, InitialDispatchFailure_ShouldNotMakeModelReloadable) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager manager(kModelId);
  ASSERT_EQ(ModelDumpManager::ParseDumpConfig(), SUCCESS);
  ASSERT_EQ(manager.SetModelDumpInfo(MakeModelInfo()), SUCCESS);
  runtime_->load_result = static_cast<rtError_t>(1);
  ASSERT_NE(manager.DispatchDumpInfo(), SUCCESS);
  runtime_->load_result = RT_ERROR_NONE;
  EnableConfig(kOverflowOnConfig);
  EXPECT_EQ(runtime_->submissions.size(), 1U);
  EXPECT_EQ(runtime_->register_calls, 1U);
  manager.Clear();
  EXPECT_EQ(runtime_->unregister_calls, 1U);
}

TEST_F(Om2DumpSwitchTest, InvalidConfig_ShouldKeepPreviousConfigAndModelsUntouched) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager manager(kModelId);
  LoadModel(manager, MakeTask(), MakeModelInfo());
  const std::string previous_path = DumpConfig::Instance().GetDumpPath();
  const size_t submissions_before = runtime_->submissions.size();
  const uint32_t register_calls_before = runtime_->register_calls;

  for (const char *invalid_config : {"{", R"({"dump":{"dump_path":"/tmp/x","dump_debug":true}})"}) {
    const int32_t size = static_cast<int32_t>(std::strlen(invalid_config));
    EXPECT_EQ(DumpCallbackManager::EnableDumpCallback(0U, invalid_config, size), kAdumpFailed);
  }
  EXPECT_EQ(DumpConfig::Instance().GetDumpPath(), previous_path);
  EXPECT_EQ(runtime_->submissions.size(), submissions_before);
  EXPECT_EQ(runtime_->register_calls, register_calls_before);
  EXPECT_EQ(runtime_->unregister_calls, 0U);
  ASSERT_EQ(ModelDumpManager::ParseDumpConfig(), SUCCESS);
  EXPECT_TRUE(DumpConfig::Instance().IsOverflowDumpEnabled());
}

TEST_F(Om2DumpSwitchTest, NoNeedDumpConfig_ShouldKeepOldConfigAndNotTouchModels) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager manager(kModelId);
  LoadModel(manager, MakeTask(), MakeModelInfo());
  const std::string previous_path = DumpConfig::Instance().GetDumpPath();
  const size_t submissions_before = runtime_->submissions.size();

  const char *only_path_config = R"({"dump":{"dump_path":"/tmp/other"}})";
  EnableConfig(only_path_config);
  EXPECT_EQ(DumpConfig::Instance().GetDumpPath(), previous_path);
  EXPECT_EQ(runtime_->submissions.size(), submissions_before);
  EXPECT_EQ(runtime_->register_calls, 1U);
}

TEST_F(Om2DumpSwitchTest, AllOffConfig_ShouldUnloadModelAndClearStagedConfig) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager manager(kModelId);
  LoadModel(manager, MakeTask(), MakeModelInfo());
  const char *all_off =
      R"({"dump":{"dump_path":"/tmp/om2_switch","dump_level":"kernel","dump_list":[{"model_name":"m"}]}})";
  EnableConfig(all_off);

  EXPECT_EQ(runtime_->unregister_calls, 1U);
  EXPECT_EQ(runtime_->submissions.size(), 2U);
  EXPECT_FALSE(DumpConfig::Instance().IsOverflowDumpEnabled());
  EXPECT_TRUE(DumpConfig::Instance().GetDumpPath().empty());
  ASSERT_EQ(ModelDumpManager::ParseDumpConfig(), SUCCESS);
  EXPECT_FALSE(DumpConfig::Instance().IsOverflowDumpEnabled());

  EnableConfig(kOverflowOnConfig);
  EXPECT_EQ(runtime_->register_calls, 2U);
  EXPECT_EQ(runtime_->submissions.size(), 3U);
  EXPECT_EQ(runtime_->registered_models.count(MakeModelInfo().rt_model_handle), 1U);
}

TEST_F(Om2DumpSwitchTest, AllOffConfig_ShouldNotUnloadWhenAclDumpWasNeverSet) {
  const char *all_off =
      R"({"dump":{"dump_path":"/tmp/om2_switch","dump_level":"kernel","dump_list":[{"model_name":"m"}]}})";
  EnableConfig(all_off);
  EXPECT_EQ(runtime_->unregister_calls, 0U);
  EXPECT_TRUE(DumpConfig::Instance().GetDumpPath().empty());
}

TEST_F(Om2DumpSwitchTest, AllOffConfig_WithoutNeedDump_ShouldNoOpPerV1) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager manager(kModelId);
  LoadModel(manager, MakeTask(), MakeModelInfo());
  const std::string previous_path = DumpConfig::Instance().GetDumpPath();

  const char *plain_all_off = R"({"dump":{"dump_path":"/tmp/om2_switch","dump_level":"kernel"}})";
  EnableConfig(plain_all_off);
  EXPECT_EQ(DumpConfig::Instance().GetDumpPath(), previous_path);
  EXPECT_TRUE(DumpConfig::Instance().IsOverflowDumpEnabled());
  EXPECT_EQ(runtime_->unregister_calls, 0U);
  EXPECT_EQ(runtime_->submissions.size(), 1U);
  EXPECT_EQ(runtime_->registered_models.count(MakeModelInfo().rt_model_handle), 1U);
}

TEST_F(Om2DumpSwitchTest, MultipleModels_ShouldTraverseAllAndNotSwitchDeviceWhenCurrentDeviceValid) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager manager1(41U);
  ModelDumpManager manager2(42U);
  LoadModel(manager1, MakeTask("op1"), MakeModelInfo(41U, 3U));
  LoadModel(manager2, MakeTask("op2"), MakeModelInfo(42U, 4U));
  EXPECT_EQ(runtime_->register_calls, 2U);
  EXPECT_EQ(runtime_->submissions.size(), 2U);

  memory_->get_device_value = 0;
  DisableConfig();
  EXPECT_EQ(runtime_->unregister_calls, 2U);
  EXPECT_EQ(runtime_->submissions.size(), 4U);
  EXPECT_TRUE(memory_->set_devices.empty());
  EXPECT_TRUE(memory_->reset_devices.empty());

  EnableConfig(kOverflowStepConfig);
  EXPECT_EQ(runtime_->register_calls, 4U);
  EXPECT_EQ(runtime_->submissions.size(), 6U);
  EXPECT_TRUE(memory_->set_devices.empty());
  EXPECT_TRUE(memory_->reset_devices.empty());
}

TEST_F(Om2DumpSwitchTest, UnloadAll_ShouldCompensateDeviceWhenGetDeviceFails) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager manager(kModelId);
  LoadModel(manager, MakeTask(), MakeModelInfo());
  memory_->get_device_ret = ACL_ERROR_RT_INTERNAL_ERROR;
  DisableConfig();

  ASSERT_EQ(memory_->set_devices.size(), 1U);
  EXPECT_EQ(memory_->set_devices[0], static_cast<int32_t>(kDeviceId));
  ASSERT_EQ(memory_->reset_devices.size(), 1U);
  EXPECT_EQ(memory_->reset_devices[0], static_cast<int32_t>(kDeviceId));
  EXPECT_EQ(runtime_->unregister_calls, 1U);
  EXPECT_EQ(runtime_->submissions.size(), 2U);
}

TEST_F(Om2DumpSwitchTest, UnloadAll_ShouldReportSetDeviceFailure) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager manager(kModelId);
  LoadModel(manager, MakeTask(), MakeModelInfo());
  memory_->get_device_ret = ACL_ERROR_RT_INTERNAL_ERROR;
  memory_->set_device_ret = ACL_ERROR_RT_INTERNAL_ERROR;
  DisableConfig(kAdumpFailed);
  memory_->set_device_ret = ACL_SUCCESS;

  EXPECT_EQ(runtime_->unregister_calls, 0U);
  EXPECT_EQ(runtime_->submissions.size(), 1U);
  EXPECT_TRUE(memory_->reset_devices.empty());
}

TEST_F(Om2DumpSwitchTest, UnloadAll_ShouldReportResetDeviceFailure) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager manager(kModelId);
  LoadModel(manager, MakeTask(), MakeModelInfo());
  memory_->get_device_ret = ACL_ERROR_RT_INTERNAL_ERROR;
  memory_->reset_device_ret = ACL_ERROR_RT_INTERNAL_ERROR;
  DisableConfig(kAdumpFailed);
  memory_->reset_device_ret = ACL_SUCCESS;

  EXPECT_EQ(runtime_->unregister_calls, 1U);
  EXPECT_EQ(runtime_->submissions.size(), 2U);
  ASSERT_EQ(memory_->reset_devices.size(), 1U);
  EXPECT_EQ(memory_->reset_devices[0], static_cast<int32_t>(kDeviceId));
}

TEST_F(Om2DumpSwitchTest, ReloadAll_ShouldNotSwitchDevice) {
  EnableConfig(kOverflowOnConfig);
  ModelDumpManager manager(kModelId);
  LoadModel(manager, MakeTask(), MakeModelInfo());
  DisableConfig();
  memory_->get_device_ret = ACL_ERROR_RT_INTERNAL_ERROR;
  EnableConfig(kOverflowOnConfig);

  EXPECT_TRUE(memory_->set_devices.empty());
  EXPECT_TRUE(memory_->reset_devices.empty());
  EXPECT_EQ(runtime_->submissions.size(), 3U);
}

TEST_F(Om2DumpSwitchTest, Clear_ShouldReleaseDataDumpMemoryWithoutSubmittingUnload) {
  EnableConfig(kDataDumpConfig);
  ModelDumpManager manager(kModelId);
  LoadModel(manager, MakeTask(), MakeModelInfo());
  ASSERT_EQ(runtime_->submissions.size(), 1U);
  ASSERT_EQ(runtime_->register_calls, 0U);

  manager.Clear();
  EXPECT_EQ(runtime_->submissions.size(), 1U);
  EXPECT_EQ(runtime_->unregister_calls, 0U);
  EXPECT_TRUE(memory_->live.empty());
}

TEST_F(Om2DumpSwitchTest, DataDumpReload_ShouldNotTouchLoadedModels) {
  EnableConfig(kDataDumpConfig);
  ModelDumpManager manager(kModelId);
  LoadModel(manager, MakeTask(), MakeModelInfo());
  ASSERT_EQ(runtime_->submissions.size(), 1U);

  const char *new_data_config =
      R"({"dump":{"dump_path":"/tmp/om2_data_new","dump_mode":"all","dump_level":"op",
                "dump_list":[{"model_name":"test_model"}]}})";
  EnableConfig(new_data_config);
  EXPECT_EQ(runtime_->submissions.size(), 1U);
  EXPECT_EQ(runtime_->register_calls, 0U);
}

}  // namespace
}  // namespace dump
}  // namespace ge
