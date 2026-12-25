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
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "common/env_path.h"
#include "common/model/ge_model.h"
#include "common/opskernel/ops_kernel_info_types.h"
#include "common/preload/model/nano_davinci_model.h"
#include "common/preload/model/pre_model_types.h"
#include "file_utils.h"
#include "framework/common/framework_types_internal.h"
#include "ge_graph_dsl/graph_dsl.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/utils/graph_utils.h"

namespace ge {
namespace {
const char_t *const kSwitchKernelName = "switch_by_index.o";

class ScopedEnvVar {
 public:
  ScopedEnvVar(const char *name, const std::string &value) : name_(name) {
    const char *old = std::getenv(name);
    has_old_ = (old != nullptr);
    old_value_ = has_old_ ? std::string(old) : std::string();
    (void)setenv(name, value.c_str(), 1);
  }
  ~ScopedEnvVar() {
    if (has_old_) {
      (void)setenv(name_, old_value_.c_str(), 1);
    } else {
      (void)unsetenv(name_);
    }
  }

 private:
  const char *name_;
  std::string old_value_;
  bool has_old_ = false;
};

void WriteKernelBin(const std::string &path, const size_t size) {
  std::ofstream ofs(path, std::ios::out | std::ios::binary);
  ASSERT_TRUE(ofs.is_open());
  const std::string content(size, 'k');
  ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
  ofs.close();
}

// 内核仓库 PreBuild 会按 ELF 解析内核，成功路径需要使用真实内核文件
bool CopyRealSwitchKernel(const std::string &dst_path) {
  const auto src_path = EnvPath().GetAscendInstallPath() + "/fwkacllib/lib64/switch_by_index.o";
  std::ifstream ifs(src_path, std::ios::binary | std::ios::in);
  if (!ifs.is_open()) {
    return false;
  }
  const std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
  std::ofstream ofs(dst_path, std::ios::out | std::ios::binary | std::ios::trunc);
  if (!ofs.is_open()) {
    return false;
  }
  ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
  ofs.close();
  return !content.empty();
}
}  // namespace

class NanoDavinciModelUnittest : public testing::Test {
 protected:
  void SetUp() override {
    const ::testing::TestInfo *test_info = ::testing::UnitTest::GetInstance()->current_test_info();
    test_case_name = test_info->test_case_name();
    test_work_dir = EnvPath().GetOrCreateCaseTmpPath(test_case_name);
    ascend_home = PathUtils::Join({test_work_dir, "ascend"});
    kernel_bin_path = PathUtils::Join({ascend_home, "fwkacllib", "lib64", kSwitchKernelName});
    ASSERT_EQ(CreateDirectory(PathUtils::Join({ascend_home, "fwkacllib", "lib64"})), 0);
  }
  void TearDown() override {
    EnvPath().RemoveRfCaseTmpPath(test_case_name);
  }

  // 构造含 LabelSet 与 LabelSwitchByIndex 节点的图及与之匹配的任务列表，使 InitNodes 走到内核加载
  static GeModelPtr BuildSwitchModel(ComputeGraphPtr &graph) {
    DEF_GRAPH(g1) {
      CHAIN(NODE("label_set_0", "LabelSet"));
      CHAIN(NODE("switch_by_index", "LabelSwitchByIndex"));
    };
    graph = ToComputeGraph(g1);
    const auto &label_set_desc = graph->FindNode("label_set_0")->GetOpDesc();
    const auto &switch_desc = graph->FindNode("switch_by_index")->GetOpDesc();
    label_set_desc->SetId(0);
    switch_desc->SetId(1);
    EXPECT_TRUE(AttrUtils::SetInt(label_set_desc, ATTR_NAME_LABEL_SWITCH_INDEX, 0));
    EXPECT_TRUE(AttrUtils::SetListInt(switch_desc, ATTR_NAME_LABEL_SWITCH_LIST, std::vector<int64_t>{0}));

    const auto ge_model = MakeShared<GeModel>();
    ge_model->SetGraph(graph);
    const auto model_def = MakeShared<domi::ModelTaskDef>();
    ge_model->SetModelTaskDef(model_def);
    domi::TaskDef *label_set_task = model_def->add_task();
    label_set_task->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_LABEL_SET));
    label_set_task->mutable_label_set()->set_op_index(static_cast<uint32_t>(label_set_desc->GetId()));
    domi::TaskDef *switch_task = model_def->add_task();
    switch_task->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_STREAM_LABEL_SWITCH_BY_INDEX));
    switch_task->mutable_label_switch_by_index()->set_op_index(static_cast<uint32_t>(switch_desc->GetId()));
    return ge_model;
  }

  Status InitNodesWithTempAscendHome(const GeModelPtr &ge_model, const ComputeGraphPtr &graph) {
    ScopedEnvVar ascend_home_guard("ASCEND_HOME_PATH", ascend_home);
    NanoDavinciModel nano_model;
    nano_model.Assign(ge_model);
    return nano_model.InitNodes(graph);
  }

  std::string test_case_name;
  std::string test_work_dir;
  std::string ascend_home;
  std::string kernel_bin_path;
};

TEST_F(NanoDavinciModelUnittest, InitNodesSuccessWhenKernelBinIsRegularFile) {
  ComputeGraphPtr graph;
  const auto ge_model = BuildSwitchModel(graph);
  if (!CopyRealSwitchKernel(kernel_bin_path)) {
    GTEST_SKIP() << "switch_by_index.o is not readable under the Ascend install path";
  }
  EXPECT_EQ(InitNodesWithTempAscendHome(ge_model, graph), SUCCESS);
}

TEST_F(NanoDavinciModelUnittest, InitNodesFailWhenKernelBinIsEmpty) {
  ComputeGraphPtr graph;
  const auto ge_model = BuildSwitchModel(graph);
  WriteKernelBin(kernel_bin_path, 0U);
  EXPECT_NE(InitNodesWithTempAscendHome(ge_model, graph), SUCCESS);
}

TEST_F(NanoDavinciModelUnittest, InitNodesFailWhenKernelBinIsDirectory) {
  ComputeGraphPtr graph;
  const auto ge_model = BuildSwitchModel(graph);
  ASSERT_EQ(CreateDirectory(kernel_bin_path), 0);
  EXPECT_NE(InitNodesWithTempAscendHome(ge_model, graph), SUCCESS);
}
}  // namespace ge
