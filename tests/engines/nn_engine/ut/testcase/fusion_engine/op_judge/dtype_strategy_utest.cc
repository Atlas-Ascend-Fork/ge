/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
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

#include "graph/compute_graph.h"
#include "graph/node.h"
#include "graph/op_desc.h"
#include "ops_store/op_kernel_info.h"
#include "common/util/op_info_util.h"
#include "common/aicore_util_constants.h"
#include "graph_optimizer/op_judge/format_and_dtype/op_format_dtype_judge.h"
#include "graph_optimizer/op_judge/format_and_dtype/strategy/dtype_strategy/op_dtype_selection_strategy_allow_mix_precision_bf16.h"
#include "graph_optimizer/op_judge/format_and_dtype/strategy/dtype_strategy/op_dtype_selection_strategy_allow_mix_precision_fp16.h"

using namespace std;
using namespace fe;
using namespace ge;

class UTEST_dtype_strategy_utest : public testing::Test {
 protected:
  void SetUp() {}

  void TearDown() {}
};

TEST_F(UTEST_dtype_strategy_utest, allow_mix_precision_bf16_get_precision_policy_failed) {
  OpDtypeMixPrecisionMatcherPtr mix_matcher = nullptr;
  OpDtypeRiseMatcherPtr rise_matcher = nullptr;
  OpDtypeReduceMatcherPtr reduce_matcher = nullptr;
  auto strategy = make_shared<OpDtypeSelectionStrategyAllowMixPrecisionBf16>(AI_CORE_NAME, nullptr, mix_matcher,
                                                                             rise_matcher, reduce_matcher);

  ComputeGraphPtr graph = make_shared<ComputeGraph>("test");
  OpDescPtr op = make_shared<OpDesc>("node", "Add");
  op->AddInputDesc("x", GeTensorDesc());
  NodePtr node = graph->AddNode(op);

  OpKernelInfoPtr op_kernel_info_ptr = nullptr;
  InputOrOutputInfoPtr tensor_kernel_info_ptr = nullptr;
  uint32_t index = 0;
  ConstGeTensorDescPtr cur_tensor_desc = op->GetInputDescPtr(0);
  bool is_input = true;
  vector<uint32_t> matched_index_vec;
  FormatDtypeSelectionBasicInfo basic_info{op_kernel_info_ptr, tensor_kernel_info_ptr, node, index, cur_tensor_desc,
                                           is_input,           matched_index_vec};
  Status ret = strategy->Run(basic_info, ForbiddenDtype::FORBIDDEN_BF16);
  EXPECT_EQ(ret, fe::FAILED);
}

TEST_F(UTEST_dtype_strategy_utest, allow_mix_precision_fp16_get_precision_policy_failed) {
  OpDtypeMixPrecisionMatcherPtr mix_matcher = nullptr;
  OpDtypeRiseMatcherPtr rise_matcher = nullptr;
  OpDtypeReduceMatcherPtr reduce_matcher = nullptr;
  auto strategy = make_shared<OpDtypeSelectionStrategyAllowMixPrecisionFp16>(AI_CORE_NAME, nullptr, mix_matcher,
                                                                             rise_matcher, reduce_matcher);

  ComputeGraphPtr graph = make_shared<ComputeGraph>("test");
  OpDescPtr op = make_shared<OpDesc>("node", "Add");
  op->AddInputDesc("x", GeTensorDesc());
  NodePtr node = graph->AddNode(op);

  OpKernelInfoPtr op_kernel_info_ptr = nullptr;
  InputOrOutputInfoPtr tensor_kernel_info_ptr = nullptr;
  uint32_t index = 0;
  ConstGeTensorDescPtr cur_tensor_desc = op->GetInputDescPtr(0);
  bool is_input = true;
  vector<uint32_t> matched_index_vec;
  FormatDtypeSelectionBasicInfo basic_info{op_kernel_info_ptr, tensor_kernel_info_ptr, node, index, cur_tensor_desc,
                                           is_input,           matched_index_vec};
  Status ret = strategy->Run(basic_info, ForbiddenDtype::FORBIDDEN_FP16);
  EXPECT_EQ(ret, fe::FAILED);
}

