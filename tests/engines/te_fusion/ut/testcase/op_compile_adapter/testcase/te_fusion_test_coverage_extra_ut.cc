/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <gtest/gtest.h>
#include <mockcpp/mockcpp.hpp>
#include <mockcpp/ChainingMockHelper.h>
#include <nlohmann/json.hpp>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>
#include "ge_common/ge_common_api_types.h"
#include "graph/compute_graph.h"
#include "graph/ge_local_context.h"
#include "graph/ge_tensor.h"
#include "graph/node.h"
#include "graph/op_desc.h"
#include "graph/tuning_utils.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/utils/attr_utils.h"
#include "graph/utils/graph_utils.h"
#include "assemble_json/te_op_custom_utils.h"
#include "cache/te_cache_utils.h"
#include "common/common_utils.h"
#include "common/compile_result_utils.h"
#include "common/fusion_common.h"
#include "common/tbe_op_info_cache.h"
#include "compile/te_compile_task_cache.h"
#include "inc/te_fusion_util_constants.h"
#include "python_adapter/py_object_utils.h"
#include "python_adapter/py_wrapper.h"
#include "te_llt_utils.h"

#define private public
#define protected public
#include "common/te_context_utils.h"
#include "common/te_file_utils.h"
#include "cache/te_cache_manager.h"
#include "binary/binary_manager.h"
#include "common/ops_deliverable_config_manager.h"
#undef protected
#undef private

using namespace std;
using namespace testing;
using namespace ge;
using namespace te;
using namespace te::fusion;

namespace {
namespace cov_fs = std::filesystem;

class CovTempDirTest : public testing::Test {
 protected:
  void SetUp() override {
    char tmpl[] = "/tmp/te_fusion_cov_ut_XXXXXX";
    char *created = mkdtemp(tmpl);
    ASSERT_NE(created, nullptr);
    root_ = created;
  }

  void TearDown() override {
    if (!root_.empty()) {
      std::error_code error;
      (void)cov_fs::remove_all(root_, error);
    }
  }

  std::string Path(const std::string &name) const {
    return root_ + "/" + name;
  }

  void WriteFile(const std::string &file_path, const std::string &content) const {
    std::error_code error;
    cov_fs::create_directories(cov_fs::path(file_path).parent_path(), error);
    std::ofstream ofs(file_path, std::ios::binary);
    ofs << content;
  }

  std::string root_;
};

class TeFileUtilsCovTest : public CovTempDirTest {};

class CompileResultUtilsCovTest : public CovTempDirTest {};

class TbeOpInfoCacheCovTest : public CovTempDirTest {
 protected:
  void SetUp() override {
    CovTempDirTest::SetUp();
    TbeOpInfoCache::Instance().FinalizeSessionInfo("");
  }
  void TearDown() override {
    TbeOpInfoCache::Instance().FinalizeSessionInfo("");
    CovTempDirTest::TearDown();
  }
};

ge::NodePtr CovAddPatternNode(const ComputeGraphPtr &graph, const std::string &name, const std::string &type,
                              const std::string &pattern) {
  OpDescPtr op_desc = std::make_shared<OpDesc>(name, type);
  (void)ge::AttrUtils::SetStr(op_desc, ATTR_NAME_OP_PATTERN, pattern);
  return graph->AddNode(op_desc);
}

void CovAddTwoInputElemwise(const ComputeGraphPtr &graph, const std::string &name, const std::string &pattern,
                            std::vector<ge::Node *> &node_list, ge::NodePtr &elem_node) {
  OpDescPtr elem_desc = std::make_shared<OpDesc>(name, "Add");
  elem_desc->AddInputDesc("x", GeTensorDesc(GeShape({1})));
  elem_desc->AddInputDesc("y", GeTensorDesc(GeShape({1})));
  elem_desc->AddOutputDesc("z", GeTensorDesc(GeShape({1})));
  (void)ge::AttrUtils::SetStr(elem_desc, ATTR_NAME_OP_PATTERN, pattern);
  elem_node = graph->AddNode(elem_desc);

  for (int32_t i = 0; i < 2; ++i) {
    OpDescPtr data_desc = std::make_shared<OpDesc>("data_" + std::to_string(i), "Data");
    data_desc->AddOutputDesc("y", GeTensorDesc(GeShape({1})));
    NodePtr data_node = graph->AddNode(data_desc);
    (void)GraphUtils::AddEdge(data_node->GetOutDataAnchor(0), elem_node->GetInDataAnchor(i));
  }
  node_list.push_back(elem_node.get());
}

nlohmann::json CovMakeRangeJson(size_t dims) {
  nlohmann::json input_desc_json;
  std::pair<int64_t, int64_t> range = {1, 10};
  for (size_t i = 0; i < dims; ++i) {
    input_desc_json["range"].push_back(range);
  }
  return input_desc_json;
}
}  // namespace

TEST_F(TeFileUtilsCovTest, CreateMultiLevelDir_NormalAndExisting) {
  const std::string nested = Path("a/b/c");
  EXPECT_TRUE(TeFileUtils::CreateMultiLevelDir(nested));
  EXPECT_TRUE(cov_fs::is_directory(nested));
  EXPECT_TRUE(TeFileUtils::CreateMultiLevelDir(nested));
}

TEST_F(TeFileUtilsCovTest, CreateMultiLevelDir_TooLong) {
  EXPECT_FALSE(TeFileUtils::CreateMultiLevelDir(std::string(PATH_MAX + 1, 'a')));
}

TEST_F(TeFileUtilsCovTest, CreateMultiLevelDir_FileComponent) {
  WriteFile(Path("plain_file"), "x");
  EXPECT_FALSE(TeFileUtils::CreateMultiLevelDir(Path("plain_file/sub")));
}

TEST_F(TeFileUtilsCovTest, CopyDirFileToNewDir_AllCases) {
  EXPECT_TRUE(TeFileUtils::CopyDirFileToNewDir(Path("missing_src"), Path("dest")));
  WriteFile(Path("src/a.txt"), "abc");
  WriteFile(Path("src/sub/b.txt"), "def");
  EXPECT_TRUE(TeFileUtils::CopyDirFileToNewDir(Path("src"), Path("missing_dest")));
  cov_fs::create_directories(Path("dest"));
  EXPECT_TRUE(TeFileUtils::CopyDirFileToNewDir(Path("src"), Path("dest")));
  EXPECT_TRUE(cov_fs::exists(Path("dest/a.txt")));
  EXPECT_TRUE(cov_fs::exists(Path("dest/sub/b.txt")));
}

TEST_F(TeFileUtilsCovTest, CopyFileToCacheDir_AllCases) {
  WriteFile(Path("cache_src.txt"), "hello");
  EXPECT_TRUE(TeFileUtils::CopyFileToCacheDir(Path("cache_src.txt"), Path("cache_dst.txt")));
  EXPECT_TRUE(cov_fs::exists(Path("cache_dst.txt")));
  EXPECT_FALSE(TeFileUtils::CopyFileToCacheDir(Path("missing_src.txt"), Path("x.txt")));
  EXPECT_FALSE(TeFileUtils::CopyFileToCacheDir(Path("cache_src.txt"), Path("no_dir/x.txt")));
  EXPECT_FALSE(TeFileUtils::CopyFileToCacheDir(root_, Path("dir_copy.txt")));
}

