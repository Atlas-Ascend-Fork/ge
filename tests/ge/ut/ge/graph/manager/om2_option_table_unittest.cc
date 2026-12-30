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
#include <sys/utsname.h>
#include "mockcpp/mockcpp.hpp"
#include "common/dump/dump_manager.h"
#include "common/helper/om2/om2_utils.h"
#include "common/model/ge_root_model.h"
#include "common/util/error_manager/error_manager.h"
#include "framework/common/helper/om2_package_helper.h"
#include "graph/ge_local_context.h"
#include "graph/manager/graph_manager.h"
#include "graph/utils/graph_utils_ex.h"
#include "proto/task.pb.h"
#include "../load/om2_package_test_utils.h"

namespace ge {
namespace {
using Options = std::map<std::string, std::string>;
constexpr const char *kCommunicationSwitches[] = {"ge.exec.hccl_tailing_optimize", "ge.exec.hcclFlag",
                                                  "ge.exec.isUseHcom", "ge.hcomParallel", "ge.hcomMultiMode"};
constexpr const char *kCommunicationValues[] = {
    "ge.exec.hcclExecuteTimeOut", "ge.exec.hcomGrouplist", "ge.exec.rankId",        "ge.exec.rankMap",
    "ge.exec.rankTable",          "ge.exec.rankTableAddr", "ge.exec.rankTableFile", "ge.exec.rankTableLen",
    "ge.fusionTensorSize",        "HCCL_algorithm"};

Status UsePreparedOm2Root(GraphManager *, const GraphNodePtr &node, const std::vector<GeTensor> &, GeRootModelPtr &root,
                          uint64_t) {
  root = node->GetGeRootModel();
  return SUCCESS;
}

class Om2OptionTableUT : public testing::Test {
 protected:
  void SetUp() override {
    auto &context = GetThreadLocalContext();
    graph_options_ = context.GetAllGraphOptions();
    session_options_ = context.GetAllSessionOptions();
    global_options_ = context.GetAllGlobalOptions();
    oo_ = context.GetOo();
    context.GetOo() = OptimizationOption();
    context.SetGraphOption({});
    context.SetSessionOption({});
    context.SetGlobalOption({});
    for (const char *key : {"GE_USE_STATIC_MEMORY", "NPU_COLLECT_PATH", "NPU_COLLECT_PATH_EXE", "PROFILING_MODE",
                            "PROFILING_OPTIONS", "ENABLE_DYNAMIC_SHAPE_MULTI_STREAM"}) {
      env_.push_back(std::make_unique<om2_test::ScopedEnvVar>(key, ""));
    }
    auto &dump = DumpManager::GetInstance();
    acl_dump_ = dump.if_acl_dump_set_;
    exception_dump_ = dump.l1_exception_dump_flag_;
    dump.if_acl_dump_set_ = false;
    dump.l1_exception_dump_flag_ = false;
    root_ = std::make_shared<GeRootModel>();
    auto graph = std::make_shared<ComputeGraph>("om2_option_table");
    graph->SetGraphUnknownFlag(true);
    root_->SetRootGraph(graph);
    auto model = std::make_shared<GeModel>();
    model->SetGraph(graph);
    root_->SetSubgraphInstanceNameToModel(graph->GetName(), model);
    MOCKER_CPP(&GraphManager::PreRun).stubs().will(invoke(UsePreparedOm2Root));
    MOCKER_CPP(&GraphManager::ConstructInputTensors).stubs().will(returnValue(SUCCESS));
    MOCKER(Om2PackageHelper::EnsureGertModelData).stubs().will(returnValue(SUCCESS));
  }
  void TearDown() override {
    GlobalMockObject::verify();
    GlobalMockObject::reset();
    auto &context = GetThreadLocalContext();
    context.GetOo() = oo_;
    context.SetGraphOption(graph_options_);
    context.SetSessionOption(session_options_);
    context.SetGlobalOption(global_options_);
    DumpManager::GetInstance().if_acl_dump_set_ = acl_dump_;
    DumpManager::GetInstance().l1_exception_dump_flag_ = exception_dump_;
  }
  Status Compile(Options options) {
    options.emplace("ge.modelFormat", "7");
    auto node = std::make_shared<GraphNode>(84U);
    node->SetGraph(std::make_shared<Graph>(GraphUtilsEx::CreateGraphFromComputeGraph(root_->GetRootGraph())));
    node->SetGeRootModel(root_);
    node->SetOptions(options);
    const auto status = manager_.CompileComputeGraph(node, 1U, {});
    EXPECT_FALSE(node->GetRunFlag());
    EXPECT_FALSE(node->GetBuildFlag());
    return status;
  }
  void Allowed(const Options &options = {}) {
    EXPECT_EQ(Compile(options), SUCCESS);
  }
  void Rejected(const Options &options, const char *key) {
    (void)ErrorManager::GetInstance().GetErrorMessage();
    EXPECT_EQ(Compile(options), 145000U);
    const auto error = ErrorManager::GetInstance().GetErrorMessage();
    EXPECT_NE(error.find("E10001"), std::string::npos) << error;
    EXPECT_NE(error.find(key), std::string::npos) << error;
  }
  GeModelPtr AddStaticSubmodel(const int task_count) {
    auto model = std::make_shared<GeModel>();
    model->SetGraph(std::make_shared<ComputeGraph>("static_part"));
    auto tasks = std::make_shared<domi::ModelTaskDef>();
    for (int i = 0; i < task_count; ++i) {
      (void)tasks->add_task();
    }
    model->SetModelTaskDef(tasks);
    root_->RemoveInstanceSubgraphModel("static_part");
    root_->SetSubgraphInstanceNameToModel("static_part", model);
    return model;
  }
  GraphManager manager_;
  GeRootModelPtr root_;
  Options graph_options_, session_options_, global_options_;
  OptimizationOption oo_;
  std::vector<std::unique_ptr<om2_test::ScopedEnvVar>> env_;
  bool acl_dump_ = false;
  bool exception_dump_ = false;
};

TEST_F(Om2OptionTableUT, ExplicitSwitchesRequireOneAndThresholdsRequirePositiveValues) {
  for (const char *key : {"ge.exec.disableReuseMemory", "ge.featureBaseRefreshable", "ge.inputBatchCpy",
                          "ge.exec.overflow", "ge.exec.enableDump", "ge.exec.enableDumpDebug"}) {
    SCOPED_TRACE(key);
    Allowed({{key, ""}});
    Allowed({{key, "0"}});
    Rejected({{key, "1"}}, key);
  }
  for (const char *key : {"ge.exec.input_fusion_size", "event_sync_timeout", "stream_sync_timeout"}) {
    SCOPED_TRACE(key);
    for (const char *value : {"", "0", "-1"}) {
      Allowed({{key, value}});
    }
    Rejected({{key, "1"}}, key);
  }
  Rejected({{"ge.exec.input_fusion_size", "9223372036854775808"}}, "ge.exec.input_fusion_size");
}

TEST_F(Om2OptionTableUT, HostFrozenInputsWeightsAndInstancesKeepTheirDefaultBoundaries) {
  Allowed({{"ge.exec.placement", "DEVICE"}, {"ge.exec.frozenInputIndexes", ""}});
  Rejected({{"ge.exec.placement", "HOST"}}, "ge.exec.placement");
  Rejected({{"ge.exec.frozenInputIndexes", "0"}}, "ge.exec.frozenInputIndexes");
  Allowed({{"ge.externalWeight", "0"}, {"ge.externalWeightDir", "/weights"}});
  for (const char *value : {"1", "2"}) {
    Rejected({{"ge.externalWeight", value}}, "ge.externalWeight");
  }
  for (const char *value : {"", "0", "1"}) {
    Allowed({{"ge.graphMaxParallelModelNum", value}});
  }
  Rejected({{"ge.graphMaxParallelModelNum", "2"}}, "ge.graphMaxParallelModelNum");
}

TEST_F(Om2OptionTableUT, IterationsOnlyRejectActualIteratingRoots) {
  Allowed({{"iterations_per_loop", "2"}});
  root_->GetRootGraph()->SetNeedIteration(true);
  Allowed({{"iterations_per_loop", "0"}});
  Allowed({{"iterations_per_loop", "1"}});
  Rejected({{"iterations_per_loop", "2"}}, "iterations_per_loop");
}

TEST_F(Om2OptionTableUT, CacheAndLazyOutputCopyRequireBothEffectiveKeys) {
  Allowed({{"ge.graph_key", "key"}});
  Allowed({{"ge.graph_compiler_cache_dir", "cache"}});
  Allowed({{"ge.graph_key", ""}, {"ge.graph_compiler_cache_dir", "cache"}});
  Rejected({{"ge.graph_key", "key"}, {"ge.graph_compiler_cache_dir", "cache"}}, "ge.graph_key");
  Allowed({{"ge.exec.enableCopyOutputAddr", "1"}});
  Allowed({{"ge.exec.dynamicGraphExecuteMode", "lazy_recompile"}});
  Allowed({{"ge.exec.dynamicGraphExecuteMode", "lazy_recompile"}, {"ge.exec.enableCopyOutputAddr", "0"}});
  Rejected({{"ge.exec.dynamicGraphExecuteMode", "lazy_recompile"}, {"ge.exec.enableCopyOutputAddr", "1"}},
           "ge.exec.enableCopyOutputAddr");
}

TEST_F(Om2OptionTableUT, FixedStaticAddressesRequireTasksWhileZeroCopyReuseRemainsSupported) {
  Allowed({{"ge.exec.static_model_addr_fixed", "0"}, {"ge.exec.reuseZeroCopyMemory", "1"}});
  AddStaticSubmodel(1);
  Allowed({{"ge.exec.static_model_addr_fixed", "0"}});
  AddStaticSubmodel(2);
  Allowed({{"ge.exec.static_model_addr_fixed", ""}, {"ge.exec.reuseZeroCopyMemory", "0"}});
  Rejected({{"ge.exec.static_model_addr_fixed", "0"}}, "ge.exec.static_model_addr_fixed");
  for (const char *value : {"0", "1"}) {
    Allowed({{"ge.exec.reuseZeroCopyMemory", value}});
  }
  auto submodel = AddStaticSubmodel(2);
  submodel->GetGraph()->SetGraphUnknownFlag(true);
  Allowed({{"ge.exec.static_model_addr_fixed", "0"}, {"ge.exec.reuseZeroCopyMemory", "1"}});
}

TEST_F(Om2OptionTableUT, ExtendedMemoryOnlyRejectsThreeOrFourRegardlessOfStaticTasks) {
  for (const bool with_static : {false, true}) {
    SCOPED_TRACE(with_static);
    if (with_static) {
      AddStaticSubmodel(2);
    }
    for (const char *value : {"0", "1", "2"}) {
      Allowed({{"ge.exec.staticMemoryPolicy", value}});
      om2_test::ScopedEnvVar memory("GE_USE_STATIC_MEMORY", value);
      Allowed();
    }
    for (const char *value : {"3", "4"}) {
      Rejected({{"ge.exec.staticMemoryPolicy", value}}, "ge.exec.staticMemoryPolicy");
      om2_test::ScopedEnvVar memory("GE_USE_STATIC_MEMORY", value);
      Rejected({{"ge.exec.staticMemoryPolicy", "0"}}, "GE_USE_STATIC_MEMORY");
    }
  }
}

TEST_F(Om2OptionTableUT, DumpAuxiliaryKeysAloneDoNotEnableCollection) {
  for (const char *key : {"ge.exec.dumpData", "ge.exec.dumpDebugMode", "ge.exec.dumpLayer", "ge.exec.dumpMode",
                          "ge.exec.dumpPath", "ge.exec.dumpStep"}) {
    SCOPED_TRACE(key);
    Allowed({{key, "all"}});
    Rejected({{key, "all"}, {"ge.exec.enableDump", "1"}}, "ge.exec.enableDump");
  }
  DumpManager::GetInstance().if_acl_dump_set_ = true;
  Rejected({}, "ge.exec.enableDump");
}

TEST_F(Om2OptionTableUT, ExceptionDumpRequiresAnEnabledValueOrManagerState) {
  Allowed({{"ge.exec.enable_exception_dump", "0"}});
  for (const char *value : {"1", "2"}) {
    Rejected({{"ge.exec.enable_exception_dump", value}}, "ge.exec.enable_exception_dump");
  }
  DumpManager::GetInstance().l1_exception_dump_flag_ = true;
  Rejected({}, "ge.exec.enable_exception_dump");
}

TEST_F(Om2OptionTableUT, EffectiveCollectionEnvironmentRespectsUnsetVersusEmpty) {
  om2_test::ScopedEnvVar secondary("NPU_COLLECT_PATH_EXE", "/collect");
  Allowed();
  (void)unsetenv("NPU_COLLECT_PATH");
  Rejected({}, "NPU_COLLECT_PATH_EXE");
  om2_test::ScopedEnvVar primary("NPU_COLLECT_PATH", "/collect");
  Rejected({}, "NPU_COLLECT_PATH");
}

TEST_F(Om2OptionTableUT, ProfilingNeedsActualGeOrEnvironmentActivation) {
  Allowed({{"ge.exec.profilingOptions", "{}"}});
  Allowed({{"ge.exec.profilingMode", "1"}});
  Rejected({{"ge.exec.profilingMode", "1"}, {"ge.exec.profilingOptions", "{}"}}, "ge.exec.profilingMode");
  om2_test::ScopedEnvVar options("PROFILING_OPTIONS", "{}");
  Allowed();
  om2_test::ScopedEnvVar mode("PROFILING_MODE", "true");
  Rejected({}, "PROFILING_MODE");
}

TEST_F(Om2OptionTableUT, ParallelModeAcceptsOnlyEmptyZeroOneOrTwo) {
  for (const char *mode : {"", "0", "1", "2"}) {
    Allowed({{"ge.experiment.dynamicGraphParallelMode", mode}});
  }
  for (const char *mode : {"3", "01", "bad", " 1"}) {
    Rejected({{"ge.experiment.dynamicGraphParallelMode", mode}}, "ge.experiment.dynamicGraphParallelMode");
  }
}

TEST_F(Om2OptionTableUT, EffectiveContextUsesGraphThenSessionThenGlobal) {
  GetThreadLocalContext().SetGlobalOption({{"ge.exec.disableReuseMemory", "1"}});
  Rejected({}, "ge.exec.disableReuseMemory");
  Allowed({{"ge.exec.disableReuseMemory", ""}});
  GetThreadLocalContext().SetSessionOption({{"ge.exec.disableReuseMemory", "0"}});
  Allowed();
  Rejected({{"ge.exec.disableReuseMemory", "1"}}, "ge.exec.disableReuseMemory");
}

TEST_F(Om2OptionTableUT, StaticRootsAndOfflineFormatSkipAllDynamicChecks) {
  root_->GetRootGraph()->SetGraphUnknownFlag(false);
  Allowed(
      {{"ge.exec.placement", "HOST"}, {"ge.externalWeight", "2"}, {"ge.experiment.dynamicGraphParallelMode", "bad"}});
  root_->GetRootGraph()->SetGraphUnknownFlag(true);
  Allowed({{"ge.modelFormat", "0"}, {"ge.exec.placement", "HOST"}});
}

TEST_F(Om2OptionTableUT, CommunicationSwitchOptionsRemainAllowed) {
  for (const char *key : kCommunicationSwitches) {
    SCOPED_TRACE(key);
    for (const char *value : {"", "0", "1", "false", "value"}) {
      Allowed({{key, value}});
    }
  }
}

TEST_F(Om2OptionTableUT, CommunicationValueOptionsRemainAllowed) {
  for (const char *key : kCommunicationValues) {
    SCOPED_TRACE(key);
    for (const char *value : {"", "0", "1", "false", "value"}) {
      Allowed({{key, value}});
    }
  }
}

TEST_F(Om2OptionTableUT, DynamicStreamEnvironmentOnlyRejectsOne) {
  om2_test::ScopedEnvVar disabled("ENABLE_DYNAMIC_SHAPE_MULTI_STREAM", "0");
  Allowed();
  om2_test::ScopedEnvVar enabled("ENABLE_DYNAMIC_SHAPE_MULTI_STREAM", "1");
  Rejected({}, "ENABLE_DYNAMIC_SHAPE_MULTI_STREAM");
}

TEST_F(Om2OptionTableUT, StreamStrategiesAndExplicitParallelHybridFlagsKeepDefaults) {
  for (const char *value : {"", "default"}) {
    Allowed({{"ge.autoMultistreamParallelMode", value}});
  }
  for (const char *value : {"0", "cv", "LoadBalance:1", "MainStream:64", "WeightedLoadBalance:2"}) {
    Rejected({{"ge.autoMultistreamParallelMode", value}}, "ge.autoMultistreamParallelMode");
  }
  for (const char *key : {"ac_parallel_enable", "ge.compileHybridMode"}) {
    SCOPED_TRACE(key);
    Allowed({{key, ""}});
    Allowed({{key, "0"}});
    Rejected({{key, "1"}}, key);
  }
}

TEST_F(Om2OptionTableUT, HostTargetOnlyAllowsEmptyLinuxAndTheNativeArchitecture) {
  struct utsname host;
  ASSERT_EQ(uname(&host), 0);
  const auto native = Om2Utils::NormalizeCpuArch(host.machine);
  const std::string foreign = native == "aarch64" ? "x86_64" : "aarch64";
  Allowed({{"ge.host_env_os", ""}, {"ge.host_env_cpu", ""}});
  Allowed({{"ge.host_env_os", "linux"}, {"ge.host_env_cpu", native}});
  if (native == "aarch64") {
    Allowed({{"ge.host_env_cpu", "arm64"}});
    Allowed({{"ge.host_env_cpu", "aarch64"}});
  }
  Rejected({{"ge.host_env_os", "windows"}}, "ge.host_env_os");
  Rejected({{"ge.host_env_cpu", foreign}}, "ge.host_env_cpu");
}

TEST_F(Om2OptionTableUT, StaticRootsAllowCommunicationStreamHybridAndHostOptions) {
  root_->GetRootGraph()->SetGraphUnknownFlag(false);
  om2_test::ScopedEnvVar enabled("ENABLE_DYNAMIC_SHAPE_MULTI_STREAM", "1");
  Allowed();
  for (const char *key : kCommunicationSwitches) {
    SCOPED_TRACE(key);
    Allowed({{key, "1"}});
  }
  for (const char *key : kCommunicationValues) {
    SCOPED_TRACE(key);
    Allowed({{key, "1"}});
  }
  for (const char *key : {"ge.autoMultistreamParallelMode", "ac_parallel_enable", "ge.compileHybridMode",
                          "ge.host_env_os", "ge.host_env_cpu"}) {
    SCOPED_TRACE(key);
    Allowed({{key, "1"}});
  }
}

}  // namespace
}  // namespace ge