#include "fe_llt_utils.h"
#define private public
#define protected public
#include "common/configuration.h"
#include "ops_store/ops_kernel_manager.h"
#undef private
#undef protected

TEST_F(UTEST_dtype_strategy_utest, force_fp16_get_support_data_types_failed) {
  FEOpsStoreInfo dynamic_op_info{
      6, "tbe-builtin", EN_IMPL_HW_TBE,
      GetCodeDir() + "/tests/engines/nn_engine/ut/testcase/fusion_engine/format_selector/fe_config/tbe_dynamic_opinfo",
      ""};
  vector<FEOpsStoreInfo> store_info;
  store_info.emplace_back(dynamic_op_info);
  Configuration::Instance(fe::AI_CORE_NAME).ops_store_info_vector_ = (store_info);
  OpsKernelManager::Instance(AI_CORE_NAME).Finalize();
  OpsKernelManager::Instance(AI_CORE_NAME).Initialize();

  FormatDtypeQuerierPtr format_dtype_querier_ptr = std::make_shared<FormatDtypeQuerier>(AI_CORE_NAME);
  OpDtypeRiseMatcherPtr rise_matcher = std::make_shared<OpDtypeRiseMatcher>();
  auto strategy = std::make_shared<OpDtypeSelectionStrategyForceFp16>(format_dtype_querier_ptr, rise_matcher);

  ComputeGraphPtr graph = std::make_shared<ComputeGraph>("test");
  OpDescPtr op = std::make_shared<OpDesc>("node", "DynamicFormatOpWithoutFormat");
  op->AddInputDesc("x", GeTensorDesc(GeShape({1, 2, 3, 4}), ge::FORMAT_NCHW, ge::DT_FLOAT));
  op->AddOutputDesc("y", GeTensorDesc(GeShape({1, 2, 3, 4}), ge::FORMAT_NCHW, ge::DT_FLOAT));
  NodePtr node = graph->AddNode(op);

  OpKernelInfoPtr op_kernel_info_ptr =
      OpsKernelManager::Instance(AI_CORE_NAME).GetHighPrioOpKernelInfo("DynamicFormatOpWithoutFormat");
  ASSERT_NE(op_kernel_info_ptr, nullptr);
  InputOrOutputInfoPtr tensor_kernel_info_ptr = nullptr;
  (void)op_kernel_info_ptr->GetTensorInfoByName(true, "x", tensor_kernel_info_ptr);
  ASSERT_NE(tensor_kernel_info_ptr, nullptr);

  uint32_t index = 0;
  ConstGeTensorDescPtr cur_tensor_desc = op->GetInputDescPtr(0);
  bool is_input = true;
  vector<uint32_t> matched_index_vec;
  FormatDtypeSelectionBasicInfo basic_info{op_kernel_info_ptr, tensor_kernel_info_ptr, node, index, cur_tensor_desc,
                                           is_input,           matched_index_vec};
  Status ret = strategy->Run(basic_info, ForbiddenDtype::FORBIDDEN_BF16);
  EXPECT_EQ(ret, fe::FAILED);
}