TEST_F(TeFileUtilsCovTest, PrivateHelpers_AllCases) {
  char dir_buf[PATH_MAX] = {0};
  const std::string judge_dir = Path("judge_dir");
  ASSERT_LT(judge_dir.size(), PATH_MAX);
  (void)strncpy_s(dir_buf, sizeof(dir_buf), judge_dir.c_str(), judge_dir.size());
  EXPECT_TRUE(TeFileUtils::JudgeEmptyAndCreateDir(dir_buf, judge_dir));
  EXPECT_TRUE(TeFileUtils::JudgeEmptyAndCreateDir(dir_buf, judge_dir));

  EXPECT_FALSE(TeFileUtils::CopyFileToNewPath(Path("missing_src"), Path("dst")));
  WriteFile(Path("copy_src"), "abc");
  EXPECT_FALSE(TeFileUtils::CopyFileToNewPath(Path("copy_src"), Path("no_dir/dst")));
  EXPECT_TRUE(TeFileUtils::CopyFileToNewPath(Path("copy_src"), Path("copy_dst")));
  EXPECT_TRUE(cov_fs::exists(Path("copy_dst")));
}

TEST_F(TeFileUtilsCovTest, WriteNewFileInCache_AllCases) {
  EXPECT_TRUE(TeFileUtils::WriteNewFileInCache(Path("write.txt"), "data"));
  EXPECT_TRUE(cov_fs::exists(Path("write.txt")));
  EXPECT_FALSE(TeFileUtils::WriteNewFileInCache(Path("no_dir/write.txt"), "data"));
}

TEST_F(TeFileUtilsCovTest, DeleteFilesInDir_AllCases) {
  WriteFile(Path("del/a.txt"), "a");
  WriteFile(Path("del/b.log"), "b");
  WriteFile(Path("del/sub/c.txt"), "c");
  EXPECT_TRUE(TeFileUtils::DeleteFilesInDir(Path("del"), false, ".txt", ""));
  EXPECT_FALSE(cov_fs::exists(Path("del/a.txt")));
  EXPECT_TRUE(cov_fs::exists(Path("del/sub/c.txt")));
  EXPECT_TRUE(cov_fs::exists(Path("del/b.log")));
  EXPECT_TRUE(TeFileUtils::DeleteFilesInDir(Path("del"), false, "", "b.log"));
  EXPECT_TRUE(cov_fs::exists(Path("del/b.log")));
  EXPECT_TRUE(TeFileUtils::DeleteFilesInDir(Path("del"), true));
  EXPECT_FALSE(cov_fs::exists(Path("del/b.log")));
  EXPECT_FALSE(TeFileUtils::DeleteFilesInDir(Path("no_dir"), false));
}

TEST_F(TeFileUtilsCovTest, DeleteFile_AllCases) {
  TeFileUtils::DeleteFile("");
  TeFileUtils::DeleteFile(Path("missing.txt"));
  TeFileUtils::DeleteFile(root_);
  WriteFile(Path("del_file.txt"), "x");
  TeFileUtils::DeleteFile(Path("del_file.txt"));
  EXPECT_FALSE(cov_fs::exists(Path("del_file.txt")));
}

TEST_F(TeFileUtilsCovTest, LockFile_AllCases) {
  WriteFile(Path("lock.txt"), "x");
  FILE *fp = TeFileUtils::LockFile(Path("lock.txt"), false, F_WRLCK);
  ASSERT_NE(fp, nullptr);
  TeFileUtils::ReleaseLockFile(fp, Path("lock.txt"));
  fp = TeFileUtils::LockFile(Path("lock.txt"), true, F_RDLCK);
  ASSERT_NE(fp, nullptr);
  TeFileUtils::ReleaseLockFile(fp, Path("lock.txt"));
  EXPECT_EQ(TeFileUtils::LockFile(Path("missing.txt"), false, F_WRLCK), nullptr);
  EXPECT_FALSE(TeFileUtils::FcntlLockFileSet(-1, F_WRLCK, 0));
  EXPECT_FALSE(TeFileUtils::IsFileFcntlLock(-1));
}

TEST_F(TeFileUtilsCovTest, UpdateFileAccessTime_And_DirectorySize) {
  WriteFile(Path("atime.txt"), "x");
  EXPECT_TRUE(TeFileUtils::UpdateFileAccessTime(Path("atime.txt")));
  EXPECT_FALSE(TeFileUtils::UpdateFileAccessTime(Path("missing.txt")));

  WriteFile(Path("size/a"), "123");
  WriteFile(Path("size/sub/b"), "12345");
  EXPECT_EQ(TeFileUtils::GetDirectorySize(Path("size")), 8);
  EXPECT_EQ(TeFileUtils::GetDirectorySize(Path("missing")), 0);
}

TEST_F(TeFileUtilsCovTest, JsonAndBinFile_AllCases) {
  WriteFile(Path("good.json"), "{\"a\":1}");
  nlohmann::json json_value;
  EXPECT_TRUE(TeFileUtils::GetJsonValueFromJsonFile(Path("good.json"), json_value));
  EXPECT_EQ(json_value["a"], 1);
  EXPECT_FALSE(TeFileUtils::GetJsonValueFromJsonFile(Path("missing.json"), json_value));
  WriteFile(Path("bad.json"), "{bad}");
  EXPECT_FALSE(TeFileUtils::GetJsonValueFromJsonFile(Path("bad.json"), json_value));

  WriteFile(Path("bin.dat"), "abc");
  std::vector<char> buffer;
  EXPECT_TRUE(TeFileUtils::GetBufferFromBinFile(Path("bin.dat"), buffer));
  EXPECT_EQ(buffer.size(), 3);
  WriteFile(Path("empty.dat"), "");
  EXPECT_FALSE(TeFileUtils::GetBufferFromBinFile(Path("empty.dat"), buffer));
  EXPECT_FALSE(TeFileUtils::GetBufferFromBinFile(Path("missing.dat"), buffer));
  WriteFile(Path("used.txt"), "x");
  EXPECT_FALSE(TeFileUtils::IsFileUsed(Path("used.txt")));
  EXPECT_TRUE(TeFileUtils::IsFileUsed(Path("missing.txt")));
}

TEST_F(CompileResultUtilsCovTest, ParseCompileResult_InvalidInputs) {
  EXPECT_EQ(CompileResultUtils::ParseCompileResult(""), nullptr);
  EXPECT_EQ(CompileResultUtils::ParseCompileResult(Path("missing.json")), nullptr);
  WriteFile(Path("bad.json"), "{bad}");
  EXPECT_EQ(CompileResultUtils::ParseCompileResult(Path("bad.json")), nullptr);
  WriteFile(Path("no_bin_fields.json"), "{\"kernelName\":\"k\"}");
  EXPECT_EQ(CompileResultUtils::ParseCompileResult(Path("no_bin_fields.json")), nullptr);
  WriteFile(Path("no_bin_file.json"), "{\"binFileName\":\"absent\",\"binFileSuffix\":\".o\",\"kernelName\":\"k\"}");
  EXPECT_EQ(CompileResultUtils::ParseCompileResult(Path("no_bin_file.json")), nullptr);
}

