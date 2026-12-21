/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "python_pass_adapter.h"

#include <memory>
#include <utility>
#include <vector>

#include "framework/common/debug/ge_log.h"
#include "graph/fusion/pass/pattern_fusion_run.h"
#include "graph/fusion/pattern_internal.h"
#include "graph_metadef/graph/debug/ge_util.h"

namespace ge {
namespace fusion {
namespace {
std::unique_ptr<PatternMatcherConfig> BuildDefaultPatternMatcherConfig() {
  return PatternMatcherConfigBuilder().Build();
}

std::pair<std::unique_ptr<PythonPassHolder>, std::unique_ptr<PatternMatcherConfig>> PreparePythonPatternPassAdapterInit(
    const PythonPassDescriptor &pass_desc) {
  std::unique_ptr<PatternMatcherConfig> match_config;
  auto holder = ComGraphMakeUnique<PythonPassHolder>(pass_desc);
  if ((holder == nullptr) || (!holder->IsValid())) {
    return std::make_pair(std::move(holder), std::move(match_config));
  }

  const auto &callbacks = holder->GetCallbacks();
  if (callbacks.get_matcher_config == nullptr) {
    return std::make_pair(std::move(holder), std::move(match_config));
  }

  void *raw_config = nullptr;
  const auto ret = callbacks.get_matcher_config(holder->GetHolder(), &raw_config);
  if (ret == SUCCESS) {
    match_config.reset(static_cast<PatternMatcherConfig *>(raw_config));
    return std::make_pair(std::move(holder), std::move(match_config));
  }

  GELOGW("Python pattern fusion adapter failed to get matcher config, ret[%u].", static_cast<uint32_t>(ret));
  return std::make_pair(std::unique_ptr<PythonPassHolder>(), std::unique_ptr<PatternMatcherConfig>());
}
}  // namespace

PythonPatternFusionPassAdapter::PythonPatternFusionPassAdapter(const PythonPassDescriptor &pass_desc)
    : PythonPatternFusionPassAdapter(PreparePythonPatternPassAdapterInit(pass_desc)) {}

PythonPatternFusionPassAdapter::PythonPatternFusionPassAdapter(
    std::pair<std::unique_ptr<PythonPassHolder>, std::unique_ptr<PatternMatcherConfig>> init)
    // Run 被本类重载后基类 PatternFusionPassV2::Run（消费基类私有 match_config_）不再执行，
    // 基类配置仅占位；真实匹配配置由 adapter_match_config_ 自持。
    : PatternFusionPassV2(BuildDefaultPatternMatcherConfig()),
      holder_(std::move(init.first)),
      adapter_match_config_((init.second == nullptr) ? BuildDefaultPatternMatcherConfig() : std::move(init.second)) {}

PythonPatternFusionPassAdapter::~PythonPatternFusionPassAdapter() = default;

bool PythonPatternFusionPassAdapter::IsValid() const {
  return (holder_ != nullptr) && holder_->IsValid();
}

Status PythonPatternFusionPassAdapter::Run(GraphPtr &graph, CustomPassContext &pass_context) {
  // Python pattern 缓存：首次 Run 经 pybind bridge 跨界回调一次后缓存返回结果，executor 生命周期内
  // （root 图 + 全部子图共 1+N 次 Run）复用，不再重复跨界回调（pybind 封送 + Python 侧构图）。
  // bridge 侧 get_pass_patterns 对每个 pattern 调用 release() 已把 C++ Pattern 所有权移交本端，
  // 缓存持有 unique_ptr 即完整拥有对象，无 Python 侧存活依赖（见 _bridge.py get_pass_patterns）。
  if (!patterns_cached_) {
    if ((holder_ == nullptr) || (!holder_->IsValid()) || (holder_->GetHolder() == nullptr) ||
        (holder_->GetCallbacks().patterns == nullptr)) {
      GELOGW("PythonPatternFusionPassAdapter::Run is invalid.");
      return NOT_CHANGED;
    }
    GELOGI("PythonPatternFusionPassAdapter::Patterns begin for pass[%s].",
           holder_->GetPassDescriptor().pass_name.c_str());
    std::vector<PatternUniqPtr> patterns;
    const auto ret = holder_->GetCallbacks().patterns(holder_->GetHolder(), patterns);
    if (ret != SUCCESS) {
      // 回调失败不写缓存，下次 Run 重试（与现状"每次 Run 重新 Patterns()"的失败语义一致）
      GELOGW("Python pattern fusion adapter Patterns callback failed, ret[%u].", static_cast<uint32_t>(ret));
      return NOT_CHANGED;
    }
    // 与 C++ PatternCache 的发布前准备保持一致：排序会改写图，IR 恢复会写 OpDesc，
    // 都必须在 pattern 被多个子图 Run 共享前完成一次。失败时不写缓存，下次 Run 重试。
    for (const auto &pattern : patterns) {
      if (pattern == nullptr) {
        continue;
      }
      if (SortPatternGraph(*pattern) != SUCCESS) {
        GELOGW("Python pattern fusion adapter failed to topo sort pattern, skip this Run.");
        return NOT_CHANGED;
      }
      if (adapter_match_config_->IsEnableIrAttrMatch() && (RecoverPatternIrDefinitions(*pattern) != SUCCESS)) {
        GELOGW("Python pattern fusion adapter failed to recover pattern IR definitions, skip this Run.");
        return NOT_CHANGED;
      }
    }
    // 与进程级 PatternCache「空集不缓存」的口径有意不同：本缓存只在 executor 生命周期内有效（一次编译内
    // pass 配置不变），回调成功返回空集同样是最终答案，缓存它可以避免后续每个子图 Run 再跨界回调一次；
    // 回调失败（上方分支）才不写缓存以便重试
    cached_patterns_ = std::move(patterns);
    patterns_cached_ = true;
    GELOGI("PythonPatternFusionPassAdapter::Patterns end for pass[%s], pattern_count[%zu].",
           holder_->GetPassDescriptor().pass_name.c_str(), cached_patterns_.size());
  }
  return RunPatternFusion(
      graph, pass_context, *adapter_match_config_, cached_patterns_,
      [this, &pass_context](const std::unique_ptr<MatchResult> &match_result) {
        return MeetRequirements(match_result, pass_context);
      },
      [this, &pass_context](const std::unique_ptr<MatchResult> &match_result) {
        return Replacement(match_result, pass_context);
      });
}

std::vector<PatternUniqPtr> PythonPatternFusionPassAdapter::Patterns() {
  if ((holder_ == nullptr) || (!holder_->IsValid()) || (holder_->GetHolder() == nullptr) ||
      (holder_->GetCallbacks().patterns == nullptr)) {
    GELOGW("PythonPatternFusionPassAdapter::Patterns() is invalid.");
    return {};
  }
  GELOGI("PythonPatternFusionPassAdapter::Patterns begin for pass[%s].",
         holder_->GetPassDescriptor().pass_name.c_str());
  std::vector<PatternUniqPtr> patterns;
  const auto ret = holder_->GetCallbacks().patterns(holder_->GetHolder(), patterns);
  if (ret != SUCCESS) {
    GELOGW("Python pattern fusion adapter Patterns callback failed, ret[%u].", static_cast<uint32_t>(ret));
    return {};
  }
  GELOGI("PythonPatternFusionPassAdapter::Patterns end for pass[%s], pattern_count[%zu].",
         holder_->GetPassDescriptor().pass_name.c_str(), patterns.size());
  return patterns;
}

bool PythonPatternFusionPassAdapter::MeetRequirements(const std::unique_ptr<MatchResult> &match_result,
                                                      CustomPassContext &pass_context) {
  if ((holder_ == nullptr) || (!holder_->IsValid()) || (holder_->GetHolder() == nullptr)) {
    return false;
  }
  if (holder_->GetCallbacks().meet_requirements == nullptr) {
    return PatternFusionPassV2::MeetRequirements(match_result, pass_context);
  }
  const bool ret = holder_->GetCallbacks().meet_requirements(holder_->GetHolder(), match_result, pass_context);
  GELOGI("PythonPatternFusionPassAdapter::MeetRequirements for pass[%s] returned[%d].",
         holder_->GetPassDescriptor().pass_name.c_str(), ret ? 1 : 0);
  return ret;
}

GraphUniqPtr PythonPatternFusionPassAdapter::Replacement(const std::unique_ptr<MatchResult> &match_result,
                                                         CustomPassContext &pass_context) {
  if ((holder_ == nullptr) || (!holder_->IsValid()) || (holder_->GetHolder() == nullptr) ||
      (holder_->GetCallbacks().replacement == nullptr)) {
    GELOGW("PythonPatternFusionPassAdapter::Replacement() is invalid.");
    return nullptr;
  }
  GraphUniqPtr replacement_graph;
  const auto ret =
      holder_->GetCallbacks().replacement(holder_->GetHolder(), match_result, replacement_graph, pass_context);
  if (ret != SUCCESS) {
    GELOGW("Python pattern fusion adapter Replacement callback failed, ret[%u].", static_cast<uint32_t>(ret));
    return nullptr;
  }
  GELOGI("PythonPatternFusionPassAdapter::Replacement succeeded for pass[%s], graph[%p].",
         holder_->GetPassDescriptor().pass_name.c_str(), replacement_graph.get());
  return replacement_graph;
}
}  // namespace fusion
}  // namespace ge
