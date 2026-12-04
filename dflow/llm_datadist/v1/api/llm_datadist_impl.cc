/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "llm_datadist_v1.h"
#include "llm_engine_types_v1.h"
#include "common/llm_inner_types.h"
#include "common/llm_file_saver.h"
#include "common/llm_utils.h"
#include "common/common.h"
#include "common/llm_datadist_mem_utils.h"
#include "llm_datadist_internal.h"
#include "common/llm_datadist_common.h"
#include "nlohmann/json.hpp"
#include "acl/acl.h"
#include "common/llm_checker.h"
#include "common/llm_scope_guard.h"
#include "common/def_types.h"
#include <chrono>
#include <condition_variable>
#include <limits>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace llm_datadist {
namespace {
constexpr std::pair<int32_t, int32_t> kDefaultLayerRange{-1, -1};
constexpr uint32_t kMaxTensorIndicesNum = 65536U;
const char *const RESOURCE_CONFIG_PATH = "ge.resourceConfigPath";

std::string RoleToString(LlmRole role) {
  static const std::map<LlmRole, std::string> kRoleToStr{
      {LlmRole::kPrompt, llm::kPrompt},
      {LlmRole::kDecoder, llm::kDecoder},
      {LlmRole::kMix, llm::kMix},
  };
  const auto it = kRoleToStr.find(role);
  return it != kRoleToStr.cend() ? it->second : "";
}

Status ConvertIpInfos(const std::vector<IpInfo> &ip_infos, std::vector<llm::IpInfo> &ret) {
  ret.reserve(ip_infos.size());
  for (const auto &ip_info : ip_infos) {
    llm::IpInfo llm_ip_info;
    LLM_CHK_BOOL_RET_STATUS(ip_info.ip.GetLength() > 0, LLM_PARAM_INVALID, "ip not set");
    LLM_CHK_STATUS_RET_NOLOG(llm::LLMUtils::IpToInt(ip_info.ip.GetString(), llm_ip_info.ip));
    llm_ip_info.port = ip_info.port;
    ret.emplace_back(llm_ip_info);
  }
  return LLM_SUCCESS;
}

Status ConvertClusterInfos(const std::vector<ClusterInfo> &cluster_infos, std::vector<llm::ClusterInfo> &ret) {
  for (size_t i = 0U; i < cluster_infos.size(); ++i) {
    const auto &cluster_info = cluster_infos[i];
    llm::ClusterInfo llm_cluster_info{};
    llm_cluster_info.remote_cluster_id = cluster_info.remote_cluster_id;
    llm_cluster_info.remote_role_type = cluster_info.remote_role_type;
    LLM_CHK_STATUS_RET(ConvertIpInfos(cluster_info.remote_ip_infos, llm_cluster_info.remote_ip_infos),
                       "Failed to parse remote ip info, index = %zu", i);
    LLM_CHK_STATUS_RET(ConvertIpInfos(cluster_info.local_ip_infos, llm_cluster_info.local_ip_infos),
                       "Failed to parse local ip info, index = %zu", i);
    ret.emplace_back(std::move(llm_cluster_info));
  }
  return LLM_SUCCESS;
}

llm::CacheKey ToCacheKey(const CacheIndex &src_cache_index, bool dst_is_cache) {
  llm::CacheKey cache_key{};
  cache_key.prompt_cluster_id = src_cache_index.cluster_id;
  cache_key.prompt_cache_id = src_cache_index.cache_id;
  if (dst_is_cache) {
    cache_key.prompt_batch_index = src_cache_index.batch_index;
  }
  return cache_key;
}

Status ToCacheEntry(const Cache &cache, llm::CacheEntry &cache_entry, size_t device_num) {
  int64_t tensor_size = -1;
  const auto ret = llm::LLMUtils::CalcTensorMemSize(cache.cache_desc.shape,
                                                    static_cast<ge::DataType>(cache.cache_desc.data_type), tensor_size);
  LLM_CHK_BOOL_RET_STATUS((ret == ge::GRAPH_SUCCESS) && (tensor_size >= 0), LLM_PARAM_INVALID,
                          "Failed to calc tensor size, dtype = %d, shape = %s",
                          static_cast<int32_t>(cache.cache_desc.data_type),
                          llm::ToString(cache.cache_desc.shape).c_str());
  LLM_CHK_BOOL_RET_STATUS(tensor_size > 0, LLM_PARAM_INVALID, "empty tensor is not supported, shape = %s",
                          llm::ToString(cache.cache_desc.shape).c_str());
  uint32_t batch_size = 1U;
  if (!cache.cache_desc.shape.empty()) {
    LLM_CHK_BOOL_RET_STATUS(
        cache.cache_desc.shape.front() > 0 && cache.cache_desc.shape.front() <= static_cast<int64_t>(UINT32_MAX),
        LLM_PARAM_INVALID, "Invalid batch dim:%ld in shape", cache.cache_desc.shape.front());
    batch_size = static_cast<uint32_t>(cache.cache_desc.shape.front());
  }
  cache_entry.batch_size = batch_size;
  cache_entry.num_blocks = cache_entry.batch_size;
  const auto expect_num = static_cast<size_t>(cache.cache_desc.num_tensors) * device_num;
  LLM_CHK_BOOL_RET_STATUS(
      cache.tensor_addrs.size() == expect_num, LLM_PARAM_INVALID,
      "cache.tensor_addrs.size():%zu should be equal to cache.cache_desc.num_tensors:%u multiplied by device num:%zu",
      cache.tensor_addrs.size(), cache.cache_desc.num_tensors, device_num);
  for (size_t i = 0U; i < cache.tensor_addrs.size(); ++i) {
    LLM_CHK_BOOL_RET_STATUS(cache.tensor_addrs[i] != 0U, LLM_PARAM_INVALID, "cache.tensor_addrs[%zu] must not be zero",
                            i);
  }
  cache_entry.tensor_size = static_cast<uint64_t>(tensor_size);
  cache_entry.stride = cache_entry.tensor_size / cache_entry.batch_size;
  cache_entry.placement = static_cast<llm::CachePlacement>(cache.cache_desc.placement);
  cache_entry.cache_addrs.reserve(expect_num);
  for (uint32_t i = 0U; i < expect_num; ++i) {
    std::shared_ptr<void> tensor_addr(llm::ValueToPtr(cache.tensor_addrs[i]), [](void *) -> void {});
    cache_entry.cache_addrs.emplace_back(std::move(tensor_addr));
  }
  return LLM_SUCCESS;
}

llm::Cache ToLlmCache(const Cache &cache, size_t device_num) {
  llm::Cache llm_cache;
  llm_cache.cache_id = cache.cache_id;
  llm_cache.per_device_tensor_addrs.resize(device_num);
  auto per_device_num = cache.tensor_addrs.size() / device_num;
  for (size_t device_index = 0U; device_index < device_num; ++device_index) {
    auto begin = device_index * per_device_num;
    for (size_t i = 0U; i < per_device_num; ++i) {
      llm_cache.per_device_tensor_addrs[device_index].emplace_back(cache.tensor_addrs[begin + i]);
    }
  }
  return llm_cache;
}

Status CheckAppointedIndexBudget(const std::pair<int32_t, int32_t> &layer_range, uint32_t tensor_num_per_layer) {
  if (layer_range.first < 0) {
    return LLM_SUCCESS;
  }
  const int64_t span = static_cast<int64_t>(layer_range.second) - static_cast<int64_t>(layer_range.first) + 1;
  LLM_CHK_BOOL_RET_STATUS(span > 0, LLM_PARAM_INVALID, "Invalid layer range span");
  LLM_CHK_BOOL_RET_STATUS(tensor_num_per_layer > 0U, LLM_PARAM_INVALID, "tensor_num_per_layer must be > 0");
  const uint64_t span_u64 = static_cast<uint64_t>(span);
  const uint64_t tensor_num = tensor_num_per_layer;
  LLM_CHK_BOOL_RET_STATUS(span_u64 <= std::numeric_limits<uint64_t>::max() / tensor_num, LLM_PARAM_INVALID,
                          "layer index count overflow");
  const uint64_t indices = span_u64 * tensor_num;
  LLM_CHK_BOOL_RET_STATUS(indices <= kMaxTensorIndicesNum, LLM_PARAM_INVALID,
                          "layer range expands to %lu indices, exceeds max %u", indices, kMaxTensorIndicesNum);
  return LLM_SUCCESS;
}

Status CheckKvCacheExtParam(const KvCacheExtParam &ext_param, bool check_range_same = false) {
  if (ext_param.src_layer_range.first == -1) {
    LLM_CHK_BOOL_RET_STATUS(ext_param.src_layer_range.second == -1, ge::LLM_PARAM_INVALID,
                            "Invalid src layer:[%d,%d], when first is -1, second must be -1.",
                            ext_param.src_layer_range.first, ext_param.src_layer_range.second);
  }
  if (ext_param.dst_layer_range.first == -1) {
    LLM_CHK_BOOL_RET_STATUS(ext_param.dst_layer_range.second == -1, ge::LLM_PARAM_INVALID,
                            "Invalid dst layer:[%d,%d], when first is -1, second must be -1.",
                            ext_param.dst_layer_range.first, ext_param.dst_layer_range.second);
  }
  LLM_CHK_BOOL_RET_STATUS((ext_param.src_layer_range.first >= -1 && ext_param.src_layer_range.second >= -1 &&
                           ext_param.src_layer_range.first <= ext_param.src_layer_range.second),
                          ge::LLM_PARAM_INVALID, "Invalid src layer:[%d,%d], layer need >= -1, and first <= second.",
                          ext_param.src_layer_range.first, ext_param.src_layer_range.second);
  LLM_CHK_BOOL_RET_STATUS((ext_param.dst_layer_range.first >= -1 && ext_param.dst_layer_range.second >= -1 &&
                           ext_param.dst_layer_range.first <= ext_param.dst_layer_range.second),
                          ge::LLM_PARAM_INVALID, "Invalid dst layer:[%d,%d], layer need >= -1, and first <= second.",
                          ext_param.dst_layer_range.first, ext_param.dst_layer_range.second);
  LLM_CHK_BOOL_RET_STATUS((ext_param.tensor_num_per_layer > 0), ge::LLM_PARAM_INVALID,
                          "Invalid tensor_num_per_layer:[%u], tensor_num_per_layer need > 0.",
                          static_cast<uint32_t>(ext_param.tensor_num_per_layer));
  if (check_range_same) {
    LLM_CHK_BOOL_RET_STATUS((ext_param.src_layer_range.first == -1) == (ext_param.dst_layer_range.first == -1),
                            ge::LLM_PARAM_INVALID,
                            "src_layer_range and dst_layer_range must both be default or both be appointed.");
    if (ext_param.src_layer_range.first >= 0) {
      const int64_t src_span = static_cast<int64_t>(ext_param.src_layer_range.second) -
                               static_cast<int64_t>(ext_param.src_layer_range.first);
      const int64_t dst_span = static_cast<int64_t>(ext_param.dst_layer_range.second) -
                               static_cast<int64_t>(ext_param.dst_layer_range.first);
      LLM_CHK_BOOL_RET_STATUS(src_span == dst_span, ge::LLM_PARAM_INVALID,
                              "src_layer_range should keep the same size as dst_layer_range.");
    }
  }
  LLM_CHK_STATUS_RET(CheckAppointedIndexBudget(ext_param.src_layer_range, ext_param.tensor_num_per_layer));
  LLM_CHK_STATUS_RET(CheckAppointedIndexBudget(ext_param.dst_layer_range, ext_param.tensor_num_per_layer));
  return LLM_SUCCESS;
}

static uint64_t GetCacheMaxLayer(const Cache &cache, const KvCacheExtParam &ext_param) {
  uint64_t max_layer = 0U;
  if (cache.cache_desc.num_tensors >= ext_param.tensor_num_per_layer) {
    if (cache.cache_desc.num_tensors % ext_param.tensor_num_per_layer == 0) {
      max_layer = static_cast<uint64_t>(cache.cache_desc.num_tensors / ext_param.tensor_num_per_layer) - 1U;
    } else {
      max_layer = static_cast<uint64_t>(cache.cache_desc.num_tensors / ext_param.tensor_num_per_layer);
    }
  }
  return max_layer;
}

Status CalcIndicesWithValidRanges(const KvCacheExtParam &ext_param, llm::PullCacheParam &pull_cache_param) {
  if (ext_param.src_layer_range.first < 0 || ext_param.dst_layer_range.first < 0) {
    return LLM_SUCCESS;
  }
  const int64_t src_layer_span =
      static_cast<int64_t>(ext_param.src_layer_range.second) - ext_param.src_layer_range.first + 1;
  const int64_t dst_layer_span =
      static_cast<int64_t>(ext_param.dst_layer_range.second) - ext_param.dst_layer_range.first + 1;
  LLM_CHK_BOOL_RET_STATUS(src_layer_span > 0 && dst_layer_span > 0, LLM_PARAM_INVALID, "Invalid layer range span");

  const uint64_t tensor_num = ext_param.tensor_num_per_layer;
  LLM_CHK_BOOL_RET_STATUS(tensor_num > 0U, LLM_PARAM_INVALID, "tensor_num_per_layer must be > 0");
  LLM_CHK_BOOL_RET_STATUS(static_cast<uint64_t>(src_layer_span) <= std::numeric_limits<uint64_t>::max() / tensor_num,
                          LLM_PARAM_INVALID, "src index count overflow");
  LLM_CHK_BOOL_RET_STATUS(
      static_cast<uint64_t>(ext_param.src_layer_range.first) <= std::numeric_limits<uint64_t>::max() / tensor_num,
      LLM_PARAM_INVALID, "src index begin overflow");
  uint64_t indices_beg = static_cast<uint64_t>(ext_param.src_layer_range.first) * tensor_num;
  uint64_t range = static_cast<uint64_t>(src_layer_span) * tensor_num;
  LLM_CHK_BOOL_RET_STATUS(range <= kMaxTensorIndicesNum, LLM_PARAM_INVALID,
                          "src_tensor_indices count (%lu) exceeds max (%u)", range, kMaxTensorIndicesNum);
  LLM_CHK_BOOL_RET_STATUS(indices_beg <= std::numeric_limits<uint64_t>::max() - range, LLM_PARAM_INVALID,
                          "src index end overflow");
  pull_cache_param.src_tensor_indices.reserve(pull_cache_param.src_tensor_indices.size() + range);
  for (uint64_t i = 0U; i < range; i++) {
    pull_cache_param.src_tensor_indices.push_back(indices_beg + i);
  }

  LLM_CHK_BOOL_RET_STATUS(static_cast<uint64_t>(dst_layer_span) <= std::numeric_limits<uint64_t>::max() / tensor_num,
                          LLM_PARAM_INVALID, "dst index count overflow");
  LLM_CHK_BOOL_RET_STATUS(
      static_cast<uint64_t>(ext_param.dst_layer_range.first) <= std::numeric_limits<uint64_t>::max() / tensor_num,
      LLM_PARAM_INVALID, "dst index begin overflow");
  indices_beg = static_cast<uint64_t>(ext_param.dst_layer_range.first) * tensor_num;
  range = static_cast<uint64_t>(dst_layer_span) * tensor_num;
  LLM_CHK_BOOL_RET_STATUS(range <= kMaxTensorIndicesNum, LLM_PARAM_INVALID,
                          "dst_tensor_indices count (%lu) exceeds max (%u)", range, kMaxTensorIndicesNum);
  LLM_CHK_BOOL_RET_STATUS(indices_beg <= std::numeric_limits<uint64_t>::max() - range, LLM_PARAM_INVALID,
                          "dst index end overflow");
  pull_cache_param.dst_tensor_indices.reserve(pull_cache_param.dst_tensor_indices.size() + range);
  for (uint64_t i = 0U; i < range; i++) {
    pull_cache_param.dst_tensor_indices.push_back(indices_beg + i);
  }
  return LLM_SUCCESS;
}

struct EngineSnapshot {
  std::shared_ptr<llm::LLMDataDist> dist;
  std::vector<int32_t> device_ids;
  LlmRole role;
};
}  // namespace