TEST_F(CompileResultUtilsCovTest, ParseCompileResult_OFiles) {
  WriteFile(Path("op.o"), "kernel");
  WriteFile(Path("op.h"), "header");
  WriteFile(Path("op.json"),
            "{\"binFileName\":\"op\",\"binFileSuffix\":\".o\",\"kernelName\":\"op_kernel\","
            "\"headerFileSuffix\":\".h\"}");
  CompileResultPtr result = CompileResultUtils::ParseCompileResult(Path("op.json"));
  ASSERT_NE(result, nullptr);
  EXPECT_NE(result->kernelBin, nullptr);
  EXPECT_FALSE(result->headerPath.empty());

  WriteFile(Path("op_nokernel.o"), "kernel");
  WriteFile(Path("op_nokernel.json"), "{\"binFileName\":\"op_nokernel\",\"binFileSuffix\":\".o\"}");
  EXPECT_EQ(CompileResultUtils::ParseCompileResult(Path("op_nokernel.json")), nullptr);

  WriteFile(Path("fake.so"), "not a so");
  WriteFile(Path("fake_so.json"), "{\"binFileName\":\"fake\",\"binFileSuffix\":\".so\",\"kernelName\":\"k\"}");
  EXPECT_EQ(CompileResultUtils::ParseCompileResult(Path("fake_so.json")), nullptr);
}

TEST_F(CompileResultUtilsCovTest, GetCompileResultKernelName_AllCases) {
  std::string kernel_name;
  EXPECT_FALSE(CompileResultUtils::GetCompileResultKernelName(nullptr, kernel_name));

  CompileResultPtr result = std::make_shared<CompileResult>();
  result->jsonPath = "/tmp/op.json";
  result->binPath = "/tmp/op.o";
  result->jsonInfo = std::make_shared<nlohmann::json>();
  (*result->jsonInfo)["binFileName"] = "op";
  EXPECT_TRUE(CompileResultUtils::GetCompileResultKernelName(result, kernel_name));
  EXPECT_EQ(kernel_name, "op");

  (*result->jsonInfo)["binFileName"] = "other";
  EXPECT_FALSE(CompileResultUtils::GetCompileResultKernelName(result, kernel_name));

  result->jsonInfo->clear();
  EXPECT_FALSE(CompileResultUtils::GetCompileResultKernelName(result, kernel_name));

  result->jsonInfo = nullptr;
  EXPECT_TRUE(CompileResultUtils::GetCompileResultKernelName(result, kernel_name));

  result->binPath = "";
  EXPECT_FALSE(CompileResultUtils::GetCompileResultKernelName(result, kernel_name));
  result->binPath = "/tmp/op.o";
  result->jsonPath = "";
  kernel_name.clear();
  EXPECT_FALSE(CompileResultUtils::GetCompileResultKernelName(result, kernel_name));
}

TEST_F(CompileResultUtilsCovTest, ParseCompileResult_NoHeaderSuffix) {
  WriteFile(Path("nodot.o"), "kernel");
  WriteFile(Path("nodot.json"), "{\"binFileName\":\"nodot\",\"binFileSuffix\":\".o\",\"kernelName\":\"k\"}");
  CompileResultPtr result = CompileResultUtils::ParseCompileResult(Path("nodot.json"));
  ASSERT_NE(result, nullptr);
  EXPECT_TRUE(result->headerPath.empty());
}

TEST_F(TbeOpInfoCacheCovTest, UpdateGetAndMutable) {
  TbeOpInfoCache &cache = TbeOpInfoCache::Instance();
  auto info = std::make_shared<TbeOpInfo>("k", "", "Abs", "AIcoreEngine");
  cache.UpdateTbeOpInfo("k", info);
  EXPECT_NE(cache.GetTbeOpInfo("k"), nullptr);
  EXPECT_NE(cache.MutableTbeOpInfo("k"), nullptr);
  EXPECT_EQ(cache.GetTbeOpInfo("missing"), nullptr);
  EXPECT_EQ(cache.MutableTbeOpInfo("missing"), nullptr);

  auto new_info = std::make_shared<TbeOpInfo>("k", "", "Relu", "AIcoreEngine");
  cache.UpdateTbeOpInfo("k", new_info);
  EXPECT_EQ(cache.GetTbeOpInfo("k"), new_info);
}

TEST_F(TbeOpInfoCacheCovTest, SecondOpInfoAndFinalize) {
  TbeOpInfoCache &cache = TbeOpInfoCache::Instance();
  auto info = std::make_shared<TbeOpInfo>("s1_a", "", "Abs", "AIcoreEngine");
  EXPECT_TRUE(cache.SetSecondTbeOpInfo("s1_a", info));
  EXPECT_FALSE(cache.SetSecondTbeOpInfo("s1_a", info));
  EXPECT_NE(cache.GetSecondTbeOpInfo("s1_a"), nullptr);
  EXPECT_NE(cache.MutableSecondTbeOpInfo("s1_a"), nullptr);
  EXPECT_EQ(cache.GetSecondTbeOpInfo("missing"), nullptr);
  EXPECT_EQ(cache.MutableSecondTbeOpInfo("missing"), nullptr);

  auto pre = std::make_shared<TbeOpInfo>("s1_b", "", "Abs", "AIcoreEngine");
  cache.UpdateTbeOpInfo("s1_b", pre);
  cache.UpdateTbeOpInfo("s2_c", pre);
  cache.FinalizeSessionInfo("s1");
  EXPECT_EQ(cache.GetTbeOpInfo("s1_b"), nullptr);
  EXPECT_EQ(cache.GetSecondTbeOpInfo("s1_a"), nullptr);
  EXPECT_NE(cache.GetTbeOpInfo("s2_c"), nullptr);
}

TEST_F(TbeOpInfoCacheCovTest, FuncNameAndByName) {
  TbeOpInfoCache &cache = TbeOpInfoCache::Instance();
  auto info = std::make_shared<TbeOpInfo>("k", "", "ReluGradV2", "AIcoreEngine");
  cache.UpdateTbeOpInfo("k", info);
  std::string func_name;
  EXPECT_TRUE(cache.GetOpFuncName("k", func_name));
  EXPECT_EQ(func_name, "relu_grad_v2");
  EXPECT_FALSE(cache.GetOpFuncName("missing", func_name));

  cache.UpdateTbeOpInfo("null_info", nullptr);
  EXPECT_FALSE(cache.GetOpFuncName("null_info", func_name));

  TbeOpInfoPtr out_info;
  EXPECT_TRUE(cache.GetTbeOpInfoByName("k", out_info));
  EXPECT_EQ(out_info, info);
  EXPECT_FALSE(cache.GetTbeOpInfoByName("missing", out_info));

  auto pre_info = std::make_shared<TbeOpInfo>("both", "", "Abs", "AIcoreEngine");
  pre_info->SetOpCoreType("AiCore");
  auto second_info = std::make_shared<TbeOpInfo>("both", "", "Abs", "AIcoreEngine");
  cache.UpdateTbeOpInfo("both", pre_info);
  EXPECT_TRUE(cache.SetSecondTbeOpInfo("both", second_info));
  EXPECT_TRUE(cache.GetTbeOpInfoByName("both", out_info));
  EXPECT_EQ(out_info, second_info);
  EXPECT_EQ(second_info->GetOpCoreType(), "AiCore");
}

