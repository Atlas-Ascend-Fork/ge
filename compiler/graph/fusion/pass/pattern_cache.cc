/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "graph/fusion/pass/pattern_cache.h"

#include <condition_variable>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <unordered_set>

#include "framework/common/debug/ge_log.h"
#include "graph/fusion/pattern_internal.h"
#include "graph/utils/graph_utils_ex.h"

namespace ge {
namespace fusion {
struct PatternCacheEntry {
  std::mutex mtx;
  std::condition_variable cv;
  std::shared_ptr<const std::vector<PatternUniqPtr>> patterns;
  std::exception_ptr error;
  bool ready = false;
  bool building = false;
};

PatternCache::~PatternCache() = default;

namespace {
// 进程级注册表（条目不可变，读路径返回 shared_ptr 拷贝后无锁只读共享；写路径按 key 分离）。
// 注意：PatternCache 的静态数据必须定义在 .cc（编译进 libge_compiler 唯一一份）而非
// 头文件内联——否则二进制依赖方（如 UT 可执行文件）与库各自实例化静态局部/静态成员，
// 出现"测试清理了自身副本、库仍持有自身副本"的双实例问题。

// 发布前校验 pattern 输出连接：NetOutput 的每路输入都必须有生产者。
// 未连接的输入会让 GetAllOutDataAnchors 产生空锚点，匹配阶段解引用崩溃；
// 该校验只在缓存构建时执行一次，不进入匹配热路径。
Status ValidatePatternOutputsForCache(const Pattern &pattern) {
  const auto pattern_compute_graph = GraphUtilsEx::GetComputeGraph(pattern.GetGraph());
  GE_ASSERT_NOTNULL(pattern_compute_graph);
  size_t output_count = 0U;
  for (const auto &node : pattern_compute_graph->GetDirectNode()) {
    if ((node == nullptr) || (strcmp(node->GetTypePtr(), NETOUTPUT) != 0)) {
      continue;
    }
    for (const auto &in_anchor : node->GetAllInDataAnchorsPtr()) {
      if ((in_anchor == nullptr) || (in_anchor->GetPeerOutAnchor() == nullptr)) {
        GELOGE(FAILED, "Pattern[%s] has an unconnected NetOutput input.", pattern_compute_graph->GetName().c_str());
        return FAILED;
      }
      ++output_count;
    }
  }
  if (output_count == 0U) {
    GELOGE(FAILED, "Pattern[%s] has no valid output.", pattern_compute_graph->GetName().c_str());
    return FAILED;
  }
  return SUCCESS;
}

// 缓存条目会被多个编译线程共享，而 pattern 侧 IR 定义恢复会写 OpDesc、pattern 图的拓扑排序
// 会改写图（重排节点、刷新 OpDesc id），故在写入缓存前（构建期单线程窗口）各完成一次，
// 此后共享 pattern 对象对所有线程只读。恢复、排序或输出校验失败时不发布该条目：
// 失败占位会被移除，后续同名 Run 可以重新构建。
Status SortPatternGraphsBeforePublish(const std::vector<PatternUniqPtr> &patterns, bool enable_ir_attr_match) {
  for (const auto &pattern : patterns) {
    if (pattern == nullptr) {
      continue;
    }
    if (enable_ir_attr_match) {
      GE_ASSERT_GRAPH_SUCCESS(RecoverPatternIrDefinitions(*pattern));
    }
    GE_ASSERT_GRAPH_SUCCESS(SortPatternGraph(*pattern));
    GE_ASSERT_GRAPH_SUCCESS(ValidatePatternOutputsForCache(*pattern));
  }
  return SUCCESS;
}

// 同一线程内 Patterns() 重入同名缓存时无法等待自己完成构建。这里用线程本地集合
// 记录正在构建的 key，重入直接返回空集，避免条件变量永久等待。
std::unordered_set<std::string> &GetThreadBuildingKeys() {
  static thread_local std::unordered_set<std::string> keys;
  return keys;
}

class BuildingKeyGuard {
 public:
  explicit BuildingKeyGuard(const std::string &key) : key_(key) {
    inserted_ = GetThreadBuildingKeys().insert(key_).second;
  }
  ~BuildingKeyGuard() {
    if (inserted_) {
      (void)GetThreadBuildingKeys().erase(key_);
    }
  }
  BuildingKeyGuard(const BuildingKeyGuard &) = delete;
  BuildingKeyGuard &operator=(const BuildingKeyGuard &) = delete;
  [[nodiscard]] bool IsInserted() const {
    return inserted_;
  }

