/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "ge/fusion/pass/pattern_fusion_pass.h"

#include <exception>

#include "framework/common/debug/ge_log.h"
#include "graph/fusion/pass/pattern_cache.h"
#include "graph/fusion/pass/pattern_fusion_run.h"

namespace ge {
namespace fusion {
PatternFusionPass::PatternFusionPass() : match_config_(PatternMatcherConfigBuilder().Build()) {}
PatternFusionPass::PatternFusionPass(std::unique_ptr<PatternMatcherConfig> match_config)
    : match_config_(match_config == nullptr ? PatternMatcherConfigBuilder().Build() : std::move(match_config)) {}

Status PatternFusionPass::Run(GraphPtr &graph, CustomPassContext &pass_context) {
  // pattern 进程级缓存——同名 pass 的 Patterns() 进程内至多执行一次（注册表以
  // pass_name 为唯一 key），后续 Run 复用缓存条目；空 pattern 集不写缓存保留重试语义
  // 发布前准备（IR 定义恢复、排序、输出校验）失败时 PatternCache 以异常报告，这里统一收敛为
  // 失败返回：失败条目已被移除，后续同名 Run 可以重新构建。
  std::shared_ptr<const std::vector<PatternUniqPtr>> patterns;
  try {
    patterns = PatternCache::GetInstance().GetOrBuild(
        pass_context.GetPassName().GetString(), [this]() { return Patterns(); }, match_config_->IsEnableIrAttrMatch());
  } catch (const std::exception &e) {
    GELOGE(FAILED, "[FusionPass][%s] prepare patterns before cache publish failed: %s",
           pass_context.GetPassName().GetString(), e.what());
    return FAILED;
  }
  return RunPatternFusion(
      graph, pass_context, *match_config_, *patterns,
      [this](const std::unique_ptr<MatchResult> &match_result) { return MeetRequirements(match_result); },
      [this](const std::unique_ptr<MatchResult> &match_result) { return Replacement(match_result); });
}

bool PatternFusionPass::MeetRequirements(const std::unique_ptr<MatchResult> &match_result) {
  (void)match_result;
  return true;
}
}  // namespace fusion
}  // namespace ge
