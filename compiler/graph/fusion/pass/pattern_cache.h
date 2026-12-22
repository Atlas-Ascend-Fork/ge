/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef COMPILER_GRAPH_FUSION_PASS_PATTERN_CACHE_H_
#define COMPILER_GRAPH_FUSION_PASS_PATTERN_CACHE_H_

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ge/fusion/pass/pattern_fusion_pass.h"

namespace ge {
namespace fusion {
struct PatternCacheEntry;
// C++ pass 的 pattern 进程级缓存（编译器内部）。
// key = pass_name——融合注册表以 pass_name 为唯一 key（同名注册即使 Stage 不同也会被忽略，
// pass_registry.cc RegisterFusionPass），故同一 pass 名下 pattern 定义唯一，不会跨条目串扰。
// 仅缓存 C++ pass（PatternFusionPass/PatternFusionPassV2::Run 接线）；Python pass 经
// PythonPatternFusionPassAdapter::Run 重载绕过 V2::Run，不进本缓存，由 Python adapter 级缓存承担
// （ClearPythonPasses 支持同名重注册换定义，进程级 key=pass_name 缓存无法感知名字复用）。
// 生命周期：进程级常驻；GELib::Finalize 时清空，每个 GE 初始化周期内复用
// （持有量 = 已注册 pass 各一份只读 pattern 模板图，量级 KB~MB）。
// 缓存契约：Patterns() 定义须为与目标图无关的常量模板图（对外头注释已明示），
// 每个 GE 初始化周期内至多执行一次；每次调用返回不同定义的 pass 不受支持。
// 共享只读性：条目写入前对每个 pattern 图完成一次拓扑排序（排序会改写图），此后缓存中的
// pattern 对象对各编译线程均为只读，无需在匹配路径上加锁。
// 实现说明：静态数据定义在 pattern_cache.cc（lib 唯一一份），头文件仅声明——避免二进制
// 依赖方各自实例化静态成员出现双实例。
class PatternCache {
 public:
  static PatternCache &GetInstance();

  // 命中返回条目的 shared_ptr 拷贝（条目不可变，调用方无锁只读共享）；未命中时只在本函数
  // 内短暂持有全局锁完成查表和占位，build_fn 在锁外执行。同一 key 的并发首次构建由
  // 该 key 自己的状态协调，只构建一次；不同 key 的构建互不阻塞。空 pattern 集不写缓存——
  // 下次 Run 重新调用 build_fn，与"首次构建失败不写缓存（后续 Run 重试）"的现状失败语义一致。
  // enable_ir_attr_match 为 true 时，在发布前（构建期单线程窗口）完成 pattern 侧 IR 定义恢复，
  // 保证开启 IR 属性匹配的 pass（含 PatternFusionPassV2 子类）拿到的模板已可直接只读匹配。
  std::shared_ptr<const std::vector<PatternUniqPtr>> GetOrBuild(
      const std::string &pass_name, const std::function<std::vector<PatternUniqPtr>()> &build_fn,
      bool enable_ir_attr_match = false);

  // 清空进程级缓存。GELib::Finalize 时调用，释放本初始化周期内缓存的模板图；
  // 在途编译线程持有条目的 shared_ptr 拷贝，清空表不影响它们。
  void Clear();

 private:
  PatternCache() = default;
  ~PatternCache();
  PatternCache(const PatternCache &) = delete;
  PatternCache &operator=(const PatternCache &) = delete;

  std::mutex mtx_;
  // 全局锁只保护本表。value 是每个 key 的构建状态，build_fn 不在全局锁内执行。
  std::unordered_map<std::string, std::shared_ptr<PatternCacheEntry>> cache_;
};
}  // namespace fusion
}  // namespace ge
#endif  // COMPILER_GRAPH_FUSION_PASS_PATTERN_CACHE_H_