class LlmDataDist::LlmDataDistImpl {
 public:
  explicit LlmDataDistImpl(const uint64_t cluster_id, LlmRole role)
      : llm_data_dist_(nullptr), role_(role), cluster_id_(cluster_id) {}
  ~LlmDataDistImpl() = default;

  Status Initialize(const std::map<AscendString, AscendString> &options);
  void Finalize();

  Status SetRole(LlmRole role, const std::map<AscendString, AscendString> &options);

  Status LinkLlmClusters(const std::vector<ClusterInfo> &clusters, std::vector<Status> &rets, int32_t timeout) const;

  Status UnlinkLlmClusters(const std::vector<ClusterInfo> &clusters, std::vector<Status> &rets, int32_t timeout,
                           bool force_flag) const;

  Status AllocateCache(const CacheDesc &cache_desc, Cache &cache) const;

  Status DeallocateCache(int64_t cache_id) const;

  Status PullKvCache(const CacheIndex &src_cache_index, const Cache &dst_cache, uint32_t batch_index, int64_t size,
                     const KvCacheExtParam &ext_param) const;

  Status PullKvBlocks(const CacheIndex &src_cache_index, const Cache &dst_cache,
                      const std::vector<uint64_t> &src_blocks, const std::vector<uint64_t> &dst_blocks,
                      const KvCacheExtParam &dst_param) const;

