# 多流无收益归因、偏差实锤与早停阈值审视指南

当离线分析判定某图无并发空间（推荐 `default`），或开启 `--verify` 后需要审视早停阈值、排查实测与仿真偏差时，按本指南闭环定位。

---

## 一、事前无收益归因代码速查（`no_benefit_reasons`）

> 注：动态 Shape 图因不在静态自动多流适用范围，入口直接跳过（`DYNAMIC_SHAPE_EXCLUDED`），不属于“已分析但无并发收益”。

| 代码 | 含义 | 推荐下一步 |
| --- | --- | --- |
| `SERIAL_BOUND` | 关键路径占总耗时过重（$T_{\text{seq}}/T_{\text{cp}} < 1.05$），先天串行 | 保持 `default`，查看 `DEPENDENCY_CHOKE_POINT` / `CRITICAL_PATH_HEAVY_OP` 是否有可解除卡点 |
| `CTRL_DEP_LOCKED` | 仅数据依赖理论可并行，但被控制边或 `_stream_label` 锁死 | 检查 `evidence.sample_control_edges` 与 `stream_label_groups`，解除冗余依赖后重测 |
| `CORE_SATURATED` | 单算子已占满 AIC/AIV 核，同类并发只能硬件争抢 | 若非访存瓶颈，优先试 `cv` 异构互补或查看 `CORE_PINNING_OPPORTUNITY` 控核配额；否则保持 `default` |
| `BANDWIDTH_BOUND` | 高 MTE2 算子（`MTE2>=0.5`，含访存受限与计算访存双满载）占主导，多流并发易引发 L2 Cache 驱逐与访存通路/核争抢 | **不建议多流与控核**；优先算子融合（消减中间张量反复读写与搬运小算子），二期评估权重 NZ/预取或量化；未采硬件计数前不臆断物理 HBM 带宽 |
| `TINY_OP_LAUNCH_BOUND` | 极小图或 `<10us` 小算子任务启动/调度与固定图启动开销主导 | 优先 Autofuse / SuperKernel 合并 `<10us` 小算子，或保持 `default` |
| `SYNC_OVERHEAD_EXCEEDS_GAIN` | 跨流 Event 同步与流尾不均衡抵消了并行收益 | 保持 `default`，或先合并紧耦合算子减少跨流切边 |

---

## 二、事后实测偏差实锤（`diagnose-mismatch`）

开启 `--verify --diagnose-mismatch` 或独立运行 `ge-ms-advisor diagnose-mismatch`（仅需单流与多流两份 `op_summary*.csv`；proto 为低频可选项）后，CLI 会自动过滤 `Model ID == 4294967295` 杂项并按步间间隔切分稳态单步，再按三项铁证定位真因：

1. **看 `parallel_status` 与 `real_overlap_pct`**（口径：稳态单步内，副流繁忙区间与主流繁忙区间的交集时长 ÷ 副流总繁忙时长）：
   - `NO_STREAM_SPLIT`（活跃流数 `<= 1`）：配置未生效或被 GE 合并回主流 → 检查 plog 中 `MiniDAGStreamPass` / `EnableCvParallel`、排查 `--enable_single_stream` 或自定义 Pass 未安装。
   - `FAKE_PARALLEL`（活跃流数 `>= 2` 但 `overlap_pct < 15%`）：**假并行（`FAKE_PARALLEL_EARLY_SYNC`）** → 跨流 `EventWait` 过早阻塞或副流消费者前处理被重排至主流关键路径前；尝试 `LoadBalance:N+prof` 或 `MainStream:N`。
   - `PARTIAL_OVERLAP`（`15% <= overlap_pct < 45%`）/ `TRUE_PARALLEL`（`overlap_pct >= 45%`）：已真实并发，进入第 2 步。
2. **看 `op_duration_inflation_ratio`（`sum(dur_multi) / sum(dur_single)`）与端到端加速比**：
   - `overlap_pct >= 15%`、`op_duration_inflation_ratio >= 1.10` 且**无有效加速（`< 1.05x`）** → **`HARDWARE_CONTENTION_INFLATION`**（L2 Cache 驱逐 / 访存争抢或核排队吃掉收益）：减流数、切 `cv`、非访存瓶颈场景尝试控核、访存密集场景转融合。
   - `overlap_pct >= 15%`、`op_duration_inflation_ratio >= 1.10` 但**端到端已获净正收益（`>= 1.05x`）** → **`BENIGN_CORE_SHARING_INFLATION`**（低级别正常现象，非故障）：块级核共享下的正常单算子拉长，吞吐仍净正收益。