class AscBinaryPathUT : public CovTempDirTest {
 protected:
  void SetUp() override {
    CovTempDirTest::SetUp();
    auto &config = fe::OpsDeliverableConfigManager::Instance();
    initialized_ = config.inited_;
    loaded_ = config.loaded_;
    paths_.swap(config.deliverable_paths_map_);
    config.inited_ = true;
    config.loaded_ = true;
    config.deliverable_paths_map_["opkernel"] = {Path("kernel/ascend950/ops_nn"), Path("kernel/ascend950/fusion_ops")};
    config.deliverable_paths_map_["opkernel-config"] = {Path("config/ascend950/ops_nn/"), Path("config/ascend950")};
  }

  void TearDown() override {
    auto &config = fe::OpsDeliverableConfigManager::Instance();
    config.inited_ = initialized_;
    config.loaded_ = loaded_;
    paths_.swap(config.deliverable_paths_map_);
    CovTempDirTest::TearDown();
  }

  bool initialized_ = false;
  bool loaded_ = false;
  std::map<std::string, std::vector<std::string>> paths_;
  BinaryManager manager_;
};

TEST_F(AscBinaryPathUT, subpackage_paths_are_indexed_by_prefix_without_version_file) {
  WriteFile(Path("config/ascend950/ops_nn/binary_info_config.json"), R"({"Relu":{}})");
  ASSERT_TRUE(manager_.AssembleBuiltinBinaryPathByConfig({{OP_BUILTIN_BINARY_KEY, "6|/kernel/"}}, "ascend950"));
  ASSERT_EQ(manager_.binaryOppKernelPathByPrefix_.size(), 1U);
  ASSERT_EQ(manager_.binaryConfigPathByPrefix_.size(), 1U);
  EXPECT_EQ(manager_.binaryOppKernelPathByPrefix_.at("ops_nn"), Path("kernel/ascend950/ops_nn/"));
  EXPECT_EQ(manager_.binaryConfigPathByPrefix_.at("ops_nn"), Path("config/ascend950/ops_nn/"));
  manager_.ParseAllBinaryInfoConfigPath();
  EXPECT_EQ(manager_.binaryInfoPtrMapByPrefix_.count("ops_nn"), 1U);
  EXPECT_TRUE(manager_.relocatableBinaryInfoPtrMapByPrefix_.empty());
  manager_.GetAllBinaryVersionInfo(false);
  EXPECT_TRUE(manager_.JudgeBinKernelInstalled(false, 6));
  EXPECT_FALSE(manager_.JudgeBinKernelInstalled(true, 6));
}

TEST_F(AscBinaryPathUT, incomplete_or_invalid_paths_leave_legacy_lookup_enabled) {
  const std::map<std::string, std::string> options = {{OP_BUILTIN_BINARY_KEY, "6|/kernel/"}};
  EXPECT_FALSE(manager_.AssembleBuiltinBinaryPathByConfig(options, "ascend910b"));
  EXPECT_FALSE(manager_.AssembleBuiltinBinaryPathByConfig({}, "ascend950"));
  EXPECT_FALSE(manager_.AssembleBuiltinBinaryPathByConfig({{OP_BUILTIN_BINARY_KEY, "6"}}, "ascend950"));
  auto &paths = fe::OpsDeliverableConfigManager::Instance().deliverable_paths_map_;
  paths["opkernel"] = {Path("kernel/ascend950/fusion_ops")};
  paths["opkernel-config"] = {Path("config/ascend950")};
  EXPECT_FALSE(manager_.AssembleBuiltinBinaryPathByConfig(options, "ascend950"));
  EXPECT_FALSE(manager_.deliverableOpKernelLoaded_);
}

TEST_F(CovTempDirTest, BinaryIndexRejectsMalformedAndNonObjectConfig) {
  BinaryManager manager;
  const auto dir = Path("ops_nn");
  WriteFile(dir + "/binary_info_config.json", "[]");
  WriteFile(dir + "/relocatable_kernel_info_config.json", "{");
  manager.binaryConfigPathMap_[6] = dir;
  manager.relocatableBinaryConfigPathMap_[6] = dir;
  manager.ParseAllBinaryInfoConfigPath();
  EXPECT_TRUE(manager.binaryInfoPtrMap_.empty());
  EXPECT_TRUE(manager.relocatableBinaryInfoPtrMap_.empty());
}

TEST_F(CovTempDirTest, BinaryIndexDiscoversOnlySubpackageDirectories) {
  ASSERT_TRUE(cov_fs::create_directory(Path("ops_nn")));
  ASSERT_TRUE(cov_fs::create_directory(Path("fusion_ops")));
  WriteFile(Path("ops_file"), "not a directory");
  BinaryInfoBase info;
  std::vector<std::string> prefixes;
  info.GetAllOpsPathNamePrefix(root_, prefixes);
  EXPECT_EQ(prefixes, std::vector<std::string>({"ops_nn"}));
}

TEST_F(CovTempDirTest, OmReuseRequiresExistingMetadataAndReturnsResolvedPath) {
  BinaryManager manager;
  auto task = std::make_shared<OpBuildTask>();
  const auto path = Path("model.json");
  EXPECT_FALSE(manager.SetOmBinaryReuseResult(task, path));
  EXPECT_EQ(task->opRes, nullptr);
  WriteFile(path, "{}");
  ASSERT_TRUE(manager.SetOmBinaryReuseResult(task, path));
  ASSERT_NE(task->opRes, nullptr);
  EXPECT_EQ(task->opRes->jsonFilePath, path);
  EXPECT_EQ(task->opRes->compileRetType, CompileResultType::Binary);
  EXPECT_EQ(task->status, OP_TASK_STATUS::OP_TASK_SUCC);
}

TEST_F(TeFileUtilsCovTest, ObjectLookupRequiresMetadataAndReferencedBinary) {
  const auto metadata = Path("relu.json");
  EXPECT_FALSE(TeFileUtils::IsObjFileExsit("Relu", metadata));
  WriteFile(metadata, R"({"binFileName":"relu","binFileSuffix":".o"})");
  EXPECT_FALSE(TeFileUtils::IsObjFileExsit("Relu", metadata));
  WriteFile(Path("relu.o"), "binary");
  EXPECT_TRUE(TeFileUtils::IsObjFileExsit("Relu", metadata));
}

TEST_F(CovTempDirTest, IncompleteCompileResultDoesNotPublishCacheMetadata) {
  TeCacheManager manager;
  manager.cache_mode_ = CompileCacheMode::Enable;
  manager.cache_dir_path_ = Path("cache");
  ASSERT_TRUE(cov_fs::create_directory(manager.cache_dir_path_));
  auto result = std::make_shared<CompileResult>();
  result->binPath = Path("relu.o");
  result->jsonPath = Path("relu.json");
  result->headerPath = Path("relu.h");
  WriteFile(result->jsonPath, R"({"binFileName":"relu"})");
  EXPECT_FALSE(manager.SetCompileResult(result));
  EXPECT_FALSE(cov_fs::exists(Path("cache/relu.json")));
  WriteFile(result->binPath, "binary");
  EXPECT_FALSE(manager.SetCompileResult(result));
  EXPECT_FALSE(cov_fs::exists(Path("cache/relu.json")));
}