  Status CopyKvCache(const Cache &src_cache, const Cache &dst_cache, uint32_t src_batch_index, uint32_t dst_batch_index,
                     uint64_t offset, int64_t size) const;
  Status CopyKvBlocks(const Cache &src_cache, const Cache &dst_cache, const std::vector<uint64_t> &src_blocks,
                      const std::vector<std::vector<uint64_t>> &dst_blocks_list) const;

  Status PushKvCache(const Cache &src_cache, const CacheIndex &dst_cache_index, uint32_t src_batch_index = 0U,
                     int64_t size = -1, const KvCacheExtParam &ext_param = {});

  Status PushKvBlocks(const Cache &src_cache, const CacheIndex &dst_cache_index,
                      const std::vector<uint64_t> &src_blocks, const std::vector<uint64_t> &dst_blocks,
                      const KvCacheExtParam &ext_param = {});

 private:
  Status InitNumaConfig(std::map<AscendString, AscendString> &options);
  static Status ParseBufConfig(std::map<AscendString, AscendString> &options);
  static Status SwapKvBlocks(const Cache &src_cache, const Cache &dst_cache, const std::vector<uint64_t> &src_blocks,
                             const std::vector<std::vector<uint64_t>> &dst_blocks_list, uint64_t block_size,
                             const EngineSnapshot &snapshot, uint64_t src_num_blocks, uint64_t dst_num_blocks);
  static Status PushData(const std::shared_ptr<llm::LLMDataDist> &llm_data_dist, const Cache &src_cache,
                         const KvCacheExtParam &ext_param, llm::TransferCacheConfig &transfer_cache_config,
                         llm::TransferBlockConfig &transfer_block_config);

  EngineSnapshot AcquireSnapshot() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return {llm_data_dist_, device_ids_, role_};
  }

  mutable std::mutex mutex_;
  std::condition_variable cv_;
  bool finalizing_ = false;
  std::shared_ptr<llm::LLMDataDist> llm_data_dist_;
  LlmRole role_;
  uint64_t cluster_id_;
  std::vector<int32_t> device_ids_;
};

Status LlmDataDist::LlmDataDistImpl::Initialize(const std::map<AscendString, AscendString> &options) {
  std::lock_guard<std::mutex> lk(mutex_);
  LLM_CHK_BOOL_RET_STATUS(!finalizing_, ge::FAILED, "Finalize is in progress");
  LLM_CHK_BOOL_RET_SPECIAL_STATUS((llm_data_dist_ != nullptr && llm_data_dist_->IsInitialized()), LLM_SUCCESS,
                                  "Already initialized");
  const auto &role_str = RoleToString(role_);
  LLM_CHK_BOOL_RET_STATUS((!role_str.empty()), LLM_PARAM_INVALID, "Invalid role: %d", static_cast<int32_t>(role_));
  LLM_DISMISSABLE_GUARD(clear_guard, [this]() { device_ids_.clear(); });
  LLM_CHK_STATUS_RET(llm::LLMUtils::ParseDeviceId(options, device_ids_, llm_datadist::OPTION_DEVICE_ID),
                     "Failed to get device_id from options");
  LLM_CHK_BOOL_RET_STATUS(!device_ids_.empty(), ge::LLM_PARAM_INVALID, "option %s cannot be empty.",
                          llm_datadist::OPTION_DEVICE_ID);
  auto init_options = options;
  // set ge.exec.deviceId
  init_options[ge::OPTION_EXEC_DEVICE_ID] = init_options[llm_datadist::OPTION_DEVICE_ID];
  if (init_options.find(ge::OPTION_SESSION_DEVICE_ID) == init_options.end()) {
    // ensure array index before.
    init_options[ge::OPTION_SESSION_DEVICE_ID] = std::to_string(device_ids_[0U]).c_str();
  }
  init_options[llm::LLM_OPTION_ROLE] = role_str.c_str();
  ge::AscendString local_comm_res;
  const auto &rank_it = init_options.find(llm_datadist::OPTION_LOCAL_COMM_RES);
  if (rank_it != init_options.cend()) {
    local_comm_res = rank_it->second;
  }

  const auto it_cluster_info = init_options.find(llm::LLM_OPTION_CLUSTER_INFO);
  if (it_cluster_info == init_options.cend()) {
    bool need_listen_ip = role_ == LlmRole::kPrompt;
    LLM_CHK_STATUS_RET(
        llm::LLMUtils::GenerateClusterInfo(cluster_id_, need_listen_ip, device_ids_.size(), init_options),
        "Failed to generate cluster info");
  }
  const auto it_numa_config = init_options.find(RESOURCE_CONFIG_PATH);
  if (it_numa_config == init_options.cend()) {
    LLM_CHK_STATUS_RET(InitNumaConfig(init_options), "Failed to generate numa config");
  }
  LLM_CHK_STATUS_RET(ParseBufConfig(init_options), "Failed to parse buf config");

  auto dist = std::make_shared<llm::LLMDataDist>(cluster_id_);
  LLM_CHECK_NOTNULL(dist);
  LLM_CHK_STATUS_RET(dist->LLMDataDistInitialize(init_options), "Failed to initialize LLMDataDist.");
  llm_data_dist_ = std::move(dist);
  LLM_DISMISS_GUARD(clear_guard);
  return ge::SUCCESS;
}

