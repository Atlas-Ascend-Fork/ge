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
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "ge/ge_api.h"
#include "common/args_checker.h"
// ST 需直接触达 InnerSession::graph_manager_ 与 GraphManager::PushSummaryData2ME
#define private public
#include "session/session_manager.h"
#undef private
#include "init_ge.h"

namespace ge {
namespace {

class GeApiCallbackTest : public testing::Test {
 protected:
  void SetUp() {}
  void TearDown() {}
};

TEST_F(GeApiCallbackTest, SummaryCallbacksRejectTensorWithMissingData) {
  ReInitGe();
  Session session(std::map<AscendString, AscendString>{});
  auto *session_manager = GetSessionManager();
  ASSERT_NE(session_manager, nullptr);
  auto inner_session = session_manager->GetSession(session.GetSessionId());
  ASSERT_NE(inner_session, nullptr);
  EXPECT_EQ(inner_session->Initialize(), SUCCESS);

  const ge::pCallBackFunc callback = [](uint32_t, const std::map<std::string, ge::Tensor> &) -> uint32_t {
    ADD_FAILURE() << "Summary callback received an invalid tensor";
    return SUCCESS;
  };
  const ge::session::pCallBackFunc ascend_callback = [](uint32_t,
                                                        const std::map<AscendString, ge::Tensor> &) -> uint32_t {
    ADD_FAILURE() << "Summary callback received an invalid tensor";
    return SUCCESS;
  };
  const auto publish_invalid_summary = [&inner_session]() {
    std::map<std::string, gert::Tensor> summary_data;
    summary_data["missing_data"].MutableTensorData().SetSize(sizeof(float));
    return inner_session->graph_manager_.PushSummaryData2ME(1U, summary_data);
  };
  ASSERT_EQ(session.RegisterCallBackFunc(std::string("Summary"), callback), SUCCESS);
  EXPECT_EQ(publish_invalid_summary(), FAILED);
  ASSERT_EQ(session.RegisterCallBackFunc("Summary", ascend_callback), SUCCESS);
  EXPECT_EQ(publish_invalid_summary(), FAILED);
}

TEST_F(GeApiCallbackTest, ReachingModelLoadLimitDoesNotQueueAnotherLoad) {
  GraphNode graph_node(1U);
  graph_node.SetLoadRecord(graph_node.max_load_record_);
  graph_node.IncreaseLoadCount();

  graph_node.SetLoadRecord(0U);
  graph_node.UpdateLoadFlag();
  EXPECT_TRUE(graph_node.GetLoadFlag());

  graph_node.IncreaseLoadCount();
  graph_node.UpdateLoadFlag();
  EXPECT_FALSE(graph_node.GetLoadFlag());
}

}  // namespace
}  // namespace ge
