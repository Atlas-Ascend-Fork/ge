/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef BASE_COMMON_OM2_DYNAMIC_CODEGEN_PLAN_EMITTER_H_
#define BASE_COMMON_OM2_DYNAMIC_CODEGEN_PLAN_EMITTER_H_

#include <sstream>
#include <map>
#include <utility>
#include <tuple>
#include "common/om2/dynamic_codegen/program_codegen_model.h"
#include "common/om2/dynamic_codegen/runtime_source_emitter.h"
#include "common/om2/dynamic_codegen/multithread_schedule_desc.h"

namespace gert {
namespace om2 {
namespace codegen_detail {

// Values contain canonical references returned by this pool, so parents compare their
// complete dependency content as well as their own fields. Ordered full keys preserve
// equality even when two values have the same size or a hash would collide.
class SharedPlanData {
 public:
  std::string Declare(const char *type, const std::string &values, size_t count, bool std_array = false,
                      bool local = false) {
    const Key key{std_array, local, count, type, values};
    const auto found = arrays_.find(key);
    if (found != arrays_.end()) {
      return found->second;
    }
    const auto symbol = "kSharedArray" + std::to_string(arrays_.size());
    auto &source = local ? local_ : moved_;
    if (std_array) {
      source.append("const std::array<").append(type).append(", ").append(std::to_string(count));
      source.append("U> ").append(symbol).append("{{").append(values).append("}};\n");
    } else {
      source.append("const ").append(type).append(" ").append(symbol).append("[] = {");
      source.append(values).append("};\n");
    }
    if (!local) {
      declarations_.append("extern OM2_PRIVATE const ");
      if (std_array) {
        declarations_.append("std::array<").append(type).append(", ").append(std::to_string(count)).append("U> ");
        declarations_.append(symbol).append(";\n");
      } else {
        declarations_.append(type).append(" ").append(symbol).append("[").append(std::to_string(count)).append("U];\n");
      }
    }
    const auto reference = "::om2::shared_data::" + symbol;
    arrays_.emplace(key, reference);
    return reference;
  }

  std::string Ref(const char *type, const std::string &values, size_t count, bool local = false) {
    return count == 0U ? "{nullptr, 0U}"
                       : "{" + Declare(type, values, count, false, local) + ", " + std::to_string(count) + "U}";
  }
  std::string DeclareLeaf(const char *type, const std::string &values, size_t count, bool local = false) {
    return count == 0U ? "nullptr" : Declare(type, values, count, false, local);
  }
  std::string LeafRef(const char *type, const std::string &values, size_t count) {
    return "{" + DeclareLeaf(type, values, count) + ", " + std::to_string(count) + "U}";
  }

  const std::string &Declarations() const {
    return declarations_;
  }
  const std::string &MovedSource() const {
    return moved_;
  }
  const std::string &LocalSource() const {
    return local_;
  }

 private:
  using Key = std::tuple<bool, bool, size_t, std::string, std::string>;
  std::map<Key, std::string> arrays_;
  std::string declarations_;
  std::string moved_;
  std::string local_;
};

using PlanArrays = SharedPlanData;

std::string EscapeForStringLiteral(const std::string &value);

std::string EmitWrappedStringLiteral(const std::string &value, const std::string &continuation_indent);

void EmitStructuredResources(const DynamicProgramModel &program_model, const std::vector<uint32_t> &model_input_chains,
                             const std::vector<uint32_t> &model_output_chains, std::string &metadata_initializer,
                             PlanArrays &arrays);

std::string EmitCustomConstChainRef(const DynamicProgramModel &program_model, PlanArrays &arrays,
                                    RuntimeSourceRequirements &source_features);

ge::graphStatus CollectHostTensorBindings(const DynamicProgramModel &program_model,
                                          std::vector<HostTensorBindingCodegenInfo> &bindings);

std::string EmitProgramInitializer(const DynamicProgramModel &model, SharedPlanData &shared);

std::string EmitMultiThreadScheduleDesc(const MultiThreadScheduleDescStorage &input, PlanArrays &arrays);

struct RuntimeBindingSources {
  std::vector<uint32_t> stream_chains;
  std::vector<uint32_t> external_allocator_chains;
  std::vector<uint32_t> model_desc_chains;
  std::vector<uint32_t> space_registry_chains;
  std::vector<uint32_t> custom_op_registry_chains;
  std::vector<BinaryBindingCodegenInfo> binary_bindings;
  std::vector<uint32_t> outer_weight_mem_chains;
  std::vector<HostTensorBindingCodegenInfo> host_tensor_bindings;
  std::vector<uint32_t> session_id_chains;
  std::vector<uint32_t> notify_chains;
  std::vector<uint32_t> event_chains;
  std::vector<uint32_t> rt_session_chains;
};

std::string EmitRuntimeBindingInitializer(const RuntimeBindingSources &bindings, PlanArrays &arrays);

std::string EmitExecConstTable(const DynamicProgramModel &model, SharedPlanData &shared);

struct OutputInitializerSlots {
  std::map<std::string, uint32_t> symbols;
  std::string functions;
  std::string Source() const;
};
std::string EmitLoadOutputInit(const DynamicProgramModel &model, std::string &view, OutputInitializerSlots &slots,
                               const std::string &name);

}  // namespace codegen_detail
}  // namespace om2
}  // namespace gert
#endif