TEST_F(UTEST_dtype_strategy_utest, force_fp32_get_support_data_types_failed) {
  FEOpsStoreInfo dynamic_op_info{
      6, "tbe-builtin", EN_IMPL_HW_TBE,
      GetCodeDir() + "/tests/engines/nn_engine/ut/testcase/fusion_engine/format_selector/fe_config/tbe_dynamic_opinfo",
      ""};
  vector<FEOpsStoreInfo> store_info;
  store_info.emplace_back(dynamic_op_info);
  Configuration::Instance(fe::AI_CORE_NAME).ops_store_info_vector_ = (store_info);
  OpsKernelManager::Instance(AI_CORE_NAME).Finalize();
  OpsKernelManager::Instance(AI_CORE_NAME).Initialize();

  FormatDtypeQuerierPtr format_dtype_querier_ptr = std::make_shared<FormatDtypeQuerier>(AI_CORE_NAME);
  OpDtypeRiseMatcherPtr rise_matcher = std::make_shared<OpDtypeRiseMatcher>();
  OpDtypeReduceMatcherPtr reduce_matcher = std::make_shared<OpDtypeReduceMatcher>();
  auto strategy =
      std::make_shared<OpDtypeSelectionStrategyForceFp32>(format_dtype_querier_ptr, rise_matcher, reduce_matcher);

  ComputeGraphPtr graph = std::make_shared<ComputeGraph>("test");
  OpDescPtr op = std::make_shared<OpDesc>("node", "DynamicFormatOpWithoutFormat");
  op->AddInputDesc("x", GeTensorDesc(GeShape({1, 2, 3, 4}), ge::FORMAT_NCHW, ge::DT_FLOAT));
  op->AddOutputDesc("y", GeTensorDesc(GeShape({1, 2, 3, 4}), ge::FORMAT_NCHW, ge::DT_FLOAT));
  NodePtr node = graph->AddNode(op);

  OpKernelInfoPtr op_kernel_info_ptr =
      OpsKernelManager::Instance(AI_CORE_NAME).GetHighPrioOpKernelInfo("DynamicFormatOpWithoutFormat");
  ASSERT_NE(op_kernel_info_ptr, nullptr);
  InputOrOutputInfoPtr tensor_kernel_info_ptr = nullptr;
  (void)op_kernel_info_ptr->GetTensorInfoByName(true, "x", tensor_kernel_info_ptr);
  ASSERT_NE(tensor_kernel_info_ptr, nullptr);

  uint32_t index = 0;
  ConstGeTensorDescPtr cur_tensor_desc = op->GetInputDescPtr(0);
  bool is_input = true;
  vector<uint32_t> matched_index_vec;
  FormatDtypeSelectionBasicInfo basic_info{op_kernel_info_ptr, tensor_kernel_info_ptr, node, index, cur_tensor_desc,
                                           is_input,           matched_index_vec};
  Status ret = strategy->Run(basic_info, ForbiddenDtype::FORBIDDEN_BF16);
  EXPECT_EQ(ret, fe::FAILED);
}

TEST_F(UTEST_dtype_strategy_utest, force_lowerprecision_get_support_data_types_failed) {
  FEOpsStoreInfo dynamic_op_info{
      6, "tbe-builtin", EN_IMPL_HW_TBE,
      GetCodeDir() + "/tests/engines/nn_engine/ut/testcase/fusion_engine/format_selector/fe_config/tbe_dynamic_opinfo",
      ""};
  vector<FEOpsStoreInfo> store_info;
  store_info.emplace_back(dynamic_op_info);
  Configuration::Instance(fe::AI_CORE_NAME).ops_store_info_vector_ = (store_info);
  OpsKernelManager::Instance(AI_CORE_NAME).Finalize();
  OpsKernelManager::Instance(AI_CORE_NAME).Initialize();

  FormatDtypeQuerierPtr format_dtype_querier_ptr = std::make_shared<FormatDtypeQuerier>(AI_CORE_NAME);
  OpDtypeRiseMatcherPtr rise_matcher = std::make_shared<OpDtypeRiseMatcher>();
  OpDtypePreciseMatcherPtr precise_matcher = std::make_shared<OpDtypePreciseMatcher>();
  auto strategy = std::make_shared<OpDtypeSelectionStrategyForceLowerPrecision>(format_dtype_querier_ptr, rise_matcher,
                                                                                precise_matcher);

  ComputeGraphPtr graph = std::make_shared<ComputeGraph>("test");
  OpDescPtr op = std::make_shared<OpDesc>("node", "DynamicFormatOpWithoutFormat");
  op->AddInputDesc("x", GeTensorDesc(GeShape({1, 2, 3, 4}), ge::FORMAT_NCHW, ge::DT_FLOAT));
  op->AddOutputDesc("y", GeTensorDesc(GeShape({1, 2, 3, 4}), ge::FORMAT_NCHW, ge::DT_FLOAT));
  NodePtr node = graph->AddNode(op);

  OpKernelInfoPtr op_kernel_info_ptr =
      OpsKernelManager::Instance(AI_CORE_NAME).GetHighPrioOpKernelInfo("DynamicFormatOpWithoutFormat");
  ASSERT_NE(op_kernel_info_ptr, nullptr);
  InputOrOutputInfoPtr tensor_kernel_info_ptr = nullptr;
  (void)op_kernel_info_ptr->GetTensorInfoByName(true, "x", tensor_kernel_info_ptr);
  ASSERT_NE(tensor_kernel_info_ptr, nullptr);

  uint32_t index = 0;
  ConstGeTensorDescPtr cur_tensor_desc = op->GetInputDescPtr(0);
  bool is_input = true;
  vector<uint32_t> matched_index_vec;
  FormatDtypeSelectionBasicInfo basic_info{op_kernel_info_ptr, tensor_kernel_info_ptr, node, index, cur_tensor_desc,
                                           is_input,           matched_index_vec};
  Status ret = strategy->Run(basic_info, ForbiddenDtype::FORBIDDEN_BF16);
  EXPECT_EQ(ret, fe::FAILED);
}