TEST_F(CovTempDirTest, CompileCacheCopiesBinaryHeaderAndMetadataOnFirstWrite) {
  TeCacheManager manager;
  manager.cache_mode_ = CompileCacheMode::Enable;
  manager.cache_dir_path_ = Path("cache");
  ASSERT_TRUE(cov_fs::create_directory(manager.cache_dir_path_));
  auto result = std::make_shared<CompileResult>();
  result->binPath = Path("relu.o");
  result->jsonPath = Path("relu.json");
  result->headerPath = Path("relu.h");
  WriteFile(result->binPath, "binary");
  WriteFile(result->headerPath, "header");
  WriteFile(result->jsonPath, R"({"binFileName":"relu"})");
  ASSERT_TRUE(manager.SetCompileResult(result));
  EXPECT_EQ(manager.MatchCompileCache("relu", false), result);
  WriteFile(result->binPath, "replacement");
  EXPECT_TRUE(manager.SetCompileResult(result));
  const std::map<std::string, std::string> expected = {
      {"relu.o", "binary"}, {"relu.h", "header"}, {"relu.json", R"({"binFileName":"relu"})"}};
  for (const auto &entry : expected) {
    SCOPED_TRACE(entry.first);
    std::ifstream cached(Path("cache/" + entry.first));
    std::string contents;
    ASSERT_TRUE(std::getline(cached, contents));
    EXPECT_EQ(contents, entry.second);
  }
}

TEST_F(TbeOpInfoCacheCovTest, NodeSessionSelectsSecondaryInfoWhenGraphHasNoSession) {
  auto graph = std::make_shared<ComputeGraph>("generalized_graph");
  auto desc = std::make_shared<OpDesc>("relu", "Relu");
  ASSERT_TRUE(ge::AttrUtils::SetStr(desc, ATTR_NAME_SESSION_GRAPH_ID, "node_session"));
  auto node = graph->AddNode(desc);
  ASSERT_NE(node, nullptr);
  auto &cache = TbeOpInfoCache::Instance();
  auto generalized = std::make_shared<TbeOpInfo>("relu", "", "Relu", "AIcoreEngine");
  generalized->SetOpCoreType("VectorCore");
  ASSERT_TRUE(cache.SetSecondTbeOpInfo("node_session_relu", generalized));

  TbeOpInfoPtr selected;
  ASSERT_TRUE(cache.GetTbeOpInfoByNode(node.get(), selected));
  ASSERT_EQ(selected, generalized);
  EXPECT_EQ(selected->GetOpCoreType(), "VectorCore");
  EXPECT_EQ(cache.GetTbeOpInfoByNode(node.get()), nullptr);
}

TEST_F(TbeOpInfoCacheCovTest, NodeKeyAndNodeLookup) {
  TbeOpInfoCache &cache = TbeOpInfoCache::Instance();
  std::string key_name;
  EXPECT_FALSE(TbeOpInfoCache::GetOpKeyNameByNode(nullptr, key_name));

  ComputeGraphPtr graph = std::make_shared<ComputeGraph>("cache_graph");
  OpDescPtr op_desc = std::make_shared<OpDesc>("node1", "Abs");
  NodePtr node = graph->AddNode(op_desc);
  EXPECT_TRUE(TbeOpInfoCache::GetOpKeyNameByNode(node.get(), key_name));
  EXPECT_EQ(key_name, "node1");

  (void)ge::AttrUtils::SetStr(graph, ATTR_NAME_SESSION_GRAPH_ID, "session");
  EXPECT_TRUE(TbeOpInfoCache::GetOpKeyNameByNode(node.get(), key_name));
  EXPECT_EQ(key_name, "session_node1");

  auto info = std::make_shared<TbeOpInfo>("session_node1", "", "Abs", "AIcoreEngine");
  info->SetOpImplMode("high");
  cache.UpdateTbeOpInfo("session_node1", info);
  EXPECT_NE(cache.GetTbeOpInfoByNode(node.get()), nullptr);
  EXPECT_NE(cache.MutableTbeOpInfoByNode(node.get()), nullptr);
  TbeOpInfoPtr out_info;
  EXPECT_TRUE(cache.GetTbeOpInfoByNode(node.get(), out_info));
  EXPECT_EQ(out_info, info);
  std::string func_name;
  EXPECT_TRUE(cache.GetOpFuncNameByNode(node.get(), func_name));
  std::string impl_mode;
  EXPECT_TRUE(cache.GetOpImplModeByOpNode(node.get(), impl_mode));
  EXPECT_EQ(impl_mode, "high");

  ComputeGraphPtr other_graph = std::make_shared<ComputeGraph>("other_graph");
  NodePtr other_node = other_graph->AddNode(std::make_shared<OpDesc>("node2", "Abs"));
  EXPECT_EQ(cache.GetTbeOpInfoByNode(other_node.get()), nullptr);
  EXPECT_FALSE(cache.GetTbeOpInfoByNode(other_node.get(), out_info));
  EXPECT_FALSE(cache.GetOpFuncNameByNode(other_node.get(), func_name));
  EXPECT_FALSE(cache.GetOpImplModeByOpNode(other_node.get(), impl_mode));
}

TEST(TeFusionUTest, ChangeInputDescShape_5D_DynamicRange) {
  std::vector<ge::Node *> node_list;
  ComputeGraphPtr graph = std::make_shared<ComputeGraph>("te");
  node_list.push_back(CovAddPatternNode(graph, "conv", "Conv2D", "Convolution").get());
  ge::NodePtr elem_node = nullptr;
  CovAddTwoInputElemwise(graph, "elem", "ElemWise", node_list, elem_node);

  std::vector<int64_t> curr_shape = {4, 4, -1, 4, 4};
  nlohmann::json desc_json = CovMakeRangeJson(curr_shape.size());
  EXPECT_TRUE(te::fusion::ChangeInputDescShape(node_list, elem_node.get(), curr_shape, 0, desc_json));
  EXPECT_EQ(desc_json["shape"].size(), 4);
  EXPECT_EQ(desc_json["range"].size(), 4);
}

TEST(TeFusionUTest, ChangeInputDescShape_5D_NoDynamic) {
  std::vector<ge::Node *> node_list;
  ComputeGraphPtr graph = std::make_shared<ComputeGraph>("te");
  node_list.push_back(CovAddPatternNode(graph, "conv", "Conv2D", "Convolution").get());
  ge::NodePtr elem_node = nullptr;
  CovAddTwoInputElemwise(graph, "elem", "ElemWise", node_list, elem_node);

  std::vector<int64_t> curr_shape = {4, 4, 3, 4, 4};
  nlohmann::json desc_json = CovMakeRangeJson(curr_shape.size());
  EXPECT_TRUE(te::fusion::ChangeInputDescShape(node_list, elem_node.get(), curr_shape, 0, desc_json));
  EXPECT_EQ(desc_json["shape"].size(), 4);
  EXPECT_EQ(desc_json["shape"][2], 12);
  EXPECT_EQ(desc_json["range"].size(), 5);
}

