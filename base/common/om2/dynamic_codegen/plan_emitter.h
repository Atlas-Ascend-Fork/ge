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
#include "common/om2/dynamic_codegen/program_codegen_model.h"
#include "common/om2/dynamic_codegen/runtime_source_emitter.h"

namespace gert {
namespace om2 {
namespace codegen_detail {

class PlanArrays {
 public:
  std::string Declare(const char *type, const std::string &values) {
    const auto symbol = "kPlanArray" + std::to_string(next_++);
    out_.append("const ").append(type).append(" ").append(symbol).append("[] = {");
    out_.append(values).append("};\n");
    return symbol;
  }

  std::string Ref(const char *type, const std::string &values, const size_t count) {
    if (count == 0U) {
      return "{nullptr, 0U}";
    }
    return "{" + Declare(type, values) + ", " + std::to_string(count) + "U}";
  }

  std::string DeclareLeaf(const char *type, std::string values, size_t count) {
    if (count == 0U) {
      return "nullptr";
    }
    const auto inserted = leaves_.try_emplace(LeafKey{count, type, std::move(values)});
    if (inserted.second) {
      inserted.first->second = Declare(type, inserted.first->first.values);
    }
    return inserted.first->second;
  }

  std::string LeafRef(const char *type, std::string values, size_t count) {
    return "{" + DeclareLeaf(type, std::move(values), count) + ", " + std::to_string(count) + "U}";
  }

  const std::string &Source() const {
    return out_;
  }

 private:
  struct LeafKey {
    size_t count;
    std::string type;
    std::string values;
    bool operator<(const LeafKey &other) const {
      if (count != other.count) {
        return count < other.count;
      }
      if (values.size() != other.values.size()) {
        return values.size() < other.values.size();
      }
      const auto order = type.compare(other.type);
      return order != 0 ? order < 0 : values < other.values;
    }
  };
  std::map<LeafKey, std::string> leaves_;
  size_t next_ = 0U;
  std::string out_;
};

std::string EscapeForStringLiteral(const std::string &value);

std::string EmitWrappedStringLiteral(const std::string &value, const std::string &continuation_indent);

void EmitStructuredResources(const DynamicProgramModel &program_model, const std::vector<uint32_t> &model_input_chains,
                             const std::vector<uint32_t> &model_output_chains, std::string &metadata_initializer,
                             PlanArrays &arrays);

std::string EmitCustomConstChainRef(const DynamicProgramModel &program_model, PlanArrays &arrays,
                                    RuntimeSourceRequirements &source_features);

ge::graphStatus CollectHostTensorBindings(const DynamicProgramModel &program_model,
                                          std::vector<HostTensorBindingCodegenInfo> &bindings);

std::string EmitProgramInitializer(const DynamicProgramModel &model, std::ostringstream &source);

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

std::string EmitExecConstTable(const DynamicProgramModel &model);

std::string EmitLoadOutputInit(const DynamicProgramModel &model, std::string &view, std::string &initializers);

}  // namespace codegen_detail
}  // namespace om2
}  // namespace gert
#endif
