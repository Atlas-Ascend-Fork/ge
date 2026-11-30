/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef AIR_CXX_BASE_COMMON_OM2_DYNAMIC_CODEGEN_INFO_COLLECT_SPECIAL_KERNEL_RULES_H_
#define AIR_CXX_BASE_COMMON_OM2_DYNAMIC_CODEGEN_INFO_COLLECT_SPECIAL_KERNEL_RULES_H_

#include <string_view>

#include "program_info.h"

namespace ge {
class FastNode;
}  // namespace ge

namespace gert {
namespace om2 {
struct SpecialFeedBinding {
  ChainBindingKind kind;
  ChainBindingPhase phase;
};

const SpecialFeedBinding *FindSpecialFeedBinding(std::string_view kernel_type, size_t port);
ChainBindingKind FindConstResourceBinding(std::string_view kernel_type, size_t port);

class ChainNormalizer;

enum class BuiltinConstRestorer { kNone, kDavinciModel, kWeightOffset, kAicpuHostFunction };
BuiltinConstRestorer FindBuiltinConstRestorer(std::string_view kernel_type, size_t input_count, size_t &port);

ConstObjectKind FindBuiltinConstObjectKind(std::string_view type, size_t port, size_t input_count, size_t output_count,
                                           bool symbolic = false);
void ClassifyBuiltinConstInputs(const ge::FastNode &node, const ChainNormalizer &normalizer,
                                const std::vector<uint32_t> &inputs, KernelProgramInfo &info);
}  // namespace om2
}  // namespace gert

#endif  // AIR_CXX_BASE_COMMON_OM2_DYNAMIC_CODEGEN_INFO_COLLECT_SPECIAL_KERNEL_RULES_H_
