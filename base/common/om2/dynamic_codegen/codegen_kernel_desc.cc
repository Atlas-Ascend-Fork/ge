/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */
#include "common/om2/dynamic_codegen/codegen_kernel_desc.h"
#include "common/om2/dynamic_codegen/plan_emitter.h"
#include <algorithm>
#include <sstream>
#include <type_traits>

namespace gert {
namespace om2 {
bool IsCppIdentifier(std::string_view value) {
  return !value.empty() && !(value[0] >= '0' && value[0] <= '9') &&
         value.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") ==
             std::string_view::npos;
}
namespace {
std::string Literal(const std::variant<bool, int32_t, uint32_t, std::string> &argument) {
  return std::visit(
      [](const auto &value) -> std::string {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same<T, std::string>::value) {
          return "\"" + codegen_detail::EscapeForStringLiteral(value) + "\"";
        } else if constexpr (std::is_same<T, bool>::value) {
          return value ? "true" : "false";
        } else {
          return std::to_string(value) + (std::is_same<T, uint32_t>::value ? "U" : "");
        }
      },
      argument);
}
void Text(std::ostream &key, std::string_view value) {
  key << value.size() << ':' << value;
}
}  // namespace

bool IsValidKernelDesc(const CodegenKernelDesc &desc) {
  return IsCppIdentifier(desc.helper) &&
         (desc.return_policy == KernelReturnPolicy::kNormalize || desc.return_policy == KernelReturnPolicy::kForward ||
          desc.return_policy == KernelReturnPolicy::kVoid) &&
         (desc.requirements.size == 0U || desc.requirements.data != nullptr) &&
         std::none_of(desc.chains.begin(), desc.chains.end(), [](uint32_t id) { return id == UINT32_MAX; }) &&
         (!desc.pass_chains_as_pairs || desc.chains.size() % 2U == 0U);
}
bool KernelNeedsSelf(const CodegenKernelDesc &desc) {
  return desc.needs_runtime || desc.needs_padding;
}
std::string KernelCallKey(const CodegenKernelDesc &desc) {
  std::ostringstream key;
  Text(key, desc.helper);
  key << desc.needs_runtime << ':' << desc.needs_padding << ':' << desc.pass_chains_as_pairs << ':'
      << desc.chains.size() << ':' << desc.const_args.size() << ':';
  for (const auto &value : desc.const_args) {
    key << value.index() << ':';
    std::visit(
        [&](const auto &item) {
          using T = std::decay_t<decltype(item)>;
          if constexpr (std::is_same<T, std::string>::value) {
            Text(key, item);
          } else {
            key << item << ':';
          }
        },
        value);
  }
  return key.str();
}
std::string RenderKernelCall(const CodegenKernelDesc &desc, const std::vector<std::string> &chains) {
  if (!IsValidKernelDesc(desc) || chains.size() != desc.chains.size() ||
      std::any_of(chains.begin(), chains.end(), [](const auto &value) { return value.empty(); })) {
    return {};
  }
  std::string call = desc.helper + '(';
  std::string_view separator;
  const auto append = [&](std::string_view argument) {
    call += separator;
    call += argument;
    separator = ", ";
  };
  if (desc.needs_runtime) {
    append("self->runtime_");
  }
  if (desc.pass_chains_as_pairs) {
    std::string pairs = "{";
    for (size_t i = 0U; i < chains.size(); i += 2U) {
      pairs += (i == 0U ? "" : ", ") + std::string("{&") + chains[i] + ", &" + chains[i + 1U] + "}";
    }
    append(pairs + "}");
  } else {
    for (const auto &chain : chains) {
      append(chain);
    }
  }
  if (desc.needs_padding) {
    append("self->tensor_padding_size_");
  }
  for (const auto &value : desc.const_args) {
    append(Literal(value));
  }
  call += ')';
  switch (desc.return_policy) {
    case KernelReturnPolicy::kForward:
      return "    return EncodeBoundOpStatus(" + call + ");\n";
    case KernelReturnPolicy::kVoid:
      return "    " + call + ";\n";
    case KernelReturnPolicy::kNormalize:
      return "    if (" + call + " != kOk) { return static_cast<ge::graphStatus>(kFailed); }\n";
  }
  return {};
}
}  // namespace om2
}  // namespace gert
