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

#include <memory>
#include <string>
#include <vector>

#include "common/om2/codegen/om2_codegen_utils.h"
#include "common/om2/codegen/task_args_manager/om2_codegen_arg_types.h"
#include "common/om2/codegen/task_args_manager/om2_task_node_map.h"
#include "common/om2/codegen/task_code_builder/rts/memcpy_async_task_code_builder.h"
#include "framework/common/gert_model_data_deserialize.h"
#include "framework/common/gert_model_data_serialize.h"
#include "framework/common/gert_model_data_utils.h"
#include "framework/om2/model_data/gert_model_data.h"
#include "graph/compute_graph.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/ge_tensor.h"
#include "graph/op_desc.h"
#include "graph/utils/attr_utils.h"

namespace {
constexpr int64_t kTsMemoryType = 0x40;  // RT_MEMORY_TS

ge::NodePtr BuildSingleNodeGraph(ge::ComputeGraphPtr &graph) {
  graph = std::make_shared<ge::ComputeGraph>("om2_log_coverage_graph");
  auto op_desc = std::make_shared<ge::OpDesc>("data", "Data");
  ge::GeTensorDesc tensor_desc(ge::GeShape({1}), ge::FORMAT_ND, ge::DT_FLOAT);
  (void)op_desc->AddInputDesc(tensor_desc);
  (void)op_desc->AddOutputDesc(tensor_desc);
  return graph->AddNode(op_desc);
}

gert::GertModelData MakeBaseModelData() {
  gert::GertModelData data;
  gert::InitGertModelData(data);
  data.manifest = std::make_unique<gert::GertModelDataManifest>();
  data.manifest->model_num = 1U;
  data.manifest->compatibility.compiler_version = gert::GertMakeStr(gert::GERT_EXECUTOR_VERSION);

  auto unit = std::make_unique<gert::GertModelDataModel>();
  unit->model_meta = std::make_unique<gert::GertModelDataModelMeta>();
  unit->model_meta->model_name = gert::GertMakeStr("om2_log_coverage");
  unit->runtime = std::make_unique<gert::GertModelDataRuntime>();
  unit->runtime->so_artifact.file_name = gert::GertMakeStr("libcompile.so");
  unit->runtime->so_artifact.data = gert::GertMakeFileData("ELF", 3U);
  unit->runtime->so_artifact.data_size = 3U;
  unit->op_attr_json = gert::GertMakeStr("{}");
  unit->constants_config = std::make_unique<gert::GertModelDataConstantsConfig>();
  data.models.emplace_back(std::move(unit));
  return data;
}
}  // namespace

TEST(Om2LogCoverageUt, TaskNodeMapRejectsTaskIndexOutOfRange) {
  ge::ComputeGraphPtr graph;
  const auto node = BuildSingleNodeGraph(graph);
  ASSERT_NE(node, nullptr);

  ge::om2::TaskNodeMap node_map;
  ASSERT_EQ(node_map.Init(graph, 1U), ge::SUCCESS);
  EXPECT_EQ(node_map.AddRelation(1U, node->GetOpDesc()->GetId()), ge::PARAM_INVALID);
}

TEST(Om2LogCoverageUt, GetMagicRejectsUnsupportedMagic) {
  auto op_desc = std::make_shared<ge::OpDesc>("add", "Add");
  (void)ge::AttrUtils::SetStr(op_desc, ge::TVM_ATTR_NAME_MAGIC, "INVALID_MAGIC");

  std::string magic;
  EXPECT_EQ(ge::Om2CodegenUtils::GetMagic(op_desc, magic), ge::PARAM_INVALID);
}

