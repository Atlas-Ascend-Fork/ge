/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef BASE_COMMON_OM2_DYNAMIC_CODEGEN_CODEGEN_KERNEL_DESC_H_
#define BASE_COMMON_OM2_DYNAMIC_CODEGEN_CODEGEN_KERNEL_DESC_H_

#include <cstddef>
#include <cstdint>
#include <variant>
#include <string>
#include <string_view>
#include <vector>

namespace gert {
namespace om2 {
enum class KernelTranslationUnit { kModel, kRuntime };
enum class KernelReturnPolicy { kNormalize, kForward, kVoid };

// Source actions describe dependencies, never kernel categories. Builders borrow
// static arrays; model collection merges each array once and checks conflicts.
enum class KernelSourceAction { kAsset, kDefine };
struct KernelSourceRequirement {
  KernelSourceAction action;   // Asset selection or runtime macro definition.
  KernelTranslationUnit unit;  // Consumer TU; assets must match the catalog owner.
  std::string_view name;       // Package asset path or macro identifier.
  std::string_view content;    // Macro value; empty for an asset.
};
constexpr KernelSourceRequirement RequireRuntimeAsset(std::string_view path) {
  return {KernelSourceAction::kAsset, KernelTranslationUnit::kRuntime, path, {}};
}
constexpr KernelSourceRequirement RequireModelAsset(std::string_view path) {
  return {KernelSourceAction::kAsset, KernelTranslationUnit::kModel, path, {}};
}
constexpr KernelSourceRequirement RequireRuntimeDefine(std::string_view macro, std::string_view value = "1") {
  return {KernelSourceAction::kDefine, KernelTranslationUnit::kRuntime, macro, value};
}

struct KernelSourceRequirements {
  const KernelSourceRequirement *data = nullptr;  // Borrowed static requirement array.
  size_t size = 0U;                               // Array length; nonzero requires non-null data.
};
template <size_t N>
constexpr KernelSourceRequirements Require(const KernelSourceRequirement (&items)[N]) {
  return {items, N};
}

struct CodegenKernelDesc {
  std::string helper;            // Simple C++ identifier of the built-in helper.
  std::vector<uint32_t> chains;  // Operands in call order, including repeated chain IDs.
  // Trailing constants in call order; types enter the sharing key. Use std::string for text:
  // older libstdc++ may convert a bare const char * to bool.
  std::vector<std::variant<bool, int32_t, uint32_t, std::string>> const_args;
  bool needs_runtime = false;         // Prepend the owning Runtime reference.
  bool needs_padding = false;         // Append calibrated padding after chains and before const_args.
  bool pass_chains_as_pairs = false;  // Pass consecutive chains as source/destination pairs; requires an even count.
  // kNormalize maps failure to ACL_ERROR_FAILURE; kForward preserves the original code; kVoid checks no status.
  KernelReturnPolicy return_policy = KernelReturnPolicy::kNormalize;
  bool fusable = true;                    // Allow this call to join a shared fused body.
  KernelSourceRequirements requirements;  // Static assets and runtime macros needed by this call.
};

bool IsCppIdentifier(std::string_view value);
bool IsValidKernelDesc(const CodegenKernelDesc &desc);
bool KernelNeedsSelf(const CodegenKernelDesc &desc);
std::string KernelCallKey(const CodegenKernelDesc &desc);
std::string RenderKernelCall(const CodegenKernelDesc &desc, const std::vector<std::string> &chains);
}  // namespace om2
}  // namespace gert
#endif