 private:
  const std::string &key_;
  bool inserted_ = false;
};

}  // namespace

PatternCache &PatternCache::GetInstance() {
  static PatternCache instance;
  return instance;
}

std::shared_ptr<const std::vector<PatternUniqPtr>> PatternCache::GetOrBuild(
    const std::string &pass_name, const std::function<std::vector<PatternUniqPtr>()> &build_fn,
    bool enable_ir_attr_match) {
  // 空 pass_name 旁路缓存：缓存以 pass_name 为 key，空名语义不明（生产路径 pass_name 由
  // executor 对注册 pass 必设），旁路避免匿名调用方互相串扰
  if (pass_name.empty()) {
    auto patterns = std::make_shared<std::vector<PatternUniqPtr>>(build_fn());
    // 空 pass_name 旁路缓存，但仍需在返回前完成排序与输出校验：
    // ValidatePattern 不再排序，所有进入匹配的 pattern 都必须先排好拓扑序。
    if (!patterns->empty() && (SortPatternGraphsBeforePublish(*patterns, enable_ir_attr_match) != SUCCESS)) {
      throw std::runtime_error("Pattern validation failed before cache publish.");
    }
    return patterns;
  }
  std::shared_ptr<PatternCacheEntry> entry;
  {
    std::lock_guard<std::mutex> lock(mtx_);
    const auto iter = cache_.find(pass_name);
    if (iter != cache_.cend()) {
      entry = iter->second;
    } else {
      entry = std::make_shared<PatternCacheEntry>();
      (void)cache_.emplace(pass_name, entry);
    }
  }

  std::unique_lock<std::mutex> entry_lock(entry->mtx);
  if (!entry->ready) {
    if (entry->building) {
      if (GetThreadBuildingKeys().count(pass_name) > 0U) {
        GELOGE(FAILED, "Pass[%s] Patterns() re-enters the same pattern cache key while it is being built.",
               pass_name.c_str());
        return std::make_shared<std::vector<PatternUniqPtr>>();
      }
      entry->cv.wait(entry_lock, [&entry]() { return entry->ready; });
      if (entry->error != nullptr) {
        std::rethrow_exception(entry->error);
      }
      return entry->patterns;
    }

    entry->building = true;
    entry_lock.unlock();
    std::shared_ptr<const std::vector<PatternUniqPtr>> patterns;
    std::exception_ptr error;
    {
      BuildingKeyGuard build_guard(pass_name);
      try {
        patterns = std::make_shared<std::vector<PatternUniqPtr>>(build_fn());
        if (!patterns->empty()) {
          if (SortPatternGraphsBeforePublish(*patterns, enable_ir_attr_match) != SUCCESS) {
            throw std::runtime_error("Pattern validation failed before cache publish.");
          }
        }
      } catch (...) {
        error = std::current_exception();
      }
    }
    entry_lock.lock();
    entry->patterns = patterns;
    entry->error = error;
    entry->ready = true;
    entry->building = false;
    entry->cv.notify_all();
    entry_lock.unlock();

    if (error != nullptr) {
      std::lock_guard<std::mutex> cache_lock(mtx_);
      const auto iter = cache_.find(pass_name);
      if ((iter != cache_.cend()) && (iter->second == entry)) {
        (void)cache_.erase(iter);
      }
      std::rethrow_exception(error);
    }
    if (patterns->empty()) {
      std::lock_guard<std::mutex> cache_lock(mtx_);
      const auto iter = cache_.find(pass_name);
      if ((iter != cache_.cend()) && (iter->second == entry)) {
        (void)cache_.erase(iter);
      }
      return patterns;
    }
    return patterns;
  }

  if (entry->error != nullptr) {
    std::rethrow_exception(entry->error);
  }
  return entry->patterns;
}

void PatternCache::Clear() {
  std::lock_guard<std::mutex> lock(mtx_);
  cache_.clear();
}

}  // namespace fusion
}  // namespace ge
