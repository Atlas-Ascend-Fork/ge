/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "common/om2/dynamic_codegen/makefile_emitter.h"
#include "common/om2/dynamic_codegen/runtime_source_emitter.h"
#include "om2_dynamic_asset_metadata.h"

namespace gert {
namespace om2 {
namespace {
constexpr char kMakefilePreamble[] = R"(CANN_ROOT ?= $(ASCEND_HOME_PATH)
USE_STUB_LIB ?= 1
# A recursive make inherits its jobserver. At top level honor environment job flags too.
ifeq ($(MAKELEVEL),0)
ifeq ($(filter -j% --jobs% --jobserver%,$(MAKEFLAGS) $(shell printenv MAKEFLAGS)),)
MAKEFLAGS += -j$(shell nproc)
endif
endif

ifeq ($(origin CXX),default)
CXX := c++
endif
CXX ?= c++

)";

std::string EmitDynamicMakefileRules(size_t runtime_count) {
  std::string rules = "$(word 1,$(OBJ_FILES)): $(MODEL_SOURCE) $(HDR_FILES)\n";
  for (size_t i = 0U; i < runtime_count; ++i) {
    rules += "$(word " + std::to_string(i + 2U) + ",$(OBJ_FILES)): $(word " + std::to_string(i + 1U) +
             ",$(RUNTIME_SOURCE)) $(HDR_FILES)\n";
  }
  return rules;
}
std::string EmitMakefile(const std::string &model, std::string_view source, const std::vector<std::string> &headers) {
  return std::string(kMakefilePreamble) + "TARGET := lib" + EscapeDynamicMakePath(model) + "_program_body.so\n" +
         EmitDynamicMakefileVariables(source, headers, kDynamicRuntimeSourceMetadata) +
         R"(
LOCAL_INCLUDES := $(if $(HDR_FILES),-iquote .)
# The first five objects own the execution hot paths. Only the appended Load units use -Os.
OM2_LOAD_OBJECTS := $(wordlist 6,$(words $(OBJ_FILES)),$(OBJ_FILES))
# Preserve explicit debugging; otherwise apply the per-unit Release policy last.
OM2_REQUESTED_OPT := $(lastword $(filter -O%,$(CXXFLAGS)))
OM2_TU_OPT = $(if $(filter -O0 -Og,$(OM2_REQUESTED_OPT)),$(OM2_REQUESTED_OPT),$(if $(filter $@,$(OM2_LOAD_OBJECTS)),-Os,-O2))

ifndef CPPFLAGS
CPPFLAGS := \
  -I$(CANN_ROOT)/include \
  -I$(CANN_ROOT)/pkg_inc \
  -I$(CANN_ROOT)/pkg_inc/base \
  -I$(CANN_ROOT)/pkg_inc/runtime \
  -I$(CANN_ROOT)/pkg_inc/profiling \
  -I"$(CURDIR)/include"
endif

ifndef CXXFLAGS
CXXFLAGS := -std=c++17 -D_GLIBCXX_USE_CXX11_ABI=0 -O2 -fPIC -fvisibility=hidden
endif

ifeq ($(USE_STUB_LIB),1)
LIB_PATH ?= $(CANN_ROOT)/devlib
else
LIB_PATH ?= $(CANN_ROOT)/lib64
endif

ifndef LDFLAGS
LDFLAGS := -shared -L$(LIB_PATH) -L$(CANN_ROOT)/lib64 -Wl,--no-as-needed
endif
ifndef LDLIBS
LDLIBS := -lge_runner_v2 -lgert -lregister -lopp_registry -lmetadef -lacl_rt -lc_sec -Wl,--as-needed
endif

.PHONY: all clean

all: $(TARGET)

# Keep private template instantiations local even when CXXFLAGS omits -fvisibility=hidden.
)" + EmitDynamicMakefileRules(kDynamicRuntimeSourceMetadata.size()) +
         R"(
$(OBJ_FILES):
	@$(CXX) $(LOCAL_INCLUDES) $(CPPFLAGS) -fvisibility-inlines-hidden $(CXXFLAGS) $(OM2_TU_OPT) $(if $(filter $@,$(OM2_LOAD_OBJECTS)),-fvisibility=hidden) -x c++ -c "$<" -o "$@"

$(TARGET): $(OBJ_FILES)
	@$(CXX) $(CPPFLAGS) $(CXXFLAGS) -x none -o "$@" $(OBJ_FILES) $(LDFLAGS) $(LDLIBS)

clean:
	@rm -f $(TARGET) $(OBJ_FILES)
)";
}
}  // namespace
std::string EmitDynamicMakefile(const std::string &model, const GeneratedProgramSources &sources) {
  std::string_view model_source;
  std::vector<std::string> headers;
  size_t runtime_count = 0U;
  for (const auto &file : sources.Files()) {
    if (file.role == GeneratedFileRole::kModelSource) {
      if (!model_source.empty()) {
        return {};
      }
      model_source = file.path;
    } else if (file.role == GeneratedFileRole::kRuntimeSource) {
      if (runtime_count >= kDynamicRuntimeSourceMetadata.size() ||
          file.path != kDynamicRuntimeSourceMetadata[runtime_count].first) {
        return {};
      }
      ++runtime_count;
    } else if (file.role == GeneratedFileRole::kHeader) {
      headers.push_back(file.path);
    }
  }
  if (model_source.empty() || runtime_count != kDynamicRuntimeSourceMetadata.size()) {
    return {};
  }
  return EmitMakefile(model, model_source, headers);
}
}  // namespace om2
}  // namespace gert
