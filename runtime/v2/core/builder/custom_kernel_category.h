/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef AIR_CXX_RUNTIME_V2_CORE_BUILDER_CUSTOM_KERNEL_CATEGORY_H_
#define AIR_CXX_RUNTIME_V2_CORE_BUILDER_CUSTOM_KERNEL_CATEGORY_H_

#include <array>
#include <string>
#include <utility>
#include <vector>
#include "common/ge_common/string_util.h"
#include "graph/fast_graph/fast_node.h"
#include "graph/fast_graph/gert_graph_attributes.h"
#include "graph/utils/attr_utils.h"

namespace gert {
// 自定义 kernel 可以声明的类别 launch，含义是 kernel 向设备下发任务。
inline constexpr const char *kCustomKernelLaunchCategory = "launch";
// 自定义 kernel 可以声明的全部类别，按线程优先级从高到低排列。
inline constexpr std::array<const char *, 4U> kCustomKernelCategories = {kCustomKernelLaunchCategory, "memory",
                                                                         "tiling", "infer_shape"};

// 图优化早于自定义 kernel 注册，因此根据节点上的动态库路径或执行函数符号识别。
// 任一属性存在就进入自定义 kernel 路径，收集执行计划时会校验两个属性。
inline bool IsCustomKernelNode(const ge::FastNode *const node) {
  const auto *const op_desc = node == nullptr ? nullptr : node->GetOpDescBarePtr();
  return (op_desc != nullptr) && (ge::AttrUtils::HasAttr(op_desc, attr::kCustomKernelSoPath) ||
                                  ge::AttrUtils::HasAttr(op_desc, attr::kCustomRunFuncSymbol));
}

// 把类别声明的字符串切分成单个类别：按英文逗号切分，去掉类别两侧的空白，丢弃空的片段。
// 这里不检查类别能否识别。
inline std::vector<std::string> SplitCustomKernelCategories(const std::string &declared) {
  std::vector<std::string> categories;
  for (auto item : ge::StringUtils::Split(declared, ',')) {
    (void)ge::StringUtils::Trim(item);
    if (!item.empty()) {
      categories.push_back(std::move(item));
    }
  }
  return categories;
}
}  // namespace gert

#endif  // AIR_CXX_RUNTIME_V2_CORE_BUILDER_CUSTOM_KERNEL_CATEGORY_H_
