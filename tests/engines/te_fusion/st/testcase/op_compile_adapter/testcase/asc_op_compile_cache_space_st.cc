/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <cstdio>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <sys/stat.h>
#include <unistd.h>

#define private public
#include "cache/te_cache_space_manager.h"
#include "common/te_config_info.h"
#undef private public

namespace te {
namespace fusion {
namespace {
const char *kTestIniPath = "/tmp/te_cache_space_manager_ut.ini";
const char *kSandboxDir = "/tmp/te_cache_space_ut_sandbox";

void WriteIniFile(const std::string &content) {
  std::ofstream ofs(kTestIniPath, std::ios::trunc);
  ofs << content;
  ofs.close();
}

void WriteFile(const std::string &path, const std::string &content) {
  std::ofstream ofs(path, std::ios::trunc);
  ofs << content;
  ofs.close();
}

void RemoveFile(const std::string &path) {
  std::remove(path.c_str());
}

class VersionGuard {
 public:
  VersionGuard() {
    TeConfigInfo &cfg = TeConfigInfo::Instance();
    savedAdk_ = cfg.adkVersion_;
    savedOpp_ = cfg.oppVersion_;
  }
  ~VersionGuard() {
    TeConfigInfo &cfg = TeConfigInfo::Instance();
    cfg.adkVersion_ = savedAdk_;
    cfg.oppVersion_ = savedOpp_;
  }