TEST(TeFusionUTest, ChangeInputDescShape_6D_DynamicRange) {
  std::vector<ge::Node *> node_list;
  ComputeGraphPtr graph = std::make_shared<ComputeGraph>("te");
  node_list.push_back(CovAddPatternNode(graph, "conv", "Conv2D", "Convolution").get());
  ge::NodePtr elem_node = nullptr;
  CovAddTwoInputElemwise(graph, "elem", "ElemWise", node_list, elem_node);

  std::vector<int64_t> curr_shape = {4, 4, 3, -1, 4, 4};
  nlohmann::json desc_json = CovMakeRangeJson(curr_shape.size());
  EXPECT_TRUE(te::fusion::ChangeInputDescShape(node_list, elem_node.get(), curr_shape, 0, desc_json));
  EXPECT_EQ(desc_json["shape"].size(), 4);
  EXPECT_EQ(desc_json["range"].size(), 4);
}

TEST(TeFusionUTest, ChangeInputDescShape_4D_FixpipeDynamicRange) {
  std::vector<ge::Node *> node_list;
  ComputeGraphPtr graph = std::make_shared<ComputeGraph>("te");
  node_list.push_back(CovAddPatternNode(graph, "conv", "Conv2D", "Convolution").get());
  ge::NodePtr elem_node = nullptr;
  CovAddTwoInputElemwise(graph, "elem", "ElemWise", node_list, elem_node);
  node_list.push_back(CovAddPatternNode(graph, "fixpipe", "Fixpipe", "fixpipe").get());

  std::vector<int64_t> curr_shape = {4, 4, -1, 4};
  nlohmann::json desc_json = CovMakeRangeJson(curr_shape.size());
  EXPECT_TRUE(te::fusion::ChangeInputDescShape(node_list, elem_node.get(), curr_shape, 1, desc_json));
  EXPECT_EQ(desc_json["shape"].size(), 3);
  EXPECT_EQ(desc_json["range"].size(), 3);
}

TEST(TeFusionUTest, ChangeInputDescShape_MissingPattern) {
  std::vector<ge::Node *> node_list;
  ComputeGraphPtr graph = std::make_shared<ComputeGraph>("te");
  OpDescPtr op_desc = std::make_shared<OpDesc>("no_pattern", "Abs");
  NodePtr node = graph->AddNode(op_desc);
  node_list.push_back(node.get());

  std::vector<int64_t> curr_shape = {4, 4, 4, 4};
  nlohmann::json desc_json = CovMakeRangeJson(curr_shape.size());
  EXPECT_FALSE(te::fusion::ChangeInputDescShape(node_list, node.get(), curr_shape, 0, desc_json));
}

TEST(TeFusionUTest, ChangeInputDescShape_DxDreluBoolConvert) {
  TbeOpInfoCache::Instance().FinalizeSessionInfo("");
  std::vector<ge::Node *> node_list;
  ComputeGraphPtr graph = std::make_shared<ComputeGraph>("te");
  ge::NodePtr dx_node = CovAddPatternNode(graph, "dx_node", "Conv2DBackprop", "Conv2d_backprop_input");
  node_list.push_back(dx_node.get());
  ge::NodePtr elem_node = nullptr;
  CovAddTwoInputElemwise(graph, "elem", "ElemWise", node_list, elem_node);

  auto dx_info = std::make_shared<TbeOpInfo>("dx_node", "", "conv2d_backprop_input", "AIcoreEngine");
  auto elem_info = std::make_shared<TbeOpInfo>("elem", "", "relu_grad_v2", "AIcoreEngine");
  TbeOpInfoCache::Instance().UpdateTbeOpInfo("dx_node", dx_info);
  TbeOpInfoCache::Instance().UpdateTbeOpInfo("elem", elem_info);

  std::vector<int64_t> curr_shape = {1, 2, 3, 4};
  nlohmann::json desc_json = CovMakeRangeJson(curr_shape.size());
  desc_json["data_type"] = "int8";
  EXPECT_TRUE(te::fusion::ChangeInputDescShape(node_list, elem_node.get(), curr_shape, 1, desc_json));
  EXPECT_EQ(desc_json["shape"][3], 32);
  EXPECT_EQ(desc_json["data_type"], "bool");
  TbeOpInfoCache::Instance().FinalizeSessionInfo("");
}

TEST(TeFusionUTest, ChangeInputDescShape_DefaultShapeCopy) {
  std::vector<ge::Node *> node_list;
  ComputeGraphPtr graph = std::make_shared<ComputeGraph>("te");
  node_list.push_back(CovAddPatternNode(graph, "conv", "Conv2D", "Convolution").get());
  ge::NodePtr elem_node = nullptr;
  CovAddTwoInputElemwise(graph, "elem", "ElemWise", node_list, elem_node);

  std::vector<int64_t> curr_shape = {2, 3};
  nlohmann::json desc_json = CovMakeRangeJson(curr_shape.size());
  EXPECT_TRUE(te::fusion::ChangeInputDescShape(node_list, elem_node.get(), curr_shape, 0, desc_json));
  EXPECT_EQ(desc_json["shape"].size(), 0);
}

TEST_F(CovTempDirTest, CommonUtils_TimeAndPath) {
  EXPECT_GT(GetMicroSecondTime(), 0);
  EXPECT_FALSE(GetCurrAbsPath().empty());
  (void)GenerateMachineDockerId();

  EXPECT_EQ(RealPath(""), "");
  EXPECT_EQ(RealPath(std::string(PATH_MAX, 'a')), "");
  EXPECT_TRUE(RealPath(Path("missing")).empty());
  EXPECT_FALSE(RealPath(root_).empty());

  EXPECT_EQ(DirPath(""), "");
  EXPECT_EQ(DirPath(std::string(PATH_MAX, 'a')), "");
  EXPECT_EQ(DirPath(Path("a.txt")), root_);
}

TEST_F(CovTempDirTest, CommonUtils_FileOps) {
  EXPECT_TRUE(CreateFile(Path("created.txt")));
  EXPECT_TRUE(cov_fs::exists(Path("created.txt")));
  EXPECT_FALSE(CreateFile(Path("no_dir/created.txt")));
  EXPECT_FALSE(ConstructTempFileName(Path("a.txt")).empty());
  EXPECT_NE(ConstructTempFileName(Path("a.txt")).find(".temp"), std::string::npos);

  WriteFile(Path("read.txt"), "content\nsecond");
  std::string content;
  ReadFile(Path("read.txt"), content);
  EXPECT_EQ(content, "content");
  std::string empty_content;
  ReadFile(Path("missing.txt"), empty_content);
  EXPECT_TRUE(empty_content.empty());
}

