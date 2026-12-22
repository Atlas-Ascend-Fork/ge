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

#include <map>
#include <string>

#include "common/helper/om2/om2_utils.h"

namespace ge {
namespace {

class Om2UtilsTest : public testing::Test {};

TEST_F(Om2UtilsTest, OptionNotSet_ReturnsFalse) {
  EXPECT_FALSE(IsOm2OnlineMode({}));
}

TEST_F(Om2UtilsTest, ModelFormatOm_ReturnsFalse) {
  EXPECT_FALSE(IsOm2OnlineMode({{"ge.modelFormat", std::to_string(MODEL_FORMAT_OM)}}, false));
}

TEST_F(Om2UtilsTest, ModelFormatOm2_ReturnsTrue) {
  EXPECT_TRUE(IsOm2OnlineMode({{"ge.modelFormat", std::to_string(MODEL_FORMAT_OM2)}}, false));
}

TEST_F(Om2UtilsTest, InvalidModelFormat_ReturnsFalse) {
  EXPECT_FALSE(IsOm2OnlineMode({{"ge.modelFormat", "invalid"}}, false));
}

TEST_F(Om2UtilsTest, ExecuteGraph_ReturnsTrue) {
  EXPECT_TRUE(IsOm2OnlineMode({}, true));
}

TEST_F(Om2UtilsTest, IsOm2ModeAcceptsAtcOrOfflineOrOnlineMode) {
  auto &run_mode = GetLocalOmgContext().run_mode;
  const auto saved_mode = run_mode;
  auto &context = GetThreadLocalContext();
  const auto saved_options = context.GetAllGraphOptions();
  context.SetGraphOption({});
  run_mode = RunMode::GEN_OM2_MODEL;
  EXPECT_TRUE(IsOm2Mode());
  EXPECT_FALSE(IsOm2OnlineMode());
  run_mode = RunMode::GEN_OM_MODEL;
  EXPECT_FALSE(IsOm2Mode());
  context.SetGraphOption({{ir_option::OFFLINE_MODE, "7"}});
  EXPECT_TRUE(IsOm2Mode());
  EXPECT_FALSE(IsOm2OnlineMode());
  context.SetGraphOption({{"ge.modelFormat", "7"}});
  EXPECT_TRUE(IsOm2Mode());
  for (const auto &offline : {"0", "7", "40"}) {
    for (const auto &online : {"0", "7"}) {
      context.SetGraphOption({{ir_option::OFFLINE_MODE, offline}, {"ge.modelFormat", online}});
      EXPECT_EQ(IsOm2Mode(), (std::string(offline) == "7") || (std::string(online) == "7"));
    }
  }
  context.SetGraphOption(saved_options);
  run_mode = saved_mode;
}

TEST_F(Om2UtilsTest, ThreadLocalModelFormatOm2_ReturnsTrue) {
  GetThreadLocalContext().SetGraphOption({{"ge.modelFormat", std::to_string(MODEL_FORMAT_OM2)}});
  EXPECT_TRUE(IsOm2OnlineMode());
  GetThreadLocalContext().SetGraphOption({});
}

}  // namespace
}  // namespace ge