3. **看副流负载占比与开销增量**：
   - **`LOW_SIDE_STREAM_COVERAGE`**：高重叠低膨胀但副流耗时占总核耗时 `< 18%`，收益被启动/同步开销吃掉 → 改用 `LoadBalance` 均衡分流或合并过小副流。
   - **`LAUNCH_OR_SYNC_OVERHEAD_OFFSET`**：固定启动、跨流同步与轻度膨胀合力抵消了边缘收益 → 减小流数或先做 `<10us` 小算子融合。
   - **`EXTRA_MEMORY_OR_SYNC_OVERHEAD`**：`TensorMove`/`MemSet` 或同步节点明显增加 → 降流数或改 `MainStream`。
   - **`HOST_BUBBLE_REGRESSION`**：`bubble_us_delta` 明显上升 → 优先 `<10us` 小算子融合降低任务调度与跨流同步等待开销，或回退单流。

### 2.1 可选硬件级深度实锤（区分 L2 Cache 驱逐 / HBM 物理带宽 / 抢核排队）
当出现 `HARDWARE_CONTENTION_INFLATION` 且需要向硬件评审进一步实锤根因时，可在单流 `default` 与多流配置下补采两项 `msprof` 指标：
1. **核内访存 vs 核外排队拆解**（复用或补采 `--sys-hardware-mem=on --aic-metrics=Memory`）：对比 `sum(Task Duration - aicore_time/aiv_time)` 看核排队等待是否暴涨，对比 `hbm_*.csv` 看穿透 HBM 读写流量相对倍数；
2. **L2 Cache 驱逐实锤**（补采 `--aic-metrics=L2Cache`）：对比热点算子与全图的 `aic/aiv_*_read_cache_miss_allocate` 与 `write_cache_hit`；若读 Miss 暴涨或写命中率断崖下跌，同时 `aic_mac_time` / `aiv_vec_time` 基本不变而 `mte2_time` 拉长，即实锤 **L2 Cache 驱逐 + 穿透 HBM 放大**。

---

## 三、达标即停（Early-Stop）阈值合理性审视（`early_stop_audit`）

`--verify` 默认启用达标即停（`--early-stop-ratio 0.80`，`--early-stop-min-speedup 1.10`），以净加速增益兑现率 $\frac{\text{actual}-1}{\max(\text{pred}, \text{top1\_pred})-1}$ 判断是否停机。Agent 读取 `verification.early_stop_audit` 后按以下规则给出阈值评价与修正建议：

| `early_stop_audit.status` | 现象含义 | Agent 给用户的阈值修正建议 |
| --- | --- | --- |
| `optimal_early_stop` | 某候选已获明显加速且兑现 ≥ 设定比例，省去后续冗余实测 | 确认 `0.80` 合理并汇报省下的轮数；若存在被跳过的更高流数档且追求极限上限，提示可按需 `--no-early-stop` 补测 |
| `too_strict_missed_early_stop` | 实测最佳已达 `>= 1.10x`，但因当前芯片/模型仿真偏乐观，兑现率在 `50%~79%` 导致跑满全部 Top-K | 明确指出 `0.80` 偏严，建议后续同类负载将 `--early-stop-ratio` 下调至 `recommended_ratio`（通常 `0.60~0.70`）进一步减少寻优次数 |
| `caution_tiny_graph_jitter` | `< 60us` 极小图触发早停但绝对节省 `< 5us`，可能受计时抖动干扰 | 提醒谨慎采纳，建议提高阈值（如 `0.90`）或加 `--no-early-stop --diagnose-mismatch` 确认是否真拆流重叠 |
| `no_gain_rollback` | 候选均未达 `1.05x` 自动回退 `default` | 回退安全阀已生效，无需调早停阈值，转入上节排查无收益原因 |
| `disabled` | 用户传了 `--no-early-stop` 全量验证 Top-K | 如首轮已明显达标，可提示后续开启默认早停节省实测时间 |