TEST_F(CovTempDirTest, CommonUtils_StrValid) {
  EXPECT_FALSE(IsStrValid("a@b"));
  EXPECT_TRUE(IsStrValid("abc/def-1_2.txt"));
  EXPECT_TRUE(IsStrValid(std::string("a") + "\xE4\xB8\xAD" + "b"));
  EXPECT_FALSE(IsFilePathValid(""));
  EXPECT_FALSE(IsFilePathValid("a@b"));
  EXPECT_TRUE(IsFilePathValid(root_));

  EXPECT_FALSE(IsNameValid("", "/"));
  EXPECT_TRUE(IsNameValid("abc_1-2>", "/"));
  EXPECT_TRUE(IsNameValid("a/b", "/"));
  EXPECT_FALSE(IsNameValid("a@b", "/"));
}

TEST_F(CovTempDirTest, CommonUtils_StrHelpers) {
  std::string trim_str = "  abc \t";
  Trim(trim_str);
  EXPECT_EQ(trim_str, "abc");
  std::string empty_trim;
  Trim(empty_trim);
  EXPECT_TRUE(empty_trim.empty());

  EXPECT_FALSE(NotZero({}));
  EXPECT_FALSE(NotZero({1, 0, 2}));
  EXPECT_TRUE(NotZero({1, 2, 3}));
  EXPECT_EQ(ShapeToString({1, 2, 3}), "[1,2,3]");
  EXPECT_EQ(RangeToString({{1, 2}, {3, 4}}), "[{1,2},{3,4}]");

  EXPECT_TRUE(compareStrings("", "x"));
  EXPECT_FALSE(compareStrings("x", ""));
  EXPECT_TRUE(compareStrings("ops_legacy/a", "b"));
  EXPECT_FALSE(compareStrings("a", "ops_legacy/b"));
  EXPECT_TRUE(compareStrings("a", "bb"));
  EXPECT_FALSE(compareStrings("aaa", "b"));
}

TEST_F(CovTempDirTest, CommonUtils_CheckPathValid) {
  EXPECT_FALSE(CheckPathValid("", "test"));
  EXPECT_FALSE(CheckPathValid(std::string(PATH_MAX, 'a'), "test"));
  EXPECT_FALSE(CheckPathValid(Path("missing"), "test"));
  EXPECT_TRUE(CheckPathValid(root_, "test"));
}

TEST_F(CovTempDirTest, FusionCommon_CoverHelpers) {
  ComputeGraphPtr graph = std::make_shared<ComputeGraph>("common_graph");
  OpDescPtr desc1 = std::make_shared<OpDesc>("node1", "Abs");
  OpDescPtr desc2 = std::make_shared<OpDesc>("node2", "Relu");
  NodePtr node1 = graph->AddNode(desc1);
  NodePtr node2 = graph->AddNode(desc2);

  EXPECT_EQ(GetNodesName({}), "None");
  std::string nodes_name = GetNodesName({node1.get(), node2.get()});
  EXPECT_NE(nodes_name.find("node1"), std::string::npos);
  EXPECT_NE(nodes_name.find("node2"), std::string::npos);

  std::string op_names;
  OriginalOpNamesSplicing({}, op_names);
  EXPECT_TRUE(op_names.empty());
  OriginalOpNamesSplicing({"a", "", "b"}, op_names);
  EXPECT_EQ(op_names, "[a,b]");

  EXPECT_EQ(GetPreviousNode(nullptr, 0), nullptr);
  EXPECT_EQ(GetPreviousNode(node1.get(), 0), nullptr);

  OpDescPtr data_desc = std::make_shared<OpDesc>("data", "Data");
  data_desc->AddOutputDesc("y", GeTensorDesc(GeShape({1})));
  OpDescPtr add_desc = std::make_shared<OpDesc>("add", "Add");
  add_desc->AddInputDesc("x", GeTensorDesc(GeShape({1})));
  NodePtr data_node = graph->AddNode(data_desc);
  NodePtr add_node = graph->AddNode(add_desc);
  (void)GraphUtils::AddEdge(data_node->GetOutDataAnchor(0), add_node->GetInDataAnchor(0));
  EXPECT_EQ(GetPreviousNode(add_node.get(), 0), data_node.get());

  std::string loc;
  EXPECT_FALSE(GetSubOpLoc(0, 0, loc));
  EXPECT_FALSE(GetSubOpLoc(3, -1, loc));
  EXPECT_FALSE(GetSubOpLoc(3, 3, loc));
  EXPECT_TRUE(GetSubOpLoc(3, 0, loc));
  EXPECT_EQ(loc, "start");
  EXPECT_TRUE(GetSubOpLoc(3, 2, loc));
  EXPECT_EQ(loc, "end");
  EXPECT_TRUE(GetSubOpLoc(3, 1, loc));
  EXPECT_EQ(loc, "middle");

  std::string list_str;
  GetNodeListStr({}, list_str);
  EXPECT_TRUE(list_str.empty());
  GetNodeListStr({node1.get()}, list_str);
  EXPECT_NE(list_str.find("node1"), std::string::npos);
  (void)ge::AttrUtils::SetListStr(desc1, ge::ATTR_NAME_DATA_DUMP_ORIGIN_OP_NAMES, {"orig1", "orig2"});
  list_str.clear();
  GetNodeListStr({node1.get(), nullptr, node2.get()}, list_str);
  EXPECT_NE(list_str.find("[orig1,orig2]"), std::string::npos);
}

TEST_F(CovTempDirTest, CacheLockFailureRejectsWriterAndAllowsRetry) {
  MOCKER(TeFileUtils::FcntlLockFileSet).expects(once()).will(returnValue(false));
  EXPECT_EQ(TeCacheUtils::LockAndOpenCacheFile(root_, "busy"), nullptr);
  GlobalMockObject::verify();

  FILE *retry = TeCacheUtils::LockAndOpenCacheFile(root_, "busy");
  ASSERT_NE(retry, nullptr);
  TeCacheUtils::UnlockAndCloseCacheFile(retry);
}

TEST(AscCompileContextTest, GraphOptionsControlTuningPathAndJitMode) {
  auto &context = ge::GetThreadLocalContext();
  const auto saved = context.GetAllGraphOptions();
  context.SetGraphOption({{ge::TUNING_PATH, "/tmp/tuning"}, {ge::JIT_COMPILE, "2"}});
  EXPECT_EQ(TeContextUtils::GetTuningPath(), "/tmp/tuning");
  EXPECT_EQ(TeContextUtils::GetJitCompile(), JIT_MODE::JIT_AUTO);
  EXPECT_EQ(TeContextUtils::GetContextValue(ge::JIT_COMPILE, true), "2");
  for (bool local : {true, false}) {
    std::string value;
    EXPECT_TRUE(TeContextUtils::GetContextValue(ge::TUNING_PATH, value, local));
    EXPECT_EQ(value, "/tmp/tuning");
    EXPECT_FALSE(TeContextUtils::GetContextValue("ge.missing_compile_option", value, local));
  }
  context.SetGraphOption({{ge::TUNING_PATH, ""}, {ge::JIT_COMPILE, "1"}});
  std::string empty;
  EXPECT_FALSE(TeContextUtils::GetContextValue(ge::TUNING_PATH, empty));
  EXPECT_EQ(TeContextUtils::GetJitCompile(), JIT_MODE::JIT_COMPILE_ONLINE);
  context.SetGraphOption(saved);
}