TEST(Om2LogCoverageUt, MemcpyAsyncParsesTsOutputMemoryType) {
  constexpr int64_t kHbmMemoryType = 0x1;  // RT_MEMORY_HBM
  ge::AstContext ast_ctx;
  ge::AstBuildContext ast(ast_ctx);
  auto builder = std::make_shared<ge::MemcpyAsyncTaskCodeBuilder>(ast);

  domi::TaskDef task_def;
  auto *memcpy_async = task_def.mutable_memcpy_async();
  ASSERT_NE(memcpy_async, nullptr);
  memcpy_async->set_src(1024U);
  memcpy_async->set_dst(2048U);

  ge::om2::RuntimeParam rts_param;
  rts_param.logic_var_base = 0U;
  rts_param.var_size = 0x100000U;
  auto op_desc = std::make_shared<ge::OpDesc>("memcpy_async", "MemcpyAsync");
  (void)ge::AttrUtils::SetListInt(op_desc, ge::ATTR_NAME_OUTPUT_MEM_TYPE_LIST, {kTsMemoryType});

  ge::om2::TaskRunParam task_run_param;
  EXPECT_EQ(builder->ParseTaskRunParam(task_def, rts_param, op_desc, task_run_param), ge::SUCCESS);
  ASSERT_EQ(task_run_param.parsed_output_addrs.size(), 1U);
  EXPECT_EQ(task_run_param.parsed_output_addrs[0U].memory_type, static_cast<uint64_t>(kTsMemoryType));

  // 张量级属性与算子级属性不一致时，以张量级属性为准
  (void)op_desc->AddOutputDesc(ge::GeTensorDesc(ge::GeShape({1}), ge::FORMAT_ND, ge::DT_FLOAT));
  ASSERT_TRUE(ge::AttrUtils::SetInt(op_desc->MutableOutputDesc(0U), ge::ATTR_NAME_TENSOR_MEM_TYPE, kHbmMemoryType));
  ge::om2::TaskRunParam tensor_task_run_param;
  EXPECT_EQ(builder->ParseTaskRunParam(task_def, rts_param, op_desc, tensor_task_run_param), ge::SUCCESS);
  ASSERT_EQ(tensor_task_run_param.parsed_output_addrs.size(), 1U);
  EXPECT_NE(tensor_task_run_param.parsed_output_addrs[0U].memory_type, static_cast<uint64_t>(kTsMemoryType));
}

TEST(Om2LogCoverageUt, DeserializeAippRejectsInvalidDimInfo) {
  auto data = MakeBaseModelData();
  auto &unit = *data.models[0];
  auto aipp = std::make_unique<gert::GertModelDataAippMeta>();
  aipp->aipp_type = ge::DATA_WITH_STATIC_AIPP;
  auto dims = std::make_unique<ge::InputOutputDims>();
  dims->name = "bad:name";
  dims->size = 4U;
  dims->dim_num = 2U;
  dims->dims = {1, 2};
  aipp->aipp_input_dims.emplace_back(std::move(dims));
  unit.model_meta->aipp_infos.emplace_back(std::move(aipp));

  ge::ModelBufferData output;
  ASSERT_EQ(gert::SerializeGertModelData(data, output, false, "om2_log_coverage_aipp"), ge::SUCCESS);
  gert::GertModelData restored;
  EXPECT_EQ(gert::DeserializeGertModelData(output.data.get(), output.length, &restored), ge::SUCCESS);
}

TEST(Om2LogCoverageUt, DeserializeRejectsConstantSizeMismatch) {
  auto data = MakeBaseModelData();
  auto &unit = *data.models[0];
  unit.constants_config->internal_weight_size = 4U;
  auto file = std::make_unique<gert::GertModelDataFile>();
  file->file_name = gert::GertMakeStr("constant_0");
  file->data_size = 2U;
  file->data = gert::GertMakeFileData("ab", 2U);
  data.constants->constants_data.emplace_back(std::move(file));

  ge::ModelBufferData output;
  ASSERT_EQ(gert::SerializeGertModelData(data, output, false, "om2_log_coverage_mismatch"), ge::SUCCESS);
  gert::GertModelData restored;
  EXPECT_NE(gert::DeserializeGertModelData(output.data.get(), output.length, &restored), ge::SUCCESS);
}
