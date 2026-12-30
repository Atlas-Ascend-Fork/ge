/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <algorithm>
#include <cinttypes>
#include <memory>
#include <sstream>

#include "framework/common/debug/ge_log.h"
#include "guard_cache.h"
#include "execution_point.h"
#include "graph_metadef/common/ge_common/util.h"
#include "common/checker.h"
#include "base/err_msg.h"
#include "formats/utils/formats_trans_utils.h"

using namespace ge;

namespace {
std::string FormatInputShapes(const std::vector<gert::Tensor> &inputs) {
  std::ostringstream oss;
  for (size_t i = 0U; i < inputs.size(); ++i) {
    if (i > 0U) {
      oss << ", ";
    }
    oss << "in" << i << ":[" << formats::GertShapeToString(inputs[i].GetOriginShape()) << "]";
  }
  return oss.str();
}
}  // namespace

GuardedExecutionPoint *GuardCheckCache::FindGuardedExecutionPoint(const std::vector<gert::Tensor> &input_tensor,
                                                                  std::string *miss_reasons) {
  int64_t ep_id = -1;
  if (owner_point_) {
    ep_id = owner_point_->GetId();
  }
  for (auto &item : cache_models_) {
    std::string reason;
    auto result = item->Match(input_tensor, (miss_reasons != nullptr) ? &reason : nullptr);
    if (result) {
      GELOGI("Get EP[%ld] hint GEP(%u) and priority is (%u)", ep_id, item->GetCompiledGraphId(), item->GetPriority());
      (void)item->IncrementPriority();
      return item.get();
    }
    if (miss_reasons != nullptr && !reason.empty()) {
      if (!miss_reasons->empty()) {
        *miss_reasons += "; ";
      }
      *miss_reasons += "GEP(" + std::to_string(item->GetCompiledGraphId()) + "):" + reason;
    }
  }
  GELOGI("There is no hint GEP in EP[%ld] cache size(%" PRIu64 ")", ep_id, cache_models_.size());
  return nullptr;
}

GuardedExecutionPoint *GuardCheckCache::FindGuardedExecutionPointByCompiledGraphId(
    uint32_t compiled_graph_id, const std::vector<gert::Tensor> &input_tensor) {
  for (auto &item : cache_models_) {
    if (!item->Compiled() || item->GetCompiledGraphId() != compiled_graph_id) {
      continue;
    }
    if (item->Match(input_tensor)) {
      (void)item->IncrementPriority();
      return item.get();
    }
  }
  return nullptr;
}

uint32_t GuardCheckCache::GetSavedCacheNum() const {
  return cache_models_.size();
}

GuardedExecutionPoint *GuardCheckCache::FindOrCreateGuarded(const std::vector<gert::Tensor> &inputs) {
  std::string miss_reasons;
  GuardedExecutionPoint *gep = FindGuardedExecutionPoint(inputs, &miss_reasons);
  if (gep) {
    return gep;
  }

  if (!cache_models_.empty()) {
    const int64_t ep_id = (owner_point_ != nullptr) ? owner_point_->GetId() : -1L;
    GEEVENT("[GuardMiss] EP[%ld] cache_size=%" PRIu64 ", inputs={%s}, reasons={%s}, trigger recompile.", ep_id,
            cache_models_.size(), FormatInputShapes(inputs).c_str(), miss_reasons.c_str());
  }
  REPORT_INNER_ERR_MSG("W29999", "There is no hint GEP, cache size(%" PRIu64 "). Guard miss reason in run/info log",
                       cache_models_.size());
  gep = new GuardedExecutionPoint(owner_point_);
  GE_ASSERT_SUCCESS(AddCompiledCompiledGraph(gep));

  return gep;
}

Status GuardCheckCache::AddCompiledCompiledGraph(GuardedExecutionPoint *gep) {
  if (!gep) {
    return FAILED;
  }

  // 拷贝EP中的原图，用于gep->GetGraph()被CompileAndLoad使用
  GE_ASSERT_SUCCESS(gep->CopySlicedGraph());

  if (max_cache_count_ <= cache_models_.size()) {
    const auto min_it = std::min_element(
        cache_models_.begin(), cache_models_.end(),
        [](const std::unique_ptr<ge::GuardedExecutionPoint> &a, const std::unique_ptr<ge::GuardedExecutionPoint> &b) {
          return a->GetPriority() < b->GetPriority();
        });
    if (min_it != cache_models_.end()) {
      std::iter_swap(min_it, std::prev(cache_models_.end()));
      (void)cache_models_.back()->RemoveItem();
      cache_models_.pop_back();
    }
  }

  cache_models_.emplace_back(gep);

  std::sort(cache_models_.begin(), cache_models_.end(),
            [](std::unique_ptr<ge::GuardedExecutionPoint> &a, std::unique_ptr<ge::GuardedExecutionPoint> &b) {
              return a->GetPriority() > b->GetPriority();
            });

  return SUCCESS;
}

Status GuardCheckCache::RemoveCompiledGraph() {
  for (auto &item : cache_models_) {
    auto status = item->RemoveItem();
    if (status != ge::SUCCESS) {
      return status;
    }
  }
  cache_models_.clear();
  return ge::SUCCESS;
}