class AscCompilePythonTest : public testing::Test {
 protected:
  void SetUp() override {
    InitPyHandleStub();
    PyWrapper::PyPrintExceptionFunc = nullptr;
    PyWrapper::PyUploadExceptionFunc = nullptr;
  }

  void TearDown() override {
    PyWrapper::PyPrintExceptionFunc = savedPrint_;
    PyWrapper::PyUploadExceptionFunc = savedUpload_;
    InitPyHandleStub();
  }

  PyObject *savedPrint_ = PyWrapper::PyPrintExceptionFunc;
  PyObject *savedUpload_ = PyWrapper::PyUploadExceptionFunc;
};

TEST_F(AscCompilePythonTest, MissingLoggerFunctionsPreserveExistingDiagnostics) {
  auto &handles = HandleManager::Instance();
  handles.TE_PyObject_GetAttrString = [](PyObject *, const char *) -> PyObject * { return nullptr; };
  EXPECT_FALSE(PyWrapper::InitPyLogger());
  static int printed;
  printed = 0;
  handles.TE_PyErr_Print = []() { ++printed; };
  PyWrapper::PrintPyException();
  std::map<std::string, std::string> args = {{"op_name", "relu"}};
  PyWrapper::UploadPyException(PyObjectPtr(), args);
  EXPECT_EQ(printed, 2);
  EXPECT_EQ(args.size(), 1U);
  EXPECT_EQ(args.at("op_name"), "relu");
  EXPECT_EQ(PyWrapper::ImportModule(nullptr), nullptr);
}

TEST_F(AscCompilePythonTest, ExceptionUploadSkipsInvalidFieldsAndRetainsErrorCode) {
  ASSERT_TRUE(PyWrapper::InitPyLogger());
  auto &handles = HandleManager::Instance();
  handles.TE_PyList_Size = [](PyObject *) -> Py_ssize_t { return 3; };
  handles.TE_PyList_GetItem = [](PyObject *, Py_ssize_t index) -> PyObject * {
    static PyObject key;
    key.msg = index == 1 ? "missing" : "errCode";
    return index == 0 ? nullptr : &key;
  };
  handles.TE_PyDict_GetItem = [](PyObject *, PyObject *key) -> PyObject * {
    static PyObject value;
    value.msg = "E80001";
    return key != nullptr && key->msg == "errCode" ? &value : nullptr;
  };
  PyObjectPtr error;
  std::map<std::string, std::string> args = {{"op_name", "relu"}};
  PyWrapper::UploadPyException(error, args);
  EXPECT_EQ(args.size(), 2U);
  EXPECT_EQ(args.at("op_name"), "relu");
  EXPECT_EQ(args.at("errCode"), "E80001");
  PyWrapper::PyErrMessageReport(error);

  handles.TE_PyDict_Keys = [](PyObject *) -> PyObject * { return nullptr; };
  args.clear();
  PyWrapper::UploadPyException(error, args);
  EXPECT_TRUE(args.empty());
  PyWrapper::PyErrMessageReport(error);
}

TEST_F(AscCompilePythonTest, InvalidExceptionTuplesDoNotAppendErrors) {
  PyObject tuple;
  std::vector<std::map<std::string, std::string>> errors;
  PyWrapper::UploadPyException(nullptr, errors);
  PyWrapper::UploadPyException(&tuple, errors);
  auto &handles = HandleManager::Instance();
  handles.TE_PyTuple_Size = PyTuple_Size_2_Stub;
  handles.TE_PyTuple_GetItem = [](PyObject *, Py_ssize_t) -> PyObject * { return nullptr; };
  PyWrapper::UploadPyException(&tuple, errors);
  EXPECT_TRUE(errors.empty());
}

TEST_F(AscCompilePythonTest, InvalidListItemsDoNotReplaceParsedStrings) {
  auto &handles = HandleManager::Instance();
  handles.TE_PyList_Size = PyList_Size_1_Stub;
  PyObjectPtr list(PyList_New(1), PyWrapper::PyObjectDecRef);
  std::vector<std::string> values;
  EXPECT_EQ(PyWrapper::PyParseStrList(list, values), 1);
  handles._PyArg_Parse = PyArg_ParseTuple_Stub_Return_Zero;
  EXPECT_EQ(PyWrapper::PyParseStrList(list, values), 0);
  EXPECT_EQ(values, std::vector<std::string>({"op_unique_key"}));
}

TEST_F(AscCompilePythonTest, VectorCoreOptionOnlyAppliesToOnlineCompilation) {
  auto info = std::make_shared<TbeOpInfo>("relu", "impl", "Relu", "AiCore");
  info->SetVectorCoreType(te::VectorCoreType::ENABLE);
  auto &handles = HandleManager::Instance();
  handles.TE_PyDict_SetItemString = [](PyObject *, const char *key, PyObject *) {
    return std::strcmp(key, kEnableVectorCore) == 0 ? -1 : 0;
  };
  EXPECT_EQ(PyObjectUtils::GenPyOptionsInfo({info}), nullptr);
  info->SetOriSingleOpSceneFlag(true);
  EXPECT_NE(PyObjectUtils::GenPyOptionsInfo({info}), nullptr);
  EXPECT_NE(PyObjectUtils::GenPyOptionsInfo({}), nullptr);
  EXPECT_EQ(PyObjectUtils::GenSuperKernelOptionsInfo({{kEnableVectorCore, "true"}}), nullptr);
  handles.TE_PyDict_New = []() -> PyObject * { return nullptr; };
  EXPECT_EQ(PyObjectUtils::GenPyOptionsInfo({info}), nullptr);
  EXPECT_EQ(PyObjectUtils::GenSuperKernelOptionsInfo({}), nullptr);
}

TEST_F(CovTempDirTest, CacheUtilsAndTaskCache_CoverHelpers) {
  TeCacheUtils::UnlockAndCloseCacheFile(nullptr);
  FILE *fp = TeCacheUtils::LockAndOpenCacheFile(root_, "kernel");
  ASSERT_NE(fp, nullptr);
  TeCacheUtils::UnlockAndCloseCacheFile(fp);
  EXPECT_EQ(TeCacheUtils::LockAndOpenCacheFile(Path("missing_dir"), "kernel"), nullptr);

  EXPECT_EQ(TeCompileTaskCache::Instance().GetOpPattern(TbeOpInfoPtr()), TE_OPAQUE_PATTERN);
  EXPECT_EQ(TeCompileTaskCache::Instance().GetOpPattern("missing"), TE_OPAQUE_PATTERN);
  EXPECT_EQ(TeCompileTaskCache::Instance().GetOpBuildTaskPair(nullptr), nullptr);

  auto info = std::make_shared<TbeOpInfo>("task_cache", "", "Abs", "AIcoreEngine");
  TeCompileTaskCache::Instance().SetOpPreBuildTask(info, nullptr);
  EXPECT_NE(TeCompileTaskCache::Instance().GetOpBuildTaskPair(info), nullptr);
  EXPECT_EQ(TeCompileTaskCache::Instance().GetOpPattern(info), TE_OPAQUE_PATTERN);
}
