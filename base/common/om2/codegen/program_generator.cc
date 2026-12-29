/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "program_generator.h"
#include <map>
#include <string_view>
#include "common/helper/om2/om2_utils.h"
#include "common/om2/codegen/ast/ast_nodes.h"
#include "common/om2/codegen/emitter/cpp_emitter.h"
#include "common/om2/codegen/file_code_generator/args_manager_file_code_generator.h"
#include "common/om2/codegen/file_code_generator/interface_file_code_generator.h"
#include "common/om2/codegen/file_code_generator/kernel_reg_file_code_generator.h"
#include "common/om2/codegen/file_code_generator/load_and_run_file_code_generator.h"
#include "common/om2/codegen/file_code_generator/resources_file_code_generator.h"
#include "common/om2/codegen/file_code_generator/var_mgr_file_code_generator.h"
#include "common/om2/codegen/om2_codegen_utils.h"
#include "framework/common/debug/ge_log.h"

namespace ge {
std::string_view GetOm2ModelApiHeader();

namespace {
Status EmitFile(const GeneratedFileIndex file_index, const AstNode *unit, Om2CodePrinter &code_printer) {
  GE_ASSERT_TRUE(unit != nullptr, "[OM2] Program %zu AST is null.", static_cast<size_t>(file_index));
  CppEmitter emitter;
  std::string code_content;
  GE_ASSERT_SUCCESS(unit->Accept(emitter, code_content), "[OM2] Program %zu code generation failed.",
                    static_cast<size_t>(file_index));
  // atc 通过 /proc/self/fd/N 传递源码给编译器，导致 __FILE__ 展开为 fd 路径。
  // 插入 #line 指令强制 __FILE__ 为正确的文件名。
  const std::string &file_name = code_printer.GetFileName(file_index);
  constexpr char kCppExt[] = ".cpp";
  if (file_name.size() >= sizeof(kCppExt) - 1 &&
      file_name.compare(file_name.size() - (sizeof(kCppExt) - 1), sizeof(kCppExt) - 1, kCppExt) == 0) {
    code_content = "#line 1 \"" + file_name + "\"\n" + code_content;
  }
  code_printer.AddContent(file_index, code_content);
  return SUCCESS;
}
}  // namespace

Status ProgramGenerator::GenerateProgram(Om2CodePrinter &code_printer) {
  GE_ASSERT_SUCCESS(GenerateKernelRegSource(code_printer));
  GE_ASSERT_SUCCESS(GenerateModelApiHeader(code_printer));
  GE_ASSERT_SUCCESS(GenerateInterfaceHeader(code_printer));
  GE_ASSERT_SUCCESS(GenerateResourcesSource(code_printer));
  GE_ASSERT_SUCCESS(GenerateLoadAndRunSource(code_printer));
  GE_ASSERT_SUCCESS(GenerateArgsManagerSource(code_printer));
  GE_ASSERT_SUCCESS(GenerateVarMgrSource(code_printer));
  GE_ASSERT_SUCCESS(GenerateMakeFile(code_printer));
  return SUCCESS;
}

Status ProgramGenerator::GenerateVarMgrSource(Om2CodePrinter &code_printer) {
  VarMgrFileCodeGenerator generator(ast_, codegen_model_.artifact_name, codegen_model_.var_fixup);
  if (!generator.HasVariables()) {
    // 无变量的模型不生成该文件。不会留下悬空引用：resources.cpp 同判据不发射 var_mgr 入口声明
    // 与变量准备段，Makefile 的 SRC_FILES 由 has_var_mgr_file_ 保持 false 而自动省略，产物列表按
    // file_name.empty() 跳过。转换部分与本文件同生共死，故不存在"只少一半"的中间状态。
    return SUCCESS;
  }
  const std::string file_name = codegen_model_.artifact_name + "_var_mgr.cpp";
  // 先构建再注册：内嵌单元缺失、或转换链里有未注册的格式对时直接失败，
  // 不留一个已注册却无内容的文件
  DeclNode *file = nullptr;
  GE_CHK_STATUS_RET(generator.BuildFile(file), "Failed to build %s.", file_name.c_str());
  // 不在 InitDefaultFileInfo 注册：该函数无条件注册全部既有文件，
  // 改由此处按需注册，未注册时 GetOutputFiles 按 file_name.empty() 自动跳过
  code_printer.SetFileInfo(GeneratedFileIndex::kVarMgrFile, file_name);
  // atc 经 /proc/self/fd/N 传源码给编译器，__FILE__ 会展开为 fd 路径，EmitFile 内插 #line 纠正
  GE_ASSERT_SUCCESS(EmitFile(GeneratedFileIndex::kVarMgrFile, file, code_printer));
  has_var_mgr_file_ = true;
  GELOGI("[OM2] Model %s var_mgr source is generated, %zu entries.", codegen_model_.artifact_name.c_str(),
         codegen_model_.var_fixup.entries.size());
  return SUCCESS;
}

Status ProgramGenerator::GenerateModelApiHeader(Om2CodePrinter &code_printer) const {
  code_printer.AddContent(GeneratedFileIndex::kModelApiHeaderFile, std::string(GetOm2ModelApiHeader()));
  return SUCCESS;
}

std::vector<DeclNode *> ProgramGenerator::BuildInterfaceHeaderIncludes() const {
  return {
      ast_.Include("cstddef", IncludeDecl::Kind::kAngle),
      ast_.Include("vector", IncludeDecl::Kind::kAngle),
      ast_.Include("map", IncludeDecl::Kind::kAngle),
      ast_.Include("unordered_map", IncludeDecl::Kind::kAngle),
      ast_.Include("functional", IncludeDecl::Kind::kAngle),
      ast_.Include("cstdint", IncludeDecl::Kind::kAngle),
      ast_.Include("type_traits", IncludeDecl::Kind::kAngle),
      ast_.Include("array", IncludeDecl::Kind::kAngle),
      ast_.Include("memory", IncludeDecl::Kind::kAngle),
      ast_.Include("acl/acl.h"),
      ast_.Include("acl/acl_base.h"),
      ast_.Include("exe_graph/runtime/runtime_tensor.h"),
      ast_.Include("rt_external.h"),
      ast_.Include("dlog_pub.h", IncludeDecl::Kind::kQuote),
      ast_.Include("sys/syscall.h", IncludeDecl::Kind::kAngle),
      ast_.Include("unistd.h", IncludeDecl::Kind::kAngle),
      ast_.Include("cinttypes", IncludeDecl::Kind::kAngle),
  };
}

Status ProgramGenerator::GenerateInterfaceHeader(Om2CodePrinter &code_printer) {
  InterfaceFileCodeGenerator interface_handler(ast_);
  auto rt_forward_decls = interface_handler.BuildRtForwardDecls();
  auto file_items = BuildInterfaceHeaderIncludes();
  file_items.push_back(ast_.Include("om2_model_api.h"));
  file_items.push_back(ast_.Space());
  file_items.push_back(ast_.StablePart(StablePartId::kOm2LogMacros, StablePartPlacement::kTranslationUnit));
  file_items.push_back(ast_.StablePart(StablePartId::kInterfaceMacros));
  file_items.push_back(ast_.StablePart(StablePartId::kInterfacePointerHelpers));
  file_items.push_back(ast_.StablePart(StablePartId::kInterfaceInternalTypes));
  file_items.insert(file_items.end(), rt_forward_decls.begin(), rt_forward_decls.end());
  std::vector<DeclNode *> om2_items = {
      ast_.Field("constexpr int32_t", "INPUT_NUM", static_cast<int32_t>(codegen_model_.model_io.input_count)),
      ast_.Field("constexpr int32_t", "OUTPUT_NUM", static_cast<int32_t>(codegen_model_.model_io.output_count)),
      ast_.Field("constexpr size_t", "kModelWorkSize", ast_.ULong(codegen_model_.runtime.total_mem_size)),
      ast_.Field("constexpr size_t", "kModelZeroCopySize", ast_.ULong(codegen_model_.runtime.zero_copy_size)),
  };
  if (EmitHostInputCode(codegen_model_)) {
    // host 输入描述符表的类型与数据：仅在线编译且模型含输入时发射，离线产物不含任何 host 输入内容
    om2_items.push_back(ast_.StablePart(StablePartId::kHostInputTypes, StablePartPlacement::kNamespace));
    om2_items.push_back(interface_handler.BuildHostInputTable(codegen_model_));
  }
  const std::vector<DeclNode *> common_items = {
      interface_handler.BuildAclrtMallocFunction(),
      interface_handler.BuildBinDataInfoStruct(),
      interface_handler.BuildAicpuParamHeadStruct(),
      interface_handler.BuildAicpuSessionInfoStruct(),
      interface_handler.BuildArgsInfoStruct(),
      interface_handler.BuildTfAiCpuExInfoStruct(),
      interface_handler.BuildArgsRefreshInfoStruct(),
      ast_.StablePart(StablePartId::kScopeGuard, StablePartPlacement::kNamespace),
  };
  (void)om2_items.insert(om2_items.end(), common_items.begin(), common_items.end());
  // Custom Task Callback 私有参数区：仅在模型含 Callback 任务时发射 ReservedSegmentRuntime 与
  // Om2ArgsTable 的 reserved 成员/方法，保证不含 Callback 的模型生成结果逐字节不变。
  const bool has_reserved = codegen_model_.args_table.has_reserved_args_table;
  if (has_reserved) {
    om2_items.push_back(interface_handler.BuildReservedSegmentRuntimeStruct());
  }
  om2_items.push_back(interface_handler.BuildOm2ArgsTableClass(has_reserved));
  om2_items.push_back(ast_.StablePart(StablePartId::kOpDefStructs, StablePartPlacement::kNamespace));
  if (!codegen_model_.runtime.hccl_follow_stream_counts.empty()) {
    om2_items.push_back(interface_handler.BuildHcclFollowStreamCountMap(codegen_model_));
  }
  om2_items.push_back(interface_handler.BuildOm2ModelClass(codegen_model_));
  file_items.push_back(ast_.Namespace("om2", om2_items));
  auto *translation_unit = ast_.File(file_items);
  GE_ASSERT_SUCCESS(EmitFile(GeneratedFileIndex::kInterfaceHeaderFile, translation_unit, code_printer));
  return SUCCESS;
}

Status ProgramGenerator::GenerateResourcesSource(Om2CodePrinter &code_printer) {
  ResourcesFileCodeGenerator resources_handler(ast_);
  std::vector<DeclNode *> resources_items = {
      resources_handler.BuildOm2ModelConstructor(codegen_model_),
      resources_handler.BuildOm2ModelDestructor(),
      resources_handler.BuildInitResourcesMethod(codegen_model_, task_code_builder_list_),
      resources_handler.BuildReleaseResourcesMethod(codegen_model_),
      resources_handler.BuildGetStreamListMethod(),
  };
  if (!codegen_model_.runtime.ts_block_sizes.empty()) {
    // TS 内存块大小表放在资源文件的最前面。不含 TS 内存块的模型不生成，因为空的常量数组不合法。
    resources_items.insert(resources_items.begin(), resources_handler.BuildTsMemBlockSizesDecl(codegen_model_.runtime));
  }
  const bool emit_host_input_code = EmitHostInputCode(codegen_model_);
  if (emit_host_input_code) {
    resources_items.push_back(ast_.StablePart(StablePartId::kInputMergeResources, StablePartPlacement::kNamespace));
  }
  if (codegen_model_.runtime.has_label_switch) {
    resources_items.push_back(ast_.StablePart(StablePartId::kCreateLabelListForLabelSwitch));
  }
  if (codegen_model_.runtime.has_label_goto) {
    resources_items.push_back(ast_.StablePart(StablePartId::kCreateLabelListForLabelGotoEx));
  }
  std::vector<DeclNode *> file_items = {
      ast_.Include(codegen_model_.artifact_name + "_internal.h"),
      ast_.Space(),
  };
  if (emit_host_input_code) {
    // InitInputMergeBuffers 以 memset_s 清零 pinned 暂存
    file_items.push_back(ast_.Include("securec.h"));
  }
  if (HasVariables(codegen_model_.var_fixup)) {
    // var_mgr.cpp 是独立编译单元，其两个入口不进 _internal.h，故在此声明。
    // 无变量时那个文件不生成，声明与 InitResources 里的调用点按同一判据一并裁掉，
    // 产物内不留任何 gert::var_mgr 痕迹。
    file_items.push_back(ast_.StablePart(StablePartId::kVarMgrDecls));
    file_items.push_back(ast_.Space());
  }
  file_items.push_back(ast_.Namespace("om2", resources_items));
  auto *translation_unit = ast_.File(file_items);
  GE_ASSERT_SUCCESS(EmitFile(GeneratedFileIndex::kResourcesFile, translation_unit, code_printer));
  GELOGD("[OM2] Interface header file code is generated.");
  return SUCCESS;
}

Status ProgramGenerator::GenerateArgsManagerSource(Om2CodePrinter &code_printer) {
  ArgsManagerFileCodeGenerator args_manager_handler(ast_);
  std::vector<DeclNode *> args_manager_items = {
      args_manager_handler.BuildInitMethod(codegen_model_),
      args_manager_handler.BuildDestructor(),
      args_manager_handler.BuildGetArgsInfoMethod(),
      args_manager_handler.BuildGetDevArgAddrMethod(),
      args_manager_handler.BuildGetHostArgAddrMethod(),
      args_manager_handler.BuildRefreshMapFeatureMethod(),
      args_manager_handler.BuildUpdateHostArgsMethod(),
      args_manager_handler.BuildResolveActiveBasesMethod(),
      args_manager_handler.BuildResolveActiveSrcMethod(),
      args_manager_handler.BuildCopyArgsToDeviceMethod(codegen_model_),
  };
  // Custom Task Callback 私有参数区的 bump 分配入口，仅在模型含 Callback 任务时生成，
  // 与内部头中 Om2ArgsTable 的方法声明同判据。
  if (codegen_model_.args_table.has_reserved_args_table) {
    args_manager_items.push_back(args_manager_handler.BuildAllocateArgsBufferMethod());
  }
  auto *translation_unit = ast_.File({
      ast_.Include(codegen_model_.artifact_name + "_internal.h"),
      ast_.Include("securec.h"),
      ast_.Space(),
      ast_.Namespace("om2", args_manager_items),
  });
  GE_ASSERT_SUCCESS(EmitFile(GeneratedFileIndex::kArgsManagerFile, translation_unit, code_printer));
  GELOGD("[OM2] Args Manager source file code is generated.");
  return SUCCESS;
}

Status ProgramGenerator::GenerateKernelRegSource(Om2CodePrinter &code_printer) {
  KernelRegFileCodeGenerator kernel_reg_handler(ast_);
  std::vector<DeclNode *> anonymous_items = {
      ast_.Field("constexpr uint32_t", "kMaxJsonFileLen", ast_.UInt(512)),
      kernel_reg_handler.BuildBinaryBufferStruct(),
      kernel_reg_handler.BuildAicoreRegisterInfoStruct(),
      kernel_reg_handler.BuildAicpuRegisterInfoStruct(),
      kernel_reg_handler.BuildCustAicpuRegisterInfoStruct(),
      ast_.StablePart(StablePartId::kReadBinaryFileToBuffer, StablePartPlacement::kNamespace),
      ast_.StablePart(StablePartId::kGenerateJsonFile, StablePartPlacement::kNamespace),
      kernel_reg_handler.BuildAssembleAicpuLoadOptions(),
      kernel_reg_handler.BuildRegisterAicoreKernel(),
      kernel_reg_handler.BuildRegisterAicpuKernel(),
      kernel_reg_handler.BuildRegisterCustAicpuKernel(),
  };
  auto *translation_unit = ast_.File({
      ast_.Include(codegen_model_.artifact_name + "_internal.h"),
      ast_.Include("chrono", IncludeDecl::Kind::kAngle),
      ast_.Include("fstream", IncludeDecl::Kind::kAngle),
      ast_.Include("securec.h"),
      ast_.Namespace("om2",
                     {
                         ast_.Namespace("", anonymous_items),
                         kernel_reg_handler.BuildRegisterKernels(codegen_model_),
                     }),
  });
  GE_ASSERT_SUCCESS(EmitFile(GeneratedFileIndex::kKernelRegistryFile, translation_unit, code_printer));
  GELOGD("[OM2] Kernel Reg source file code is generated.");
  return SUCCESS;
}

Status ProgramGenerator::GenerateLoadAndRunSource(Om2CodePrinter &code_printer) {
  LoadAndRunFileCodeGenerator load_and_run_handler(ast_);
  load_and_run_handler.SetCustomCodegenNeeds(custom_needs_);
  load_and_run_handler.SetHasReservedArgsTable(codegen_model_.args_table.has_reserved_args_table);
  auto anonymous_items = load_and_run_handler.BuildAnonymousNamespaceItems(codegen_model_, task_code_builder_list_);
  // 插入顺序与最终排列相反（均插在 begin）：目标排列为
  // [kLoadAndRunDumpHelpers, kCustomTaskHelpers, kCustomTaskStateTypes, kAllocateOm2ArgsBuffer, ...]，
  // 故须按 AllocBuffer → StateTypes → Helpers 的顺序插入。StateTypes 必须落在 kCustomTaskHelpers
  // 之后：CustomTaskState 按值持有 CustKernelContextHolder 并持 unique_ptr<SinkOnlyAllocator>。
  const bool has_reserved = codegen_model_.args_table.has_reserved_args_table;
  // Eager 支撑段及其配套（include/Factory 段/链接库）的生成条件
  const bool needs_custom_base = custom_needs_.has_eager_task || custom_needs_.has_portable_state;
  // 回调式自定义算子配套（持久状态类型/参数分配桥/update_args_context/逐轮更新方法）
  const bool needs_custom_callback = custom_needs_.has_callback_task;
  if (needs_custom_callback && has_reserved) {
    (void)anonymous_items.insert(anonymous_items.begin(), ast_.StablePart(StablePartId::kAllocateOm2ArgsBuffer,
                                                                          StablePartPlacement::kNamespace));
    (void)anonymous_items.insert(anonymous_items.begin(),
                                 ast_.StablePart(StablePartId::kCustomTaskStateTypes, StablePartPlacement::kNamespace));
  }
  if (needs_custom_base) {
    (void)anonymous_items.insert(anonymous_items.begin(),
                                 ast_.StablePart(StablePartId::kCustomTaskHelpers, StablePartPlacement::kNamespace));
  }
  (void)anonymous_items.insert(anonymous_items.begin(),
                               ast_.StablePart(StablePartId::kLoadAndRunDumpHelpers, StablePartPlacement::kNamespace));
  anonymous_items.push_back(load_and_run_handler.BuildOpDefTable(codegen_model_, task_code_builder_list_));
  std::vector<DeclNode *> body_items = {ast_.Include(codegen_model_.artifact_name + "_internal.h"),
                                        ast_.Include("mmpa/mmpa_api.h"), ast_.Include("securec.h")};
  if (needs_custom_base) {
    (void)body_items.emplace_back(ast_.Include("graph/custom_op.h"));
    (void)body_items.emplace_back(ast_.Include("exe_graph/runtime/gert_mem_allocator.h"));
  }
  (void)body_items.emplace_back(ast_.Space());
  if (needs_custom_base) {
    (void)body_items.emplace_back(ast_.Namespace(
        "ge", {ast_.StablePart(StablePartId::kCreateClassCustomOpFactory, StablePartPlacement::kNamespace)}));
    (void)body_items.emplace_back(ast_.Space());
  }
  if (needs_custom_callback && has_reserved) {
    (void)body_items.emplace_back(ast_.Include("exe_graph/runtime/update_args_context.h"));
    (void)body_items.emplace_back(ast_.Space());
  }
  std::vector<DeclNode *> om2_method_items = {
      ast_.Namespace("", anonymous_items),
      load_and_run_handler.BuildGetRtModelHandleMethod(),
      load_and_run_handler.BuildRefreshFeatureMapMethod(codegen_model_),
      load_and_run_handler.BuildLoadMethod(codegen_model_, task_code_builder_list_),
      load_and_run_handler.BuildRunAsyncMethod(codegen_model_),
      load_and_run_handler.BuildRunMethod(codegen_model_),
  };
  if (EmitHostInputCode(codegen_model_)) {
    om2_method_items.push_back(ast_.StablePart(StablePartId::kProcessHostInputs, StablePartPlacement::kNamespace));
  }
  if (needs_custom_callback && has_reserved) {
    // 发射 host 输入消化代码的产物让回调自定义算子与其他算子共用 host 输入的设备槽位地址，其余产物保持原文本。
    om2_method_items.push_back(ast_.StablePart(EmitHostInputCode(codegen_model_)
                                                   ? StablePartId::kUpdateCustomOpHostArgsWithHostInput
                                                   : StablePartId::kUpdateCustomOpHostArgs,
                                               StablePartPlacement::kNamespace));
  }
  (void)body_items.emplace_back(ast_.Namespace("om2", om2_method_items));
  // GertModelLoad：发射 host 输入消化代码的产物读取 load options 中的合并阈值，其余产物保持原文本。
  // 两个 GertModelLoad 文本末尾不带空行，与后续部件之间的空行由发射器在相邻顶层声明间补齐。
  (void)body_items.emplace_back(ast_.StablePart(
      EmitHostInputCode(codegen_model_) ? StablePartId::kGertModelLoadApiOnline : StablePartId::kGertModelLoadApi));
  (void)body_items.emplace_back(ast_.StablePart(StablePartId::kLoadAndRunExternalApis));
  (void)body_items.emplace_back(ast_.ExternBlock("C", load_and_run_handler.BuildQueryResourceApis(codegen_model_)));
  auto *translation_unit = ast_.File(body_items);
  GE_ASSERT_SUCCESS(EmitFile(GeneratedFileIndex::kLoadingAndRunningFile, translation_unit, code_printer));
  GELOGD("[OM2] Load and run source file code is generated.");
  return SUCCESS;
}

MakefileParams ProgramGenerator::ResolveMakefileParams(const std::map<std::string, std::string> &build_configs) const {
  MakefileParams params;
  params.cxx = Om2Utils::GetBuildConfigValue(build_configs, "CXX", "c++");
  params.cppflags = Om2Utils::GetBuildConfigValue(build_configs, "CPPFLAGS", R"(\
  -I$(CANN_ROOT)/include \
  -I$(CANN_ROOT)/include/external \
  -I$(CANN_ROOT)/pkg_inc \
  -I$(CANN_ROOT)/pkg_inc/base \
  -I$(CANN_ROOT)/pkg_inc/runtime \
  -I$(CURDIR)/include)");
  params.cxxflags = Om2Utils::GetBuildConfigValue(build_configs, "CXXFLAGS",
                                                  "-std=c++17 -O2 -fPIC -fstack-protector-all -D_FORTIFY_SOURCE=2");
  params.ldflags = Om2Utils::GetBuildConfigValue(build_configs, "LDFLAGS",
                                                 "-shared -L$(LIB_PATH) -Wl,--no-as-needed -Wl,-z,relro -Wl,-z,now "
                                                 "-Wl,-z,noexecstack -s");
  params.ldlibs = Om2Utils::GetBuildConfigValue(build_configs, "LDLIBS", "-lacl_rt -Wl,--as-needed");
  params.lib_path = Om2Utils::GetBuildConfigValue(build_configs, "LIB_PATH", "");
  return params;
}

std::string ProgramGenerator::BuildMakefileContent(const MakefileParams &params) const {
  const std::string &artifact_name = codegen_model_.artifact_name;
  const std::string lib_name = artifact_name + "_om2";
  // 磁盘 Makefile 的 SRC_FILES 是硬编码的，须与实际产物集合一致，否则用户离线重编会缺文件
  const std::string var_mgr_src = has_var_mgr_file_ ? (" " + artifact_name + "_var_mgr.cpp") : "";
  const std::string cross_lib_path_line = params.lib_path.empty() ? "" : ("LIB_PATH ?= " + params.lib_path + "\n\n");
  return R"(CANN_ROOT ?= $(ASCEND_HOME_PATH)
USE_STUB_LIB ?= 1
MAKEFLAGS += -j$(shell nproc)

ifeq ($(origin CXX),default)
CXX := )" +
         params.cxx + R"(
endif
CXX ?= )" +
         params.cxx + R"(