 private:
  std::string savedAdk_;
  std::string savedOpp_;
};
}  // namespace

TEST(AscCacheSpaceST, load_ini_file_not_exist) {
  TeCacheSpaceManager &manager = TeCacheSpaceManager::Instance();
  std::map<std::string, std::multimap<std::string, std::string>> contentInfoMap;
  EXPECT_FALSE(manager.LoadIniFile("/tmp/definitely_not_exist_xxx.ini", contentInfoMap));
}

TEST(AscCacheSpaceST, load_ini_file_parse) {
  WriteIniFile("# comment\n[op_compiler_cache]\nadk_version = 9.3.0\nopp_version=9.3.0\n\n[other]\nkey = value\n");
  TeCacheSpaceManager &manager = TeCacheSpaceManager::Instance();
  std::map<std::string, std::multimap<std::string, std::string>> contentInfoMap;
  EXPECT_TRUE(manager.LoadIniFile(kTestIniPath, contentInfoMap));
  EXPECT_EQ(contentInfoMap.count("op_compiler_cache"), 1U);
  EXPECT_EQ(contentInfoMap["op_compiler_cache"].count("adk_version"), 1U);
  EXPECT_EQ(contentInfoMap["op_compiler_cache"].find("adk_version")->second, "9.3.0");
  std::remove(kTestIniPath);
}

TEST(AscCacheSpaceST, get_cache_init_file_cfg) {
  WriteIniFile(
      "[op_compiler_cache]\nadk_version=8.5.0\nops_version=8.5.0\nmax_op_cache_size=1024\nremain_cache_size_ratio="
      "30\n");
  TeCacheSpaceManager &manager = TeCacheSpaceManager::Instance();
  std::string adk, opp, maxSize, radio;
  EXPECT_TRUE(manager.GetCacheInitFileCfg(kTestIniPath, adk, opp, maxSize, radio));
  EXPECT_EQ(adk, "8.5.0");
  EXPECT_EQ(opp, "8.5.0");
  EXPECT_EQ(maxSize, "1024");
  EXPECT_EQ(radio, "30");
  std::remove(kTestIniPath);
}

TEST(AscCacheSpaceST, get_cache_init_file_cfg_invalid_section) {
  WriteIniFile("[wrong_section]\nadk_version=8.5.0\nopp_version=8.5.0\n");
  TeCacheSpaceManager &manager = TeCacheSpaceManager::Instance();
  std::string adk, opp, maxSize, radio;
  EXPECT_FALSE(manager.GetCacheInitFileCfg(kTestIniPath, adk, opp, maxSize, radio));
  std::remove(kTestIniPath);
}

TEST(AscCacheSpaceST, get_new_version_string) {
  TeCacheSpaceManager &manager = TeCacheSpaceManager::Instance();
  std::map<std::string, std::string> contentToUpdate = {{"adk_version", "9.3.0"}, {"opp_version", "9.3.1"}};
  std::string strFileData;

  char line1[] = "adk_version=old";
  manager.GetNewVersionString(line1, sizeof(line1), contentToUpdate, strFileData);
  char line2[] = "other_key=value";
  manager.GetNewVersionString(line2, sizeof(line2), contentToUpdate, strFileData);
  EXPECT_NE(strFileData.find("adk_version=9.3.0"), std::string::npos);
  EXPECT_NE(strFileData.find("other_key=value"), std::string::npos);
}

TEST(AscCacheSpaceST, update_op_cache_size_cfg) {
  TeCacheSpaceManager &manager = TeCacheSpaceManager::Instance();
  std::string maxSize = "2048";
  std::string radio = "50";
  manager.UpdateOpCacheSizeCfg(maxSize, radio);
  EXPECT_GT(manager.GetMaxOpCacheSize(), 0);
}

TEST(AscCacheSpaceST, get_file_size_info) {
  WriteIniFile("abc");
  FileInfo info;
  EXPECT_TRUE(TeCacheSpaceManager::GetFileSizeInfo(kTestIniPath, info));
  EXPECT_EQ(info.fileSize, 3U);
  EXPECT_FALSE(TeCacheSpaceManager::GetFileSizeInfo("/tmp/not_exist_xxx", info));
  std::remove(kTestIniPath);
}

TEST(AscCacheSpaceST, load_ini_file_malformed_lines) {
  WriteIniFile("[missing_bracket\nkey_no_equal\nkey_with_empty=\n=empty_key\n[ok]\ngood=value\n");
  TeCacheSpaceManager &manager = TeCacheSpaceManager::Instance();
  std::map<std::string, std::multimap<std::string, std::string>> contentInfoMap;
  EXPECT_TRUE(manager.LoadIniFile(kTestIniPath, contentInfoMap));
  EXPECT_EQ(contentInfoMap["ok"].count("good"), 1U);
  std::remove(kTestIniPath);
}

TEST(AscCacheSpaceST, update_op_cache_ini_file_not_exist) {
  TeCacheSpaceManager &manager = TeCacheSpaceManager::Instance();
  manager.UpdateOpCacheIniFile("/tmp/definitely_not_exist_xxx.ini", "9.3.0", "9.3.0");
}

TEST(AscCacheSpaceST, update_op_cache_ini_file_rewrite) {
  WriteIniFile("[op_compiler_cache]\nadk_version=old\nops_version=old\nmax_op_cache_size=1024\n");
  TeCacheSpaceManager &manager = TeCacheSpaceManager::Instance();
  manager.UpdateOpCacheIniFile(kTestIniPath, "9.3.1", "9.3.2");

  std::ifstream ifs(kTestIniPath);
  const std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
  EXPECT_NE(content.find("adk_version=9.3.1"), std::string::npos);
  EXPECT_NE(content.find("ops_version=9.3.2"), std::string::npos);
  std::remove(kTestIniPath);
}

TEST(AscCacheSpaceST, del_cached_files_disable) {
  TeCacheSpaceManager &manager = TeCacheSpaceManager::Instance();
  manager.DelCachedFiles(kSandboxDir, CompileCacheMode::Disable);
}

TEST(AscCacheSpaceST, del_cached_files_empty_version) {
  VersionGuard guard;
  TeConfigInfo::Instance().adkVersion_.clear();
  TeConfigInfo::Instance().oppVersion_.clear();
  TeCacheSpaceManager::Instance().DelCachedFiles(kSandboxDir, CompileCacheMode::Enable);
}

TEST(AscCacheSpaceST, del_cached_files_no_slash) {
  VersionGuard guard;
  TeConfigInfo::Instance().adkVersion_ = "9.3.0";
  TeConfigInfo::Instance().oppVersion_ = "9.3.0";
  TeCacheSpaceManager::Instance().DelCachedFiles("no_slash_path", CompileCacheMode::Enable);
}

TEST(AscCacheSpaceST, del_cached_files_force_ini_missing) {
  VersionGuard guard;
  TeConfigInfo::Instance().adkVersion_ = "9.3.0";
  TeConfigInfo::Instance().oppVersion_ = "9.3.0";
  mkdir(kSandboxDir, 0700);
  WriteFile(std::string(kSandboxDir) + "/dummy.bin", "data");

  TeCacheSpaceManager &manager = TeCacheSpaceManager::Instance();
  manager.maxOpCacheSize_ = 2048;
  manager.remainCacheSizeRatio_ = 30;
  manager.DelCachedFiles(std::string(kSandboxDir) + "/cache", CompileCacheMode::Force);
  EXPECT_EQ(manager.GetMaxOpCacheSize(), std::numeric_limits<int64_t>::min());
  RemoveFile(std::string(kSandboxDir) + "/dummy.bin");
  std::remove((std::string(kSandboxDir) + "/op_cache.ini").c_str());
  rmdir(kSandboxDir);
}

TEST(AscCacheSpaceST, del_cached_files_version_expired) {
  VersionGuard guard;
  TeConfigInfo::Instance().adkVersion_ = "9.3.1";
  TeConfigInfo::Instance().oppVersion_ = "9.3.1";
  mkdir(kSandboxDir, 0700);
  WriteFile(std::string(kSandboxDir) + "/op_cache.ini",
            "[op_compiler_cache]\nadk_version=8.5.0\nops_version=8.5.0\nmax_op_cache_size=1024\n"
            "remain_cache_size_ratio=30\n");
  WriteFile(std::string(kSandboxDir) + "/dummy.bin", "data");

  TeCacheSpaceManager &manager = TeCacheSpaceManager::Instance();
  manager.DelCachedFiles(std::string(kSandboxDir) + "/cache", CompileCacheMode::Enable);

  std::ifstream ifs(std::string(kSandboxDir) + "/op_cache.ini");
  const std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
  EXPECT_NE(content.find("adk_version=9.3.1"), std::string::npos);
  EXPECT_NE(content.find("ops_version=9.3.1"), std::string::npos);
  RemoveFile(std::string(kSandboxDir) + "/dummy.bin");
  std::remove((std::string(kSandboxDir) + "/op_cache.ini").c_str());
  rmdir(kSandboxDir);
}

TEST(AscCacheSpaceST, collect_cache_json_files) {
  mkdir(kSandboxDir, 0700);
  mkdir((std::string(kSandboxDir) + "/subdir").c_str(), 0700);
  WriteFile(std::string(kSandboxDir) + "/main.json", "{}");
  WriteFile(std::string(kSandboxDir) + "/main_pre.json", "{}");
  WriteFile(std::string(kSandboxDir) + "/main_mix_aic.json", "{}");
  WriteFile(std::string(kSandboxDir) + "/main_mix_aiv.json", "{}");
  WriteFile(std::string(kSandboxDir) + "/subdir/sub.json", "{}");
  WriteFile(std::string(kSandboxDir) + "/not_json.txt", "{}");

  TeCacheSpaceManager &manager = TeCacheSpaceManager::Instance();
  std::vector<std::string> jsonFiles;
  manager.CollectCacheJsonFileAccessTime(kSandboxDir, jsonFiles);
  EXPECT_GE(jsonFiles.size(), 2U);

  std::multimap<uint64_t, CacheFileSizeInfo> filesStatInfo;
  manager.GetFilesAccessTime(jsonFiles, filesStatInfo);
  EXPECT_GE(filesStatInfo.size(), 2U);

  RemoveFile(std::string(kSandboxDir) + "/main.json");
  RemoveFile(std::string(kSandboxDir) + "/main_pre.json");
  RemoveFile(std::string(kSandboxDir) + "/main_mix_aic.json");
  RemoveFile(std::string(kSandboxDir) + "/main_mix_aiv.json");
  RemoveFile(std::string(kSandboxDir) + "/subdir/sub.json");
  RemoveFile(std::string(kSandboxDir) + "/not_json.txt");
  rmdir((std::string(kSandboxDir) + "/subdir").c_str());
  rmdir(kSandboxDir);
}

TEST(AscCacheSpaceST, get_files_access_time_with_json_list) {
  mkdir(kSandboxDir, 0700);
  WriteFile(std::string(kSandboxDir) + "/main.json", "{\"jsonList\":[{\"jsonFileName\":\"sub.json\"}]}");
  WriteFile(std::string(kSandboxDir) + "/sub.json", "{\"binFileName\":\"kernel\",\"binFileSuffix\":\".o\"}");
  WriteFile(std::string(kSandboxDir) + "/kernel.o", "binary");

  std::vector<std::string> jsonFiles = {std::string(kSandboxDir) + "/main.json"};
  std::multimap<uint64_t, CacheFileSizeInfo> filesStatInfo;
  TeCacheSpaceManager::GetFilesAccessTime(jsonFiles, filesStatInfo);
  EXPECT_EQ(filesStatInfo.size(), 1U);
  EXPECT_EQ(filesStatInfo.begin()->second.totalFileSizeInfos.size(), 3U);

  RemoveFile(std::string(kSandboxDir) + "/main.json");
  RemoveFile(std::string(kSandboxDir) + "/sub.json");
  RemoveFile(std::string(kSandboxDir) + "/kernel.o");
  rmdir(kSandboxDir);
}

TEST(AscCacheSpaceST, get_cache_space_max_size_cfg_env) {
  TeCacheSpaceManager &manager = TeCacheSpaceManager::Instance();
  TeConfigInfo &cfg = TeConfigInfo::Instance();
  const size_t envIndex = static_cast<size_t>(TeConfigInfo::EnvItem::MaxOpCacheSize);
  const std::string savedEnv = cfg.env_item_vec_[envIndex];

  cfg.env_item_vec_[envIndex] = "";
  manager.maxOpCacheSize_ = std::numeric_limits<int64_t>::min();
  manager.remainCacheSizeRatio_ = std::numeric_limits<int64_t>::min();
  EXPECT_GT(manager.GetCacheSpaceMaxSizeCfg(), 0);

  cfg.env_item_vec_[envIndex] = "not_a_number";
  manager.maxOpCacheSize_ = std::numeric_limits<int64_t>::min();
  manager.remainCacheSizeRatio_ = std::numeric_limits<int64_t>::min();
  EXPECT_GT(manager.GetCacheSpaceMaxSizeCfg(), 0);

  cfg.env_item_vec_[envIndex] = savedEnv;
}
}  // namespace fusion
}  // namespace te