TEST_F(UTEST_dtype_strategy_utest, format_default_mode_get_support_formats_failed) {
  FEOpsStoreInfo dynamic_op_info{
      6, "tbe-builtin", EN_IMPL_HW_TBE,
      GetCodeDir() + "/tests/engines/nn_engine/ut/testcase/fusion_engine/format_selector/fe_config/tbe_dynamic_opinfo",
      ""};
  vector<FEOpsStoreInfo> store_info;
  store_info.emplace_back(dynamic_op_info);
  Configuration::Instance(fe::AI_CORE_NAME).ops_store_info_vector_ = (store_info);
  OpsKernelManager::Instance(AI_CORE_NAME).Finalize();
  OpsKernelManager::Instance(AI_CORE_NAME).Initialize();

  FormatDtypeQuerierPtr format_dtype_querier_ptr = std::make_shared<FormatDtypeQuerier>(AI_CORE_NAME);
  auto strategy = std::make_shared<OpFormatSelectionStrategyDefaultMode>(format_dtype_querier_ptr);
  ASSERT_EQ(strategy->Initialize(), fe::SUCCESS);

  ComputeGraphPtr graph = std::make_shared<ComputeGraph>("test");
  OpDescPtr op = std::make_shared<OpDesc>("node", "DynamicFormatOpWithoutFormat");
  op->AddInputDesc("x", GeTensorDesc(GeShape({1, 2, 3, 4}), ge::FORMAT_NCHW, ge::DT_FLOAT));
  op->AddOutputDesc("y", GeTensorDesc(GeShape({1, 2, 3, 4}), ge::FORMAT_NCHW, ge::DT_FLOAT));
  NodePtr node = graph->AddNode(op);

  OpKernelInfoPtr op_kernel_info_ptr =
      OpsKernelManager::Instance(AI_CORE_NAME).GetHighPrioOpKernelInfo("DynamicFormatOpWithoutFormat");
  ASSERT_NE(op_kernel_info_ptr, nullptr);
  InputOrOutputInfoPtr tensor_kernel_info_ptr = nullptr;
  (void)op_kernel_info_ptr->GetTensorInfoByName(true, "x", tensor_kernel_info_ptr);
  ASSERT_NE(tensor_kernel_info_ptr, nullptr);

  uint32_t index = 0;
  ConstGeTensorDescPtr cur_tensor_desc = op->GetInputDescPtr(0);
  bool is_input = true;
  vector<uint32_t> matched_index_vec;
  FormatDtypeSelectionBasicInfo basic_info{op_kernel_info_ptr, tensor_kernel_info_ptr, node, index, cur_tensor_desc,
                                           is_input,           matched_index_vec};
  Status ret = strategy->Run(basic_info);
  EXPECT_EQ(ret, fe::FAILED);
}