TARGET := ../lib)" +
         lib_name + R"(.so
SRC_FILES := )" +
         artifact_name + R"(_resources.cpp )" + artifact_name + R"(_kernel_reg.cpp )" + artifact_name +
         R"(_load_and_run.cpp )" + artifact_name + R"(_args_manager.cpp)" + var_mgr_src + R"(

ifndef CPPFLAGS
CPPFLAGS := )" +
         params.cppflags + R"(
endif

ifndef CXXFLAGS
CXXFLAGS := )" +
         params.cxxflags + R"(
endif

)" + cross_lib_path_line +
         R"(ifeq ($(USE_STUB_LIB),1)
LIB_PATH ?= $(CANN_ROOT)/devlib
else
LIB_PATH ?= $(CANN_ROOT)/lib64
endif

ifndef LDFLAGS
LDFLAGS := )" +
         params.ldflags + R"(
endif
ifndef LDLIBS
LDLIBS := )" +
         params.ldlibs + R"(
endif

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SRC_FILES)
	@$(CXX) $(CPPFLAGS) $(CXXFLAGS) -o $@ $^ $(LDFLAGS) $(LDLIBS)

  clean:
	@rm -f $(TARGET)
)";
}

Status ProgramGenerator::GenerateMakeFile(Om2CodePrinter &code_printer) const {
  std::map<std::string, std::string> build_configs;
  GE_ASSERT_SUCCESS(Om2Utils::GetCrossBuildConfigs(build_configs));

  const MakefileParams params = ResolveMakefileParams(build_configs);

  const std::string makefile_content = BuildMakefileContent(params);
  code_printer.AddContent(GeneratedFileIndex::kCMakeListsFile, makefile_content + "\n");
  GELOGD("[OM2] Makefile code is generated.");
  return SUCCESS;
}
}  // namespace ge