void LlmDataDist::LlmDataDistImpl::Finalize() {
  std::shared_ptr<llm::LLMDataDist> dist;
  {
    std::unique_lock<std::mutex> lk(mutex_);
    cv_.wait(lk, [this]() { return !finalizing_; });
    if (llm_data_dist_ == nullptr) {
      return;
    }
    finalizing_ = true;
    dist = std::move(llm_data_dist_);
    device_ids_.clear();
  }
  // Do not drain while holding mutex_: SetRole updates role_ under the same lock.
  LLM_MAKE_GUARD(clear_finalizing, [this]() {
    std::lock_guard<std::mutex> lk(mutex_);
    finalizing_ = false;
    cv_.notify_all();
  });
  // In-flight calls keep their own shared_ptr. Wait until they finish, then let ~Impl finalize.
  // Calling LLMDataDistFinalize here would tear the engine down under those calls.
  while ((dist != nullptr) && (dist.use_count() > 1)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  dist.reset();
}

Status LlmDataDist::LlmDataDistImpl::InitNumaConfig(std::map<AscendString, AscendString> &options) {
  const auto numa_config_str = llm::LLMUtils::GenerateNumaConfig(device_ids_);
  std::stringstream ss;
  ss << "stub_numa_config_" << static_cast<int32_t>(role_) << "_";
  for (size_t i = 0; i < device_ids_.size(); ++i) {
    ss << device_ids_[i];
    if (i != device_ids_.size() - 1U) {
      ss << "_";
    }
  }
  ss << ".json";
  const auto file_name = ss.str();
  std::string temp_dir;
  LLM_CHK_STATUS_RET(llm::LLMFileSaver::CreateSecureTempDir(temp_dir), "Failed to create secure temp dir for numa");
  std::string path;
  LLM_CHK_STATUS_RET(
      llm::LLMFileSaver::WriteSecureTempFile(temp_dir, file_name, numa_config_str.data(), numa_config_str.size(), path),
      "Failed to write numa_config.json");
  options[RESOURCE_CONFIG_PATH] = path.c_str();
  LLMLOGI("numa_config save to %s", path.c_str());
  return LLM_SUCCESS;
}

Status LlmDataDist::LlmDataDistImpl::ParseBufConfig(std::map<AscendString, AscendString> &options) {
  constexpr char kKeyBufSize[] = "buf_pool_size";
  const auto it = options.find(OPTION_BUF_POOL_CFG);
  if (it == options.cend()) {
    LLMLOGI("Option %s not set.", OPTION_BUF_POOL_CFG);
    return LLM_SUCCESS;
  }

  const std::string buf_cfg_str = it->second.GetString();
  LLM_CHK_BOOL_RET_STATUS(!buf_cfg_str.empty(), LLM_PARAM_INVALID,
                          "Buffer pool config cannot be empty while this option is set.");
  try {
    nlohmann::json cfg_json = nlohmann::json::parse(buf_cfg_str);
    if (cfg_json.contains(kKeyBufSize)) {
      LLM_CHK_BOOL_RET_STATUS(cfg_json.at(kKeyBufSize).is_number_unsigned(), LLM_PARAM_INVALID,
                              "buf_pool_size is not an unsigned integer: config = %s", buf_cfg_str.c_str());
      const auto buf_size = cfg_json.at(kKeyBufSize).get<size_t>();
      LLM_CHK_BOOL_RET_STATUS(buf_size > 0, LLM_PARAM_INVALID, "check buf_pool_size > 0 failed, config = %s",
                              buf_cfg_str.c_str());
      options[ge::OPTION_FLOW_GRAPH_MEMORY_MAX_SIZE] = std::to_string(buf_size).c_str();
      LLMLOGI("set %s by buf_pool_size = %zu", ge::OPTION_FLOW_GRAPH_MEMORY_MAX_SIZE, buf_size);
      (void)cfg_json.erase(kKeyBufSize);
      if (cfg_json.empty()) {
        LLMLOGI("only buf_pool_size was set, remove option: %s", OPTION_BUF_POOL_CFG);
        (void)options.erase(it);
      }
    }
  } catch (const nlohmann::json::exception &e) {
    LLMLOGE(LLM_PARAM_INVALID, "Parse option %s, exception = %s", OPTION_BUF_POOL_CFG, e.what());
    return LLM_PARAM_INVALID;
  }
  return LLM_SUCCESS;
}

Status LlmDataDist::LlmDataDistImpl::LinkLlmClusters(const std::vector<ClusterInfo> &clusters,
                                                     std::vector<Status> &rets, int32_t timeout) const {
  const auto snapshot = AcquireSnapshot();
  LLM_CHK_BOOL_RET_STATUS((snapshot.dist != nullptr && snapshot.dist->IsInitialized()), ge::FAILED,
                          "LlmDataDist is not initialized");
  LLM_CHK_BOOL_RET_STATUS(timeout > 0, LLM_PARAM_INVALID, "Check timeout (%d) > 0 failed", timeout);
  std::vector<llm::ClusterInfo> cluster_infos;
  LLM_CHK_STATUS_RET(ConvertClusterInfos(clusters, cluster_infos), "Failed to parse cluster info");
  return snapshot.dist->LinkClusters(cluster_infos, rets, timeout);
}

Status LlmDataDist::LlmDataDistImpl::UnlinkLlmClusters(const std::vector<ClusterInfo> &clusters,
                                                       std::vector<Status> &rets, int32_t timeout,
                                                       bool force_flag) const {
  const auto snapshot = AcquireSnapshot();
  LLM_CHK_BOOL_RET_STATUS((snapshot.dist != nullptr && snapshot.dist->IsInitialized()), ge::FAILED,
                          "LlmDataDist is not initialized");
  LLM_CHK_BOOL_RET_STATUS(timeout > 0, LLM_PARAM_INVALID, "Check timeout (%d) > 0 failed", timeout);
  std::vector<llm::ClusterInfo> cluster_infos;
  LLM_CHK_STATUS_RET(ConvertClusterInfos(clusters, cluster_infos), "Failed to unlink clusters");
  return snapshot.dist->UnlinkClusters(cluster_infos, rets, timeout, force_flag);
}

Status LlmDataDist::LlmDataDistImpl::AllocateCache(const CacheDesc &cache_desc, Cache &cache) const {
  const auto snapshot = AcquireSnapshot();
  LLM_CHK_BOOL_RET_STATUS((snapshot.dist != nullptr && snapshot.dist->IsInitialized()), ge::FAILED,
                          "LlmDataDist is not initialized");
  LLM_CHK_BOOL_RET_STATUS(cache_desc.num_tensors > 0, LLM_PARAM_INVALID, "num_tensors should be bigger than zero.");
  llm::CacheDesc internal_cache_desc{};
  internal_cache_desc.num_tensors = cache_desc.num_tensors;
  internal_cache_desc.data_type = static_cast<ge::DataType>(cache_desc.data_type);
  internal_cache_desc.shape = cache_desc.shape;
  internal_cache_desc.placement = static_cast<uint32_t>(cache_desc.placement);
  internal_cache_desc.seq_len_dim_index = 0;
  // is_blocks is only used in cache_manager, not cache_engine
  llm::Cache internal_cache{};
  LLM_CHK_STATUS_RET_NOLOG(snapshot.dist->AllocateCache(internal_cache_desc, internal_cache));
  cache.cache_id = internal_cache.cache_id;
  for (const auto &device_addrs : internal_cache.per_device_tensor_addrs) {
    cache.tensor_addrs.insert(cache.tensor_addrs.end(), device_addrs.begin(), device_addrs.end());
  }
  cache.cache_desc = cache_desc;
  return LLM_SUCCESS;
}

Status LlmDataDist::LlmDataDistImpl::DeallocateCache(int64_t cache_id) const {
  const auto snapshot = AcquireSnapshot();
  LLM_CHK_BOOL_RET_STATUS((snapshot.dist != nullptr && snapshot.dist->IsInitialized()), ge::FAILED,
                          "LlmDataDist is not initialized");
  return snapshot.dist->DeallocateCache(cache_id);
}

Status LlmDataDist::LlmDataDistImpl::CopyKvBlocks(const Cache &src_cache, const Cache &dst_cache,
                                                  const std::vector<uint64_t> &src_blocks,
                                                  const std::vector<std::vector<uint64_t>> &dst_blocks_list) const {
  const auto snapshot = AcquireSnapshot();
  LLM_CHK_BOOL_RET_STATUS((snapshot.dist != nullptr && snapshot.dist->IsInitialized()), ge::FAILED,
                          "LlmDataDist is not initialized");
  LLM_CHK_BOOL_RET_STATUS(!snapshot.device_ids.empty(), ge::FAILED, "device_ids is empty");
  LLM_CHK_BOOL_RET_STATUS((!src_blocks.empty()), LLM_PARAM_INVALID, "src_blocks is empty");
  LLM_CHK_BOOL_RET_STATUS((!dst_blocks_list.empty()), LLM_PARAM_INVALID, "dst_blocks_list is empty");
  LLM_CHK_BOOL_RET_STATUS(src_cache.cache_desc.num_tensors == dst_cache.cache_desc.num_tensors, LLM_PARAM_INVALID,
                          "num_tensors mismatch, src = %u, dst = %u", src_cache.cache_desc.num_tensors,
                          dst_cache.cache_desc.num_tensors);
  llm::CacheEntry src_cache_entry{};
  llm::CacheEntry dst_cache_entry{};
  LLM_CHK_STATUS_RET(ToCacheEntry(src_cache, src_cache_entry, snapshot.device_ids.size()), "Failed to check src cache");
  LLM_CHK_STATUS_RET(ToCacheEntry(dst_cache, dst_cache_entry, snapshot.device_ids.size()), "Failed to check dst cache");
  LLM_CHK_BOOL_RET_STATUS(src_cache_entry.cache_addrs.size() == dst_cache_entry.cache_addrs.size(), LLM_PARAM_INVALID,
                          "cache_addrs size mismatch");
  LLM_CHK_BOOL_RET_STATUS(src_cache_entry.stride == dst_cache_entry.stride, LLM_PARAM_INVALID,
                          "block size mismatches, src = %lu, dst = %lu", src_cache_entry.stride,
                          dst_cache_entry.stride);
  if (src_cache.cache_desc.placement == dst_cache.cache_desc.placement) {
    LLM_CHK_BOOL_RET_STATUS(src_cache.cache_desc.placement != CachePlacement::kHost, LLM_PARAM_INVALID,
                            "H2H copy is not supported");
    llm::CopyCacheParam copy_cache_param{};
    copy_cache_param.src_cache_id = src_cache.cache_id;
    copy_cache_param.dst_cache_id = dst_cache.cache_id;
    copy_cache_param.mbuf_involved = true;
    for (size_t i = 0U; i < dst_blocks_list.size(); ++i) {
      const auto &dst_blocks = dst_blocks_list[i];
      LLM_CHK_BOOL_RET_STATUS(src_blocks.size() == dst_blocks.size(), LLM_PARAM_INVALID,
                              "number of blocks mismatches, src = %zu, dst = %zu, index = %zu", src_blocks.size(),
                              dst_blocks.size(), i);
      copy_cache_param.copy_block_infos.clear();
      for (size_t k = 0U; k < src_blocks.size(); ++k) {
        copy_cache_param.copy_block_infos.emplace_back(src_blocks[k], dst_blocks[k]);
      }
      LLM_CHK_STATUS_RET(
          snapshot.dist->CopyCache(src_cache_entry, dst_cache_entry, copy_cache_param, snapshot.device_ids),
          "[Copy][%ld->%ld] failed", src_cache.cache_id, dst_cache.cache_id);
      LLMLOGI("src_cache_id = %ld, dst_cache_id = %ld, dst_block_index = %zu copy blocks success", src_cache.cache_id,
              dst_cache.cache_id, i);
    }
  } else {
    LLM_CHK_STATUS_RET(SwapKvBlocks(src_cache, dst_cache, src_blocks, dst_blocks_list, src_cache_entry.stride, snapshot,
                                    src_cache_entry.num_blocks, dst_cache_entry.num_blocks),
                       "CopyKvBlocks by swap blocks failed");
  }
  return LLM_SUCCESS;
}

Status LlmDataDist::LlmDataDistImpl::SwapKvBlocks(const Cache &src_cache, const Cache &dst_cache,
                                                  const std::vector<uint64_t> &src_blocks,
                                                  const std::vector<std::vector<uint64_t>> &dst_blocks_list,
                                                  uint64_t block_size, const EngineSnapshot &snapshot,
                                                  uint64_t src_num_blocks, uint64_t dst_num_blocks) {
  constexpr uint32_t kSwapIn = 0;
  constexpr uint32_t kSwapOut = 1;
  auto swap_type = src_cache.cache_desc.placement == CachePlacement::kHost ? kSwapIn : kSwapOut;
  const uint64_t kMaxBlockIndex = static_cast<uint64_t>(INT64_MAX);
  LLM_CHK_BOOL_RET_STATUS(dst_blocks_list.empty() || src_blocks.size() <= SIZE_MAX / dst_blocks_list.size(),
                          LLM_PARAM_INVALID, "block mapping size overflow");
  llm::Cache src_llm_cache = ToLlmCache(src_cache, snapshot.device_ids.size());
  llm::Cache dst_llm_cache = ToLlmCache(dst_cache, snapshot.device_ids.size());
  std::vector<std::pair<int64_t, int64_t>> block_mapping;
  block_mapping.reserve(src_blocks.size() * dst_blocks_list.size());
  for (size_t i = 0U; i < dst_blocks_list.size(); ++i) {
    const auto &dst_blocks = dst_blocks_list[i];
    LLM_CHK_BOOL_RET_STATUS(src_blocks.size() == dst_blocks.size(), LLM_PARAM_INVALID,
                            "number of blocks mismatches, "
                            "src = %zu, dst = %zu, dst_index = %zu",
                            src_blocks.size(), dst_blocks.size(), i);
    for (size_t k = 0U; k < src_blocks.size(); ++k) {
      LLM_CHK_BOOL_RET_STATUS(src_blocks[k] <= kMaxBlockIndex && dst_blocks[k] <= kMaxBlockIndex, LLM_PARAM_INVALID,
                              "block index must be <= INT64_MAX");
      LLM_CHK_BOOL_RET_STATUS(src_blocks[k] < src_num_blocks, LLM_PARAM_INVALID, "src_block %lu out of range [0, %lu)",
                              src_blocks[k], src_num_blocks);
      LLM_CHK_BOOL_RET_STATUS(dst_blocks[k] < dst_num_blocks, LLM_PARAM_INVALID, "dst_block %lu out of range [0, %lu)",
                              dst_blocks[k], dst_num_blocks);
      block_mapping.emplace_back(static_cast<int64_t>(src_blocks[k]), static_cast<int64_t>(dst_blocks[k]));
    }
  }
  const auto ret = snapshot.dist->SwapBlocks(src_llm_cache, dst_llm_cache, block_size, swap_type, block_mapping);
  LLM_CHK_BOOL_RET_STATUS(ret == LLM_SUCCESS, ret, "invoke SwapBlocks failed");
  return LLM_SUCCESS;
}

Status LlmDataDist::LlmDataDistImpl::CopyKvCache(const Cache &src_cache, const Cache &dst_cache,
                                                 uint32_t src_batch_index, uint32_t dst_batch_index, uint64_t offset,
                                                 int64_t size) const {
  const auto snapshot = AcquireSnapshot();
  LLM_CHK_BOOL_RET_STATUS((snapshot.dist != nullptr && snapshot.dist->IsInitialized()), ge::FAILED,
                          "LlmDataDist is not initialized");
  LLM_CHK_BOOL_RET_STATUS(!snapshot.device_ids.empty(), ge::FAILED, "device_ids is empty");
  LLM_CHK_BOOL_RET_STATUS(src_cache.cache_desc.num_tensors == dst_cache.cache_desc.num_tensors, LLM_PARAM_INVALID,
                          "num_tensors mismatch, src = %u, dst = %u", src_cache.cache_desc.num_tensors,
                          dst_cache.cache_desc.num_tensors);
  llm::CacheEntry src_cache_entry{};
  llm::CacheEntry dst_cache_entry{};
  LLM_CHK_BOOL_RET_STATUS(src_cache.cache_desc.placement != CachePlacement::kHost, LLM_PARAM_INVALID,
                          "[Copy][%ld->%ld] failed, neither H2D nor H2H copy is supported", src_cache.cache_id,
                          dst_cache.cache_id);
  LLM_CHK_STATUS_RET(ToCacheEntry(src_cache, src_cache_entry, snapshot.device_ids.size()), "Failed to check src cache");
  LLM_CHK_STATUS_RET(ToCacheEntry(dst_cache, dst_cache_entry, snapshot.device_ids.size()), "Failed to check dst cache");
  LLM_CHK_BOOL_RET_STATUS(src_cache_entry.cache_addrs.size() == dst_cache_entry.cache_addrs.size(), LLM_PARAM_INVALID,
                          "cache_addrs size mismatch");
  LLM_CHK_BOOL_RET_STATUS((size == -1) || (size > 0), LLM_PARAM_INVALID, "size must > 0 or == -1, but size = %ld",
                          size);
  llm::CopyCacheParam copy_cache_param{};
  copy_cache_param.src_cache_id = src_cache.cache_id;
  copy_cache_param.src_batch_index = src_batch_index;
  copy_cache_param.dst_cache_id = dst_cache.cache_id;
  copy_cache_param.dst_batch_index = dst_batch_index;
  copy_cache_param.offset = offset;
  copy_cache_param.size = size;
  copy_cache_param.mbuf_involved = true;
  LLM_CHK_STATUS_RET(snapshot.dist->CopyCache(src_cache_entry, dst_cache_entry, copy_cache_param, snapshot.device_ids),
                     "[Copy][%ld->%ld] failed", src_cache.cache_id, dst_cache.cache_id);
  LLMLOGI("[CopyKvBlocks][%ld->%ld] success", src_cache.cache_id, dst_cache.cache_id);
  return LLM_SUCCESS;
}

Status LlmDataDist::LlmDataDistImpl::PullKvBlocks(const CacheIndex &src_cache_index, const Cache &dst_cache,
                                                  const std::vector<uint64_t> &src_blocks,
                                                  const std::vector<uint64_t> &dst_blocks,
                                                  const KvCacheExtParam &dst_param) const {
  const auto snapshot = AcquireSnapshot();
  LLM_CHK_BOOL_RET_STATUS((snapshot.dist != nullptr && snapshot.dist->IsInitialized()), ge::FAILED,
                          "LlmDataDist is not initialized");
  LLM_CHK_BOOL_RET_STATUS(dst_cache.cache_desc.num_tensors <= kMaxTensorIndicesNum, LLM_PARAM_INVALID,
                          "num_tensors (%u) exceeds max (%u)", dst_cache.cache_desc.num_tensors, kMaxTensorIndicesNum);
  llm::PullCacheParam pull_cache_param{};
  LLM_CHK_BOOL_RET_STATUS(src_cache_index.batch_index == 0U, LLM_PARAM_INVALID,
                          "invalid src_cache_index.batch_index (%u), only 0 is supported in pull block",
                          src_cache_index.batch_index);

  LLM_CHK_STATUS_RET(CheckKvCacheExtParam(dst_param));

  pull_cache_param.prompt_blocks = src_blocks;
  pull_cache_param.decoder_blocks = dst_blocks;
  pull_cache_param.tensor_num_per_layer = dst_param.tensor_num_per_layer;
  LLM_CHK_STATUS_RET(CalcIndicesWithValidRanges(dst_param, pull_cache_param));
  return snapshot.dist->PullBlocks(dst_cache.cache_id, ToCacheKey(src_cache_index, dst_blocks.empty()),
                                   pull_cache_param);
}

Status LlmDataDist::LlmDataDistImpl::PullKvCache(const CacheIndex &src_cache_index, const Cache &dst_cache,
                                                 uint32_t batch_index, int64_t size,
                                                 const KvCacheExtParam &ext_param) const {
  const auto snapshot = AcquireSnapshot();
  LLM_CHK_BOOL_RET_STATUS((snapshot.dist != nullptr && snapshot.dist->IsInitialized()), ge::FAILED,
                          "LlmDataDist is not initialized");
  LLM_CHK_BOOL_RET_STATUS(dst_cache.cache_desc.num_tensors <= kMaxTensorIndicesNum, LLM_PARAM_INVALID,
                          "num_tensors (%u) exceeds max (%u)", dst_cache.cache_desc.num_tensors, kMaxTensorIndicesNum);
  LLM_CHK_BOOL_RET_STATUS((size == -1) || (size > 0), LLM_PARAM_INVALID, "Invalid size (%ld), size must = -1 or > 0",
                          size);

  LLM_CHK_STATUS_RET(CheckKvCacheExtParam(ext_param));

  llm::PullCacheParam pull_cache_param{};
  pull_cache_param.batch_index = batch_index;
  pull_cache_param.size = size;
  pull_cache_param.tensor_num_per_layer = ext_param.tensor_num_per_layer;
  LLM_CHK_STATUS_RET(CalcIndicesWithValidRanges(ext_param, pull_cache_param));
  return snapshot.dist->PullCache(dst_cache.cache_id, ToCacheKey(src_cache_index, true), pull_cache_param);
}

Status LlmDataDist::LlmDataDistImpl::SetRole(LlmRole role, const std::map<AscendString, AscendString> &options) {
  const auto snapshot = AcquireSnapshot();
  LLM_CHK_BOOL_RET_STATUS((snapshot.dist != nullptr && snapshot.dist->IsInitialized()), ge::FAILED,
                          "LlmDataDist is not initialized");
  const auto &role_str = RoleToString(role);
  LLM_CHK_BOOL_RET_STATUS((!role_str.empty()), LLM_PARAM_INVALID, "Invalid role: %d", static_cast<int32_t>(role));
  std::map<std::string, std::string> switch_options;
  for (const auto &key_and_value : options) {
    (void)switch_options.emplace(key_and_value.first.GetString(), key_and_value.second.GetString());
  }
  uint32_t ip_int = 0U;
  uint32_t port = 0U;
  const auto &iter = options.find(llm_datadist::OPTION_LISTEN_IP_INFO);
  if (iter != options.cend()) {
    LLMLOGI("Target role:%s listen option %s=%s", role_str.c_str(), llm_datadist::OPTION_LISTEN_IP_INFO,
            iter->second.GetString());
    LLM_CHK_STATUS_RET(llm::LLMUtils::ParseListenIpInfo(options, ip_int, port), "Failed to parse listen ip info");
    switch_options[llm::kLlmOptionListenIp] = std::to_string(ip_int);
    switch_options[llm::kLlmOptionListenPort] = std::to_string(port);
  }
  const auto ret = snapshot.dist->SwitchRole(role_str, switch_options);
  const auto prev_role = RoleToString(snapshot.role);
  LLM_CHK_BOOL_RET_STATUS(ret == LLM_SUCCESS, ret, "[SetRole] failed, prev_role = %s, target_role = %s",
                          prev_role.c_str(), role_str.c_str());
  LLMLOGI("[SetRole] success, prev_role = %s, target_role = %s", prev_role.c_str(), role_str.c_str());
  {
    std::lock_guard<std::mutex> lk(mutex_);
    role_ = role;
  }
  return LLM_SUCCESS;
}

Status LlmDataDist::LlmDataDistImpl::PushData(const std::shared_ptr<llm::LLMDataDist> &llm_data_dist,
                                              const Cache &src_cache, const KvCacheExtParam &ext_param,
                                              llm::TransferCacheConfig &transfer_cache_config,
                                              llm::TransferBlockConfig &transfer_block_config) {
  const int64_t src_layer_index = ext_param.src_layer_range.first;
  const int64_t dst_layer_index = ext_param.dst_layer_range.first;
  if (src_layer_index >= 0 && (ext_param.src_layer_range.first == ext_param.src_layer_range.second)) {
    transfer_cache_config.layer_index = static_cast<uint64_t>(src_layer_index);
    transfer_cache_config.dst_layer_index = static_cast<uint64_t>(dst_layer_index);
    return llm_data_dist->TransferCache(0U, transfer_cache_config, transfer_block_config);
  }
  uint64_t cache_max_layer = 0U;
  uint64_t src_layer_u64 = 0U;
  uint64_t dst_layer_u64 = 0U;
  if (src_layer_index < 0) {
    src_layer_u64 = 0U;
    dst_layer_u64 = 0U;
    cache_max_layer = GetCacheMaxLayer(src_cache, ext_param);
  } else {
    src_layer_u64 = static_cast<uint64_t>(src_layer_index);
    dst_layer_u64 = static_cast<uint64_t>(dst_layer_index);
    cache_max_layer = static_cast<uint64_t>(ext_param.src_layer_range.second);
  }
  LLM_CHK_BOOL_RET_STATUS(src_layer_u64 <= cache_max_layer, LLM_PARAM_INVALID, "src layer %lu exceeds max layer %lu",
                          src_layer_u64, cache_max_layer);
  const uint64_t layer_count = cache_max_layer - src_layer_u64 + 1U;
  const uint64_t tensor_num = ext_param.tensor_num_per_layer;
  LLM_CHK_BOOL_RET_STATUS(
      (tensor_num > 0U) && (layer_count <= static_cast<uint64_t>(kMaxTensorIndicesNum) / tensor_num), LLM_PARAM_INVALID,
      "push layer count %lu with tensor_num_per_layer %lu exceeds max %u", layer_count, tensor_num,
      kMaxTensorIndicesNum);
  for (; src_layer_u64 <= cache_max_layer; ++src_layer_u64, ++dst_layer_u64) {
    transfer_cache_config.layer_index = src_layer_u64;
    transfer_cache_config.dst_layer_index = dst_layer_u64;
    const auto ret = llm_data_dist->TransferCache(0U, transfer_cache_config, transfer_block_config);
    LLM_CHK_STATUS_RET(ret, "[PushKvCache] failed, src_layer_index = %lu.", src_layer_u64);
  }
  return LLM_SUCCESS;
}

Status LlmDataDist::LlmDataDistImpl::PushKvCache(const Cache &src_cache, const CacheIndex &dst_cache_index,
                                                 uint32_t src_batch_index, int64_t size,
                                                 const KvCacheExtParam &ext_param) {
  const auto snapshot = AcquireSnapshot();
  LLM_CHK_BOOL_RET_STATUS((snapshot.dist != nullptr && snapshot.dist->IsInitialized()), ge::FAILED,
                          "LlmDataDist is not initialized");
  LLM_CHK_BOOL_RET_STATUS(src_cache.cache_desc.num_tensors <= kMaxTensorIndicesNum, LLM_PARAM_INVALID,
                          "num_tensors (%u) exceeds max (%u)", src_cache.cache_desc.num_tensors, kMaxTensorIndicesNum);
  LLM_CHK_BOOL_RET_STATUS(src_cache.cache_desc.placement == CachePlacement::kDevice, LLM_PARAM_INVALID,
                          "Only support push to device cache");
  LLM_CHK_BOOL_RET_STATUS((size == -1), LLM_PARAM_INVALID, "Invalid size (%ld), size only support -1 currently.", size);

  LLM_CHK_STATUS_RET(CheckKvCacheExtParam(ext_param, true));
  LLM_CHK_BOOL_RET_STATUS(((ext_param.src_layer_range.first >= 0) ||
                           (ext_param.src_layer_range.first == -1 && src_cache.cache_desc.num_tensors > 0)),
                          LLM_PARAM_INVALID, "Invalid src layer:%d, layer need >= 0, or -1 with valid num_tensors.",
                          ext_param.src_layer_range.first);

  constexpr uint64_t kCacheKeyByIdType = 2UL;
  llm::TransferCacheConfig transfer_cache_config{};
  transfer_cache_config.src_cache_id = src_cache.cache_id;
  transfer_cache_config.batch_index = src_batch_index;
  transfer_cache_config.cluster_id = dst_cache_index.cluster_id;
  transfer_cache_config.dst_cache_id = dst_cache_index.cache_id;
  transfer_cache_config.model_id_or_cache_id = dst_cache_index.cache_id;
  transfer_cache_config.dst_batch_index = static_cast<uint64_t>(dst_cache_index.batch_index);
  transfer_cache_config.type = kCacheKeyByIdType;
  transfer_cache_config.tensor_num_per_layer = ext_param.tensor_num_per_layer;
  llm::TransferBlockConfig transfer_block_config{};
  return PushData(snapshot.dist, src_cache, ext_param, transfer_cache_config, transfer_block_config);
}

Status LlmDataDist::LlmDataDistImpl::PushKvBlocks(const Cache &src_cache, const CacheIndex &dst_cache_index,
                                                  const std::vector<uint64_t> &src_blocks,
                                                  const std::vector<uint64_t> &dst_blocks,
                                                  const KvCacheExtParam &ext_param) {
  const auto snapshot = AcquireSnapshot();
  LLM_CHK_BOOL_RET_STATUS((snapshot.dist != nullptr && snapshot.dist->IsInitialized()), ge::FAILED,
                          "LlmDataDist is not initialized");
  LLM_CHK_BOOL_RET_STATUS(src_cache.cache_desc.num_tensors <= kMaxTensorIndicesNum, LLM_PARAM_INVALID,
                          "num_tensors (%u) exceeds max (%u)", src_cache.cache_desc.num_tensors, kMaxTensorIndicesNum);
  LLM_CHK_BOOL_RET_STATUS(src_cache.cache_desc.placement == CachePlacement::kDevice, LLM_PARAM_INVALID,
                          "Only support push to device cache");

  LLM_CHK_BOOL_RET_STATUS(!src_blocks.empty(), LLM_PARAM_INVALID,
                          "src_blocks is empty, push from non-block cache is not supported yet");
  LLM_CHK_BOOL_RET_STATUS(src_blocks.size() == dst_blocks.size(), LLM_PARAM_INVALID,
                          "number of src_blocks (%zu) mismatches that of dst_blocks (%zu)", src_blocks.size(),
                          dst_blocks.size());
  LLM_CHK_BOOL_RET_STATUS(dst_cache_index.batch_index == 0U, LLM_PARAM_INVALID,
                          "invalid dst_cache_index.batch_index (%u), only 0 is supported in push block",
                          dst_cache_index.batch_index);

  LLM_CHK_STATUS_RET(CheckKvCacheExtParam(ext_param, true));
  LLM_CHK_BOOL_RET_STATUS(((ext_param.src_layer_range.first >= 0) ||
                           (ext_param.src_layer_range.first == -1 && src_cache.cache_desc.num_tensors > 0)),
                          LLM_PARAM_INVALID, "Invalid src layer:%d, layer need >= 0, or -1 with valid num_tensors.",
                          ext_param.src_layer_range.first);

  constexpr uint64_t kCacheKeyByIdType = 2UL;
  llm::TransferCacheConfig transfer_cache_config{};
  transfer_cache_config.src_cache_id = src_cache.cache_id;
  transfer_cache_config.cluster_id = dst_cache_index.cluster_id;
  transfer_cache_config.dst_cache_id = dst_cache_index.cache_id;
  transfer_cache_config.model_id_or_cache_id = dst_cache_index.cache_id;
  transfer_cache_config.type = kCacheKeyByIdType;
  transfer_cache_config.tensor_num_per_layer = ext_param.tensor_num_per_layer;
  llm::TransferBlockConfig transfer_block_config{};
  transfer_block_config.src_blocks = src_blocks;
  transfer_block_config.dst_blocks = dst_blocks;

  return PushData(snapshot.dist, src_cache, ext_param, transfer_cache_config, transfer_block_config);
}

LlmDataDist::LlmDataDist(uint64_t cluster_id, LlmRole role) {
  LLMLOGD("Enter LlmDataDist construction.");
  impl_ = llm::MakeUnique<LlmDataDistImpl>(cluster_id, role);
  LLM_LOGE_IF(impl_ == nullptr, "Create LlmDataDist failed");
}

LlmDataDist::~LlmDataDist() = default;

Status LlmDataDist::Initialize(const std::map<AscendString, AscendString> &options) {
  LLMLOGI("LlmDataDist initialize start");
  LLM_CHK_BOOL_RET_STATUS(impl_ != nullptr, LLM_FAILED, "impl is nullptr, check LlmDataDist construct");
  const auto ret = llm::TransRetToLlmCodes(impl_->Initialize(options));
  LLM_CHK_BOOL_RET_STATUS(ret == LLM_SUCCESS, ret, "Failed to initialize LlmDataDist");
  LLMLOGI("LlmDataDist initialized successfully");
  return LLM_SUCCESS;
}

void LlmDataDist::Finalize() {
  LLMLOGI("LlmDataDist finalize start");
  if (impl_ != nullptr) {
    impl_->Finalize();
  }
  LLMLOGI("LlmDataDist finalized successfully");
}

Status LlmDataDist::SetRole(LlmRole role, const std::map<AscendString, AscendString> &options) {
  LLMLOGI("[SetRole] start");
  LLM_CHK_BOOL_RET_STATUS(impl_ != nullptr, LLM_FAILED, "impl is nullptr, check LlmDataDist construct");
  return impl_->SetRole(role, options);
}

Status LlmDataDist::LinkLlmClusters(const std::vector<ClusterInfo> &clusters, std::vector<Status> &rets,
                                    int32_t timeout_in_millis) {
  LLMLOGI("[LinkLlmClusters] start");
  LLM_CHK_BOOL_RET_STATUS(impl_ != nullptr, LLM_FAILED, "impl is nullptr, check LlmDataDist construct");
  const auto ret = impl_->LinkLlmClusters(clusters, rets, timeout_in_millis);
  LLM_CHK_BOOL_RET_STATUS(ret == LLM_SUCCESS, ret, "[LinkLlmClusters] failed, number of clusters = %zu.",
                          clusters.size());
  LLMLOGI("[LinkLlmClusters] success, number of clusters = %zu", clusters.size());
  return ret;
}

Status LlmDataDist::UnlinkLlmClusters(const std::vector<ClusterInfo> &clusters, std::vector<Status> &rets,
                                      int32_t timeout_in_millis, bool force_flag) {
  LLMLOGI("[UnlinkLlmClusters] start");
  LLM_CHK_BOOL_RET_STATUS(impl_ != nullptr, LLM_FAILED, "impl is nullptr, check LlmDataDist construct");
  const auto ret = impl_->UnlinkLlmClusters(clusters, rets, timeout_in_millis, force_flag);
  LLM_CHK_BOOL_RET_STATUS(ret == LLM_SUCCESS, ret,
                          "[UnlinkLlmClusters] failed, number of clusters = %zu, force_flag = %d", clusters.size(),
                          static_cast<int32_t>(force_flag));
  LLMLOGI("[UnlinkLlmClusters] success, number of clusters = %zu", clusters.size());
  return ret;
}

Status LlmDataDist::AllocateCache(const CacheDesc &cache_desc, Cache &cache) {
  LLMLOGI("[AllocateCache] start");
  LLM_CHK_BOOL_RET_STATUS(impl_ != nullptr, LLM_FAILED, "impl is nullptr, check LlmDataDist construct");
  const auto ret = impl_->AllocateCache(cache_desc, cache);
  LLM_CHK_BOOL_RET_STATUS(ret == LLM_SUCCESS, ret, "[AllocateCache] failed");
  LLMLOGI("[AllocateCache] success, cache_id = %ld", cache.cache_id);
  return LLM_SUCCESS;
}

Status LlmDataDist::DeallocateCache(int64_t cache_id) {
  LLMLOGI("[DeallocateCache] start");
  LLM_CHK_BOOL_RET_STATUS(impl_ != nullptr, LLM_FAILED, "impl is nullptr, check LlmDataDist construct");
  const auto ret = impl_->DeallocateCache(cache_id);
  LLM_CHK_BOOL_RET_STATUS(ret == LLM_SUCCESS, ret, "[DeallocateCache] failed, cache_id = %ld", cache_id);
  LLMLOGI("[DeallocateCache] success, cache_id = %ld", cache_id);
  return LLM_SUCCESS;
}

Status LlmDataDist::PullKvCache(const CacheIndex &src_cache_index, const Cache &dst_cache, uint32_t batch_index,
                                int64_t size, const KvCacheExtParam &ext_param) {
  LLMLOGI("[PullKvCache] start");
  LLM_CHK_BOOL_RET_STATUS(impl_ != nullptr, LLM_FAILED, "impl is nullptr, check LlmDataDist construct");
  const auto ret = impl_->PullKvCache(src_cache_index, dst_cache, batch_index, size, ext_param);
  LLM_CHK_BOOL_RET_STATUS(ret == LLM_SUCCESS, ret,
                          "[PullKvCache] failed, src_cluster_id = %lu, src_cache_id = %ld, src_batch_index = %u, "
                          "dst_cache_id = %ld",
                          src_cache_index.cluster_id, src_cache_index.cache_id, src_cache_index.batch_index,
                          dst_cache.cache_id);
  LLMLOGI("[PullKvCache] success, src_cluster_id = %lu, src_cache_id = %ld, src_batch_index = %u, dst_cache_id = %ld",
          src_cache_index.cluster_id, src_cache_index.cache_id, src_cache_index.batch_index, dst_cache.cache_id);
  return LLM_SUCCESS;
}

Status LlmDataDist::PullKvBlocks(const CacheIndex &src_cache_index, const Cache &dst_cache,
                                 const std::vector<uint64_t> &src_blocks, const std::vector<uint64_t> &dst_blocks,
                                 const KvCacheExtParam &ext_param) {
  LLMLOGI("[PullKvBlocks] start");
  LLM_CHK_BOOL_RET_STATUS(impl_ != nullptr, LLM_FAILED, "impl is nullptr, check LlmDataDist construct");
  const auto ret = impl_->PullKvBlocks(src_cache_index, dst_cache, src_blocks, dst_blocks, ext_param);
  LLM_CHK_BOOL_RET_STATUS(ret == LLM_SUCCESS, ret,
                          "[PullKvBlocks] failed, src_cluster_id = %lu, src_cache_id = %ld, dst_cache_id = %ld, "
                          "src_blocks = %s, dst_blocks = %s",
                          src_cache_index.cluster_id, src_cache_index.cache_id, dst_cache.cache_id,
                          llm::ToString(src_blocks).c_str(), llm::ToString(dst_blocks).c_str());
  LLMLOGI(
      "[PullKvBlocks] success, src_cluster_id = %lu, src_cache_id = %ld, dst_cache_id = %ld, "
      "src_blocks = %s, dst_blocks = %s",
      src_cache_index.cluster_id, src_cache_index.cache_id, dst_cache.cache_id, llm::ToString(src_blocks).c_str(),
      llm::ToString(dst_blocks).c_str());
  return LLM_SUCCESS;
}

Status LlmDataDist::CopyKvCache(const Cache &src_cache, const Cache &dst_cache, uint32_t src_batch_index,
                                uint32_t dst_batch_index, uint64_t offset, int64_t size) {
  LLMLOGI("[CopyKvCache] start");
  LLM_CHK_BOOL_RET_STATUS(impl_ != nullptr, LLM_FAILED, "impl is nullptr, check LlmDataDist construct");
  aclrtContext user_ctx = nullptr;
  (void)aclrtGetCurrentContext(&user_ctx);
  const auto ret = impl_->CopyKvCache(src_cache, dst_cache, src_batch_index, dst_batch_index, offset, size);
  if (user_ctx != nullptr) {
    (void)aclrtSetCurrentContext(user_ctx);
  }
  LLM_CHK_BOOL_RET_STATUS(ret == LLM_SUCCESS, ret, "[CopyKvCache][%ld:%u->%ld:%u] failed, offset = %lu, size = %ld",
                          src_cache.cache_id, src_batch_index, dst_cache.cache_id, dst_batch_index, offset, size);
  LLMLOGI("[CopyKvCache][%ld:%u->%ld:%u] success, offset = %lu, size = %ld", src_cache.cache_id, src_batch_index,
          dst_cache.cache_id, dst_batch_index, offset, size);
  return ret;
}

Status LlmDataDist::CopyKvBlocks(const Cache &src_cache, const Cache &dst_cache,
                                 const std::vector<uint64_t> &src_blocks,
                                 const std::vector<std::vector<uint64_t>> &dst_blocks_list) {
  LLMLOGI("[CopyKvBlocks] start");
  LLM_CHK_BOOL_RET_STATUS(impl_ != nullptr, LLM_FAILED, "impl is nullptr, check LlmDataDist construct");
  aclrtContext user_ctx = nullptr;
  (void)aclrtGetCurrentContext(&user_ctx);
  const auto ret = impl_->CopyKvBlocks(src_cache, dst_cache, src_blocks, dst_blocks_list);
  if (user_ctx != nullptr) {
    (void)aclrtSetCurrentContext(user_ctx);
  }
  LLM_CHK_BOOL_RET_STATUS(ret == LLM_SUCCESS, ret, "[CopyKvBlocks][%ld->%ld] failed", src_cache.cache_id,
                          dst_cache.cache_id);
  LLMLOGI("[CopyKvBlocks][%ld->%ld] success", src_cache.cache_id, dst_cache.cache_id);
  return ret;
}

Status LlmDataDist::PushKvCache(const Cache &src_cache, const CacheIndex &dst_cache_index, uint32_t src_batch_index,
                                int64_t size, const KvCacheExtParam &ext_param) {
  LLMLOGI("[PushKvCache] start");
  LLM_CHK_BOOL_RET_STATUS(impl_ != nullptr, LLM_FAILED, "impl is nullptr, check LlmDataDist construct");
  const auto ret = impl_->PushKvCache(src_cache, dst_cache_index, src_batch_index, size, ext_param);
  LLM_CHK_BOOL_RET_STATUS(ret == LLM_SUCCESS, ret,
                          "[PushKvCache] failed, dst_cluster_id = %lu, dst_cache_id = %ld, dst_batch_index = %u, "
                          "src_cache_id = %ld",
                          dst_cache_index.cluster_id, dst_cache_index.cache_id, dst_cache_index.batch_index,
                          src_cache.cache_id);
  LLMLOGI("[PushKvCache] success, dst_cluster_id = %lu, dst_cache_id = %ld, dst_batch_index = %u, src_cache_id = %ld",
          dst_cache_index.cluster_id, dst_cache_index.cache_id, dst_cache_index.batch_index, src_cache.cache_id);
  return LLM_SUCCESS;
}

Status LlmDataDist::PushKvBlocks(const Cache &src_cache, const CacheIndex &dst_cache_index,
                                 const std::vector<uint64_t> &src_blocks, const std::vector<uint64_t> &dst_blocks,
                                 const KvCacheExtParam &ext_param) {
  LLMLOGI("[PushKvBlocks] start");
  LLM_CHK_BOOL_RET_STATUS(impl_ != nullptr, LLM_FAILED, "impl is nullptr, check LlmDataDist construct");
  const auto ret = impl_->PushKvBlocks(src_cache, dst_cache_index, src_blocks, dst_blocks, ext_param);
  LLM_CHK_BOOL_RET_STATUS(ret == LLM_SUCCESS, ret,
                          "[PushKvBlocks] failed, dst_cluster_id = %lu, dst_cache_id = %ld, src_cache_id = %ld, "
                          "src_blocks = %s, dst_blocks = %s",
                          dst_cache_index.cluster_id, dst_cache_index.cache_id, src_cache.cache_id,
                          llm::ToString(src_blocks).c_str(), llm::ToString(dst_blocks).c_str());
  LLMLOGI(
      "[PushKvBlocks] success, dst_cluster_id = %lu, dst_cache_id = %ld, src_cache_id = %ld, "
      "src_blocks = %s, dst_blocks = %s",
      dst_cache_index.cluster_id, dst_cache_index.cache_id, src_cache.cache_id, llm::ToString(src_blocks).c_str(),
      llm::ToString(dst_blocks).c_str());
  return LLM_SUCCESS;
}

Status LlmDataDist::RegisterKvCache(const CacheDesc &cache_desc, const std::vector<uint64_t> &addrs,
                                    const RegisterCfg &cfg, int64_t &cache_id) {
  (void)cache_desc;
  (void)addrs;
  (void)cfg;
  (void)cache_id;
  LLMLOGE(LLM_FEATURE_NOT_ENABLED, "RegisterKvCache is not supported.");
  return LLM_FEATURE_NOT_ENABLED;
}

Status LlmDataDist::UnregisterKvCache(int64_t cache_id) {
  (void)cache_id;
  LLMLOGE(LLM_FEATURE_NOT_ENABLED, "UnregisterKvCache is not supported.");
  return LLM_FEATURE_NOT_ENABLED;
}
}  // namespace llm_datadist
