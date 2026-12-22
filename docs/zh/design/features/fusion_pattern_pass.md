# 融合 Pattern Pass 机制

## 1. 这类 Pass 解决什么问题

GE 编译模型时，输入是一张计算图。图里每个节点是一个算子，节点之间的边表示 Tensor 从哪个算子流向哪个算子。

融合 Pattern Pass 的目标很直接：**在图中找到一段符合规则的小结构，然后把这段结构替换成另一段等价结构**。

例如，图里有一段 `MatMul + Add`：

```text
a ----\
       MatMul ----\
b ----/            Add ---- out
c ----------------/
```

如果目标硬件上 `GEMM` 能一次完成同样的计算，就可以把它替换为：

```text
a ----\
b ----- GEMM ---- out
c ----/
```

再比如，图里有 `Add(x, 0)`，它的输出和 `x` 等价，可以直接替换成 `x`。这类优化不会改变模型语义，但可以减少算子数量、减少中间 Tensor 读写，或把图改成后端更容易高效执行的形态。

GE 提供两种常用接口：

| 接口 | 适用场景 | 直观理解 |
|------|----------|----------|
| `PatternFusionPass` | 匹配一段子图，再替换成另一段子图 | “找到这个形状的局部图，然后整体替换” |
| `DecomposePass` | 匹配某一种单个算子，再替换成多个算子组成的子图 | “把一个复杂算子拆成几个基础算子” |

Python 和 C++ 的写法不同，但底层机制一致：都是由 GE 在编译阶段运行 pass，完成匹配、过滤、替换和重连。

开发指南：

- [Python 融合 Pass 开发指南](../../../../examples/fusion_pass/python_fusion_pass_development_guide.md)
- [C++ 融合 Pass 开发指南](../../../../examples/fusion_pass/cpp_fusion_pass_development_guide.md)


## 2. 一次 PatternFusionPass 如何执行

一次 `PatternFusionPass` 的执行可以拆成五步：

```text
定义 pattern -> 在目标图中匹配 -> 按条件过滤 -> 生成 replacement -> 替换并重连边
```

### 2.1 定义 pattern

`pattern` 是一张很小的模板图，用来表达“我要在真实图里找什么”。

以 `Add(x, 0)` 为例，pattern 只需要表达：

```text
外部输入 x ----\
               Add ---- pattern 输出
常量输入 0 ----/
```

这里的“外部输入”不是固定的某个真实节点，而是一个占位符。匹配时，GE 会把真实图中连到这段结构外部的 Tensor 对应到这个占位符。

### 2.2 在目标图中匹配

GE 会用 pattern 到真实图里搜索同构结构。可以把它理解为：

1. pattern 里普通算子的类型必须和真实图中的算子类型一致。
2. pattern 里的数据边必须能在真实图里找到对应连接。
3. pattern 的输入输出边界必须完整，替换后真实图仍然能连通。

匹配成功后，GE 生成一个 `MatchResult`。它记录了这次命中的真实节点、真实边，以及 pattern 中主动捕获的 Tensor。

### 2.3 用 MeetRequirements 过滤

拓扑匹配只说明“形状像”，不一定说明“可以替换”。

例如 `Add(x, Const)` 的拓扑可以匹配所有“输入加常量”的结构，但只有常量值等于 0 时，才能替换成 `x`。这个判断应放在 `MeetRequirements` 中。

`MeetRequirements` 返回：

- `true`：这次匹配满足条件，可以进入替换。
- `false`：跳过这次匹配，继续查找下一处。

在 `MeetRequirements` 通过后、调用 `Replacement` 前，GE 会通过 `GraphFuseInspectorUtils::CanFuse` 对匹配到的节点集合做可融合预检（`pattern_fusion_run.cc`）。预检包含三类条件，任一不满足则跳过该匹配并继续扫描下一处：

- 节点归属同一张图（owner graph 一致）；
- 节点间的执行上下文属性不冲突（`IsSupportFuse`：流标签 `_user_stream_label`、超级核 scope/options、核数、确定性开关/等级等取值需一致，确定性属性还要求格式合法）；
- 替换不会导致环（`WillCauseCycleIfFuse` 局部判环）。

此外，在 DEBUG 日志级别下，替换完成后还会对全图做一次拓扑排序兜底判环，防止局部判断漏网导致带环图流入后续 pass（`pattern_fusion_run.cc`）。

### 2.3.1 匹配性能机制

`RunPatternFusion`（V1/V2共享主循环）内建以下编译期性能机制，不改变匹配与替换语义：

- **pass级OpType索引**（`PassFusionIndex`）：每个pass对每张图在入口构建一次OpType→节点列表索引，pass内全部pattern、全部`MatchNext()`共享；替换成功后经内部替换入口（`ReplaceSubgraphWithValidatedBoundary`）返回实际移入目标图的新节点，增量追加进索引。后续`MatchNext()`只对新节点收集候选，不再每次全图重扫。候选顺序与全量重扫完全一致，对外`PatternMatcher`类仍保持每次`MatchNext()`全图重扫的既有行为。
- **类型预剪枝**：pattern任一输出节点的算子类型在目标图中不存在时，该pattern必然0命中，直接跳过其匹配流程（不构造matcher、不做pattern校验），融合统计照常上报（match/effect记0）。剪枝方向保守：类型存在但节点已删只会导致不剪枝（进入匹配后由有效性过滤兜底），不会误剪枝。
- **Python pass pattern缓存**：`PythonPatternFusionPassAdapter`首次`Patterns()`跨界回调后缓存结果，executor生命周期内（root图+全部子图共1+N次Run）复用；回调失败不写缓存，下次Run重试。回调成功返回空集同样写缓存——这一点与C++ `PatternCache`的「空集不缓存」口径有意不同：本缓存只在executor生命周期内有效（一次编译内pass配置不变），空集是最终答案；进程级缓存则须允许后续注册/配置补齐。
- **C++ pass pattern进程级缓存**：`PatternCache`以pass_name为key缓存C++ pass的`Patterns()`结果，每个GE初始化周期内至多执行一次、各次Run复用（GELib::Finalize时清空缓存；注册表名字唯一保证同名字下定义唯一；空pattern集不写缓存保留重试语义）。**`Patterns()`契约因此收紧为"每个GE初始化周期内至多调用一次"**，须返回与目标图无关的常量模板图。缓存构建在全局锁外执行，同一key的并发首次构建由该key自己的状态协调，不同key互不阻塞；`Patterns()`重入同名key时返回空集，避免自等待。条目写入缓存前完成一次pattern图拓扑排序（`TopologicalSorting()`会改写图），此后缓存中的pattern对象对各编译线程只读；排序、IR定义恢复或输出校验失败时条目不发布，`Run`返回失败，后续同名Run可重新构建。pattern侧只读索引不再内聚在pattern对象或进程级注册表中：`RunPatternFusion`在类型预剪枝之后为进入匹配的pattern每次Run构建一次（被剪枝的pattern不构建），传给该pattern的matcher并在其全部`MatchResult`间共享，匹配热路径不查全局表、不加全局锁。开启IR属性匹配时，pattern侧的IR定义恢复在缓存发布前（C++路径，`PatternFusionPass`与`PatternFusionPassV2`均按`IsEnableIrAttrMatch()`决定）或适配器缓存前（Python路径）完成一次；对外`PatternMatcher`拥有pattern时在首次`Initialize`完成。恢复完成后结构校验与匹配阶段对pattern只读。
- **pattern侧信息预计算与回溯拷贝豁免**：matcher对不变的pattern节点预建类型判定/输入anchor序列/Data标记（热路径查表）；pattern侧只读索引（输出表/捕获表）在类型预剪枝后按pattern每次Run构建一次并在该pattern的matcher内共享，`MatchResult`回溯快照只复制匹配结果容器。
- **多输出pattern的次输出锚点复用已映射节点**：pattern的多个输出锚点同属一个节点时（如LayerNorm的`y`/`mean`/`variance`），`MatchRemainingOutputs`对次输出锚点不再从候选序列头部重新枚举——所属pattern节点已有映射时直接以该目标节点为唯一候选尝试，否则除该节点外的候选必然在首个锚点对的一致性检查上失败，总成本随候选数平方增长；快路径尝试失败时直接返回，不再回退全量枚举，避免重复搜索同一棵子树。只有已映射节点被移出目标图时才回退全量枚举，保留原有无效候选语义。候选枚举由O(候选数²)降回O(候选数)，匹配结果与回退枚举一致。
- **注定失败的回溯尝试不再付快照**：`MatchBranchByOutTensor`把首个锚点对的只读一致性检查提到`MatchResult`深拷贝之前，检查失败的尝试零拷贝返回。
- **boundary复用**：完整匹配的边界校验产物（含节点集BFS收集）在matcher校验、pass标记与替换链间复用，`IsSupportFuse`属性检查由外层`CanFuse`一次完成（对外`SubgraphRewriter::Replace`直调路径的兜底检查不变）。
- **判环BFS常数优化**：`WillCauseCycleIfFuse`的邻接遍历改用`Node::GetOutNodesPtr`的缓冲区重载（调用方复用buffer），消除每访问节点一次临时`vector`堆分配；判重改为连续内存、线性探测的epoch表（只递增epoch，不`clear`、不反复rehash）；匹配集合S较小，用vector线性查找替代每次构造`unordered_set`。判环语义与遍历域完全不变（单节点集合特判、数据+控制出边、跳过S内部边、回到S即成环）。

### 2.4 用 Replacement 生成替换图

`Replacement` 返回另一张小图，用来替换匹配到的真实子图。

如果 pattern 是 `Add(x, 0)`，replacement 可以只返回输入 `x`：

```text
x ---- replacement 输出
```

如果 pattern 是 `MatMul + Add`，replacement 可以返回 `GEMM`：

```text
a ----\
b ----- GEMM ---- replacement 输出
c ----/
```

**契约：`MeetRequirements`与`Replacement`回调不得修改目标图**（增删目标图的节点或边、修改匹配节点的属性等；构造并返回自己的替换图不受限）。框架的边界复用、以及`CanFuse`之外不再重复`IsSupportFuse`检查，均以此为前提；回调若改图，全图重扫路径会被下一次重扫掩盖；新框架按增量索引收集候选，不再保证这一点。DEBUG日志级别下框架在回调后做兜底校验（比对目标图节点数、对边界节点集重跑融合属性检查），release下零开销。`MatchResult`虽未提供改图接口，但`GetMatchedNodes()` / `GetCapturedTensor()`可以解出真实节点，类型层面不禁止改图，因此本条是契约约定而非强制约束。

### 2.5 替换和重连

GE 会删除被匹配到的旧子图，插入 replacement，然后按 pattern 声明的输入输出边界，把外部消费者重新接到 replacement 上。

替换图节点的入图名的拼接规则：`原名_start_<被替换子图首节点名>_end_<被替换子图尾节点名>`。首尾节点按子图内部的连接关系确定：子图内没有前驱的节点为首，没有后继的节点为尾。因此通过`SetName`设置的名字只是基名，入图后一定会带后缀；若拼接后的名字与图中已有节点重名，GE会追加计数后缀（`拼接名_<count>`）并打印 WARN 日志。

多轮替换时，后缀始终使用最初被替换的原始节点的名字：GE会把原始边界名记录在替换节点的`_replacement_origin_start`和`_replacement_origin_end`属性上，后续再替换该节点时直接沿用，不会把上一轮生成的节点名再次拼入。

这里最重要的是“边界”。边界写错时，即使 pattern 能匹配，也可能无法安全替换。

### 2.5.1 替换性能机制

替换链（`SubgraphRewriter::Replace` → `ReplaceSubgraph`）内建以下性能机制，且不改变替换结果（节点集、边集、属性、`OpDesc` id序列、节点表相对顺序、图输出、返回值与日志均保持不变）：

- **被融合节点批量剪除（单趟定位、找齐即停）**：`PruneUnusedNodes`原来每轮全量扫描被融合子图、逐节点读图取出数据边数，命中后调`RemoveNodeWithoutRelink`，而后者内部要对节点表做一次从头开始的O(N) `find`，|S| 个节点就是 |S| 次查找。改为先在内存里按同样的双重循环算出删除集与删除顺序（`CalcFusedNodePruneOrder`，只把「读图取出数据边数」换成「读内存里的边计数」，全程不访问也不修改图），再交给`GraphUtils::IsolateAndRemoveNodesWithoutRelink`单趟遍历节点表缓存各待删节点的迭代器——**遍历到最靠后的待删节点即停**，遍历量既不超过全表、也不超过逐节点`find`中最靠后那一次，被融合节点彼此相邻时其余节点在同一趟里顺带定位；之后按相同顺序逐节点重放「隔离/删输入输出节点记录/递归删子图/从节点表擦除/清owner graph /日志」六步。出数据边按「锚点-对端锚点」的边实例计数，与`Node::GetOutDataNodesSize`同口径，重复边与自环都按实际条数登记；自环节点出度永不归零，因此永不进入删除集。**保持隔离/擦除交错**，故`IsolateNode`的NoOp优化分支新增节点的id与在节点表中的位置都不变，无需任何运行期护栏。新接口不修改`RemoveNodeWithoutRelink`（104处调用方）与`RemoveNodesWithoutRelink`的既有语义。
- **执行序继承的成员判定收敛**：`GraphUtils::InheritExecutionOrder`的`node_filter`原来对每条控制边都在`old_nodes`上做`std::find`，且比较时构造`shared_from_this()`临时智能指针。`old_nodes`的成员判定只做「是否在集合内」，不参与任何遍历与输出顺序，故改为「按裸指针排序的数组+二分」。索引推迟到filter首次被调用时才建——`old_node`没有任何控制邻居时filter根本不会被调用，纯数据边的图不付任何索引成本。
- 两处的定位容器都选用「排序数组+二分」而非哈希容器：定位结果与平台和堆地址无关（跨平台一致性约束），且在 |S| 很小时比哈希容器少一次分配、构建成本更低。
- **执行序继承无跨边界控制边时不建NoOp**：`GraphUtils::InheritExecutionOrder`原来无论被融合节点有没有控制邻居，都先在目标图里加一个`NoOp`入节点和一个`NoOp`出节点，再按`node_filter`决定哪些控制边要转接到NoOp上，最后把没用上的NoOp删掉。纯数据边的图上这两个节点纯属空转（两次`AddNode` +两次`RemoveNode`，各自都是对节点表的O(N)操作）。现在在加NoOp之前先用一个与`node_filter`同判据的只读探测扫一遍被融合节点的控制锚点对端：入侧、出侧都没有「通过filter」的控制邻居就直接返回成功。探测只看控制锚点，首个命中即返回，与`NodeUtils::GetIn/OutControlNodes`的判据严格一致；任一侧有跨边界控制边时仍走原路径，NoOp的id与节点表位置都不变，因此结果不变。
- **属性继承去临时节点**：`InheritedOriginAttrAndOpName`为了取得5个继承属性（user stream label、super kernel scope/options、AI/vector core num、deterministic、deterministic level），原来要造一个空`OpDesc`，调`FuseNodeKeepTopo`把临时节点真的插进目标图，读回属性后再把节点删掉。这几步继承都是纯计算，只读被融合节点的属性、只写fusion op的属性，不依赖临时节点已在图中，因此把`FuseNodeKeepTopo`的继承部分抽成`GraphUtils::InheritAttrsFromOriginNodes`直接算进`OpDesc`，替换链不再插入/删除临时节点。`IsSupportFuse`校验与失败语义原样保留（不通过即返回非SUCCESS，整个替换失败）。
- **替换图所有权移交**：`RunPatternFusion`持有的替换图是`Replacement`回调刚构造、替换后即丢弃的`GraphUniqPtr`，而替换入口原来仍对它做一次`CopyComputeGraph`（逐节点protobuf序列化往返）。现在内部入口`ReplaceSubgraphWithValidatedBoundary`与对外右值重载`SubgraphRewriter::Replace(SubgraphBoundary, Graph &&)`都改为接管替换图：先用`GraphUtils::IsOpDescLosslessCloneable`逐节点判定「直接沿用源节点」与「使用`CopyOpDesc`克隆体」是否等价（排除`CopyOpDesc`会丢失的值域/切片推导函数、tiling信息、算子库与引擎名、子图实例、无序列化器的属性、required attr、TensorDesc的`expand_dims_rule`），全部节点可无损克隆且替换图不带子图时直接把源节点移入目标图，任一不满足即整体回退到全量拷贝。左值重载保持拷贝不变（调用方返回后可能继续使用自己的图）。**`Replacement`每次须返回独占的新图**，移交带一条防护：替换图的每路输出必须由替换图内的节点产生——同一张替换图被再次传入时（如回调返回缓存模板的浅拷贝），其非IO节点在上一次替换中已移入目标图、与替换图NetOutput之间的边也已断开，输出因此没有生产者，框架据此在改动目标图之前返回失败并给出明确原因（此前替换图带输入节点时，这种情况只是被随后的拓扑排序校验以「可能成环」顺带拒绝，报错难以定位；不带输入节点时拓扑排序仍然成功，会在重连边界时空指针崩溃）；该校验对左值、右值入口都生效。

## 3. Pattern 的边界规则

边界规则是写 Pattern Pass 时最容易出错的部分。可以先记住一句话：

**pattern 要完整说明这段子图从哪里接收外部输入，以及哪些输出在替换后还要交给外部使用。**

### 3.1 输入边界

凡是来自匹配子图外部的 Tensor，都要在 pattern 里用输入占位符表示。

例如要匹配 `Add(x, 0)`，`x` 来自外部，常量 `0` 在 pattern 内部创建：

```text
Data/Input ----\
                Add
Const(0) ------/
```

匹配时，`Data/Input` 可以对应真实图里的任意上游输出。

### 3.2 输出边界

凡是替换后还要被子图外部使用的 Tensor，都必须作为 pattern 的输出。

例如 pattern 是：

```text
X ---- A ---- out
```

如果真实图中只有 `A` 的输出被外部使用，那么只把 `A` 声明为 pattern 输出即可。

如果 `X` 的输出也被 pattern 外部的节点使用，就必须把 `X` 的输出也声明出来：

```text
X ---- A ---- out0
|
out1
```

否则替换后，外部节点还想使用 `X` 的输出，但 replacement 并没有为这个 Tensor 提供输出口，图会断开。GE 会尽量在匹配阶段拒绝这类不完整边界。

### 3.3 自包含约束

pattern 内部的普通节点，如果它的某个输出没有声明为 pattern 输出，那么这个输出的所有消费者都必须也在 pattern 内部。

可以按下面的问题检查：

- 这个 Tensor 替换后还会被外部节点使用吗？
- 如果会，它是否已经作为 pattern 输出声明？
- 如果不会，它的消费者是否都在 pattern 内部？

### 3.4 输入个数要精确

普通算子节点的输入个数需要和真实图一致。真实图中的某个算子有 3 个输入，pattern 里对应节点也要有 3 个输入。即使其中某些输入不关心具体来源，也要用输入占位符补齐。

### 3.5 不支持的 Pattern 内容

Pattern 匹配关注数据拓扑，不适合表达所有图结构。开发时应避免在 pattern 中使用：

| 内容 | 原因 |
|------|------|
| 控制边 | Pattern matcher 不按控制依赖做匹配 |
| 子图 | 不支持嵌套子图匹配 |
| 动态输入个数或动态输出个数的节点 | 匹配时无法确定固定的输入输出边界 |

### 3.6 多输出 Pattern

一个 pattern 可以有多个输出。多输出不是“多个 pattern”，而是“一次匹配暴露多个输出 Tensor”。

如果只是想支持多种拓扑，比如同时支持 `MatMul + Add` 和 `BatchMatMulV2 + Add`，应定义多个 pattern。

## 4. 常用扩展点

### 4.1 CaptureTensor

有时 `MeetRequirements` 或 `Replacement` 需要读取 pattern 中某个中间 Tensor 对应的真实节点，例如读取 `MatMul` 的输出描述或属性。

这时可以在定义 pattern 时捕获这个 Tensor。匹配成功后，再从 `MatchResult` 中按捕获顺序取回它。

Python `@pattern` 写法会自动捕获已访问的外部输入和 `return` 返回的 pattern 输出；如果要读取未作为输出返回的中间 Tensor，仍需要使用显式构图并调用 `Pattern.capture_tensor`。

典型用途：

- 在 `MeetRequirements` 中检查 dtype、shape、format。
- 在 `Replacement` 中读取原节点属性，写到新节点上。
- 打印命中位置，便于确认匹配结果。

参考样例：

- [C++ capture tensor 样例](../../../../examples/fusion_pass/pattern_base_pass/2_fuse_matmul_add_pass_with_capture_tensor/cpp/README.md)
- [Python capture tensor 样例](../../../../examples/fusion_pass/pattern_base_pass/2_fuse_matmul_add_pass_with_capture_tensor/python/README.md)

### 4.2 PatternMatcherConfig

默认情况下，pattern 主要匹配拓扑和算子类型。有些场景希望 matcher 更严格，例如：

- pattern 中的 Const 值必须和真实图中的 Const 值一致。
- pattern 中声明的 IR 属性和值必须和真实图一致。

这时可以启用 `PatternMatcherConfig`。

常见开关：

| 配置 | 作用 |
|------|------|
| `EnableConstValueMatch` / `enable_const_value_match` | 匹配 Const 值 |
| `EnableIrAttrMatch` / `enable_ir_attr_match` | 匹配 IR 属性和值 |

如果判断逻辑比较简单、严格且稳定，可以放进 matcher 配置；如果需要容差、dtype 归一化、多个条件组合，通常放在 `MeetRequirements` 更清晰。

参考样例：

- [C++ PatternMatcherConfig 样例](../../../../examples/fusion_pass/pattern_base_pass/3_fuse_matmul_add_pass_with_pattern_matcher_config/cpp/README.md)
- [Python PatternMatcherConfig 样例](../../../../examples/fusion_pass/pattern_base_pass/3_fuse_matmul_add_pass_with_pattern_matcher_config/python/README.md)

## 5. DecomposePass 如何理解

`DecomposePass` 是一种更特殊的替换：它不需要先定义一张 pattern 图，而是直接声明“我要处理哪些算子类型”。

例如要把 `groups > 1` 的 `Conv2D` 拆成多个普通 `Conv2D`：

```text
Grouped Conv2D
      |
      v
Split(input) + Split(filter) + Conv2D * N + Concat
```

执行流程是：

```text
按 op type 找节点 -> MeetRequirements 判断这个节点是否需要拆 -> Replacement 生成替换子图
```

`DecomposePass` 适合：

- 目标是单个算子。
- 是否替换主要由这个算子的属性决定。
- replacement 会把这个算子展开成多个算子。

参考样例：

- [C++ DecomposePass 样例](../../../../examples/fusion_pass/pattern_base_pass/6_decompose_grouped_conv_to_splited_pass/cpp/README.md)
- [Python DecomposePass 样例](../../../../examples/fusion_pass/pattern_base_pass/6_decompose_grouped_conv_to_splited_pass/python/README.md)

## 6. V2 版本与 CustomPassContext

### 6.1 V2 版本：PatternFusionPassV2 与 DecomposePassV2

前面介绍的 `PatternFusionPass` 和 `DecomposePass` 是 V1 版本（@since 8.5.0）。GE 还提供了 V2 版本：`PatternFusionPassV2`（`pattern_fusion_pass.h`，@since 9.1.0/2026-05）和 `DecomposePassV2`（`decompose_pass.h`，@since 9.1.0/2026-05）。

V2 与 V1 的区别在于：V2 在 `MeetRequirements` 和 `Replacement` 钩子中额外透传了 `CustomPassContext &pass_context` 参数，使子类能在钩子内读取配置项（通过 `GetOptionValue`）或写入错误信息（通过 `SetErrorMessage`）后再决策。

V1 与 V2 共用同一套注册宏（`REG_FUSION_PASS` / `REG_DECOMPOSE_PASS`），匹配/替换主循环也共享同一份实现（`pattern_fusion_run.h`、`decompose_pass_run.h`），工厂对版本无感知。

当 pass 需要在钩子中读取配置项或写入错误信息时，应使用 V2 版本；否则 V1 即可。

### 6.2 CustomPassContext 上下文

`CustomPassContext`（`register_custom_pass.h`）是所有融合 pass 的上下文对象，提供以下能力：

| 方法 | 作用 | 起始版本 |
|------|------|----------|
| `SetErrorMessage` / `GetErrorMessage` | 写入/读取 pass 执行过程中的错误信息 | 8.5.0 |
| `GetOptionValue` | 通过 option key 从上下文中获取配置值 | 9.0.0 |
| `SetPassName` / `GetPassName` | 设置/获取 pass 名称 | 9.0.0 |

在 V1 中，`CustomPassContext` 仅作为 `Run` 方法的参数传入，子类无法在 `MeetRequirements`/`Replacement` 钩子中直接访问。在 V2 中，`pass_context` 进一步透传到这两个钩子，子类可在钩子内直接使用上述能力。

## 7. Pass 执行阶段

Pass 注册时需要指定执行阶段。阶段决定 pass 能看到的图状态，也决定 replacement 是否需要自行做 shape 推导。

注册示例：

```cpp
// PatternFusionPass
REG_FUSION_PASS(ClassName).Stage(CustomPassStage::kBeforeInferShape);

// DecomposePass
REG_DECOMPOSE_PASS(ClassName, {"Conv2D"}).Stage(CustomPassStage::kBeforeInferShape);
```

```python
@register_fusion_pass(name="MyFusionPass", stage=PassStage.BEFORE_INFER_SHAPE)
@register_decompose_pass(name="MyDecomposePass", stage=PassStage.BEFORE_INFER_SHAPE, op_types=["Conv2D"])
```

| 机制阶段 | Python 枚举 | C++ 枚举 | 使用建议 |
|----------|-------------|----------|----------|
| InferShape 前 | `PassStage.BEFORE_INFER_SHAPE` | `CustomPassStage::kBeforeInferShape` | 最常用。replacement 后续会进入统一 shape 推导流程 |
| InferShape 后 | `PassStage.AFTER_INFER_SHAPE` | `CustomPassStage::kAfterInferShape` | replacement 需要自行保证输出 shape 等信息正确 |
| 内置融合后 | `PassStage.AFTER_BUILTIN_FUSION_PASS` | `CustomPassStage::kAfterBuiltinFusionPass` | 希望在 GE 内置融合完成后再处理时使用 |
| 原图优化后 | `PassStage.AFTER_ORIGIN_GRAPH_OPTIMIZE` | `CustomPassStage::kAfterOriginGraphOptimize` | 希望在原图优化结束后追加自定义处理时使用 |

注意：C++ 枚举中还包含 `kAfterAssignLogicStream` 阶段（@since 8.5.0），但该阶段仅支持流分配 Pass（`CustomAllocateStreamPassFunc`），不可用于 PatternFusionPass/DecomposePass。若误将 pass 注册到此阶段，将被忽略。

初次开发建议优先选择 InferShape 前阶段。只有当你的判断必须依赖已经推导完成的 shape，或 replacement 本身明确会调用 shape 推导时，再考虑 InferShape 后阶段。

对于注册在 InferShape 后及之后阶段的 pass，上表提到"replacement 需要自行保证输出 shape 等信息正确"。为此 GE 提供了 `InferShapeUtil` 工具类（`infer_shape_util.h`，@since 9.1.0/2026-06），提供三个 `InferShape` 重载：

| 重载入参 | 适用场景 |
|----------|----------|
| `SubgraphBoundary` | 通用场景 |
| `MatchResult` | PatternFusionPass 便利重载 |
| `GNode` | DecomposePass 便利重载 |

该工具会根据子图边界将原图输入的 shape/dtype/format 同步到 replacement graph 对应的 Data 节点，并执行全图推导。在 `Replacement` 中构建完 replacement graph 后调用即可，无需自行逐节点推导。

Python 侧可通过 `ge.passes.infer_shape`（[API 文档](../../api/graph_engine_api/python/ge/passes/infer_shape.md)）调用相同能力，`source` 参数分别传入 `MatchResult`、`Node`、`SubgraphBoundary`；调用失败时不得继续执行替换。

## 8. Pass 默认开关状态（PassSwitch）

### 8.1 为什么需要默认开关

GE 加载 OPP 交付清单中的内置 `opgraph` / `ophost` 库时，在线程上下文中标记内置来源。GE 融合 Pass 注册表在注册时保存此标记。厂商库、自定义 Pass 插件和尚无来源标记的注册沿用自定义 Pass 的开关规则；切换到旧 OPP 发现流程时不判为内置。来源不由库路径、注册宏或执行阶段决定，也不影响 FE 注册和调度。

`FusionPassExecutor` 对内置融合 Pass 按以下优先级判断是否执行：

| 优先级 | 来源 | 说明 |
|--------|------|------|
| 1（最高） | graph option | `ge.optimizationSwitch` 中 `PassName:on/off`，运行时即时生效 |
| 2 | 编译级别 | GE 内置融合 Pass 默认注册在 O3；O1 下跳过，只有 `ge.optimizationSwitch` 中的同名 `on` 可以覆盖 |
| 3 | JSON 精确匹配 | `fusion_switch_file` 中该 Pass 名对应的 `"on"` 或 `"off"` |
| 4 | JSON ALL 通配 | `fusion_switch_file` 中 `"ALL"` 对应的 `"on"` 或 `"off"`，仅在没有同名配置时生效 |
| 5（最低） | 注册默认值 | pass 注册时声明的 `PassSwitch`，未声明时为 `kOn` |

自定义 `REG_FUSION_PASS` 和 `REGISTER_CUSTOM_PASS` 不属于 GE 内置融合 Pass，不受上述编译级别层控制，仍按运行时开关和注册默认值执行。

注册默认值在 9.3.0(2026-09) 之前是代码中固定 `return true`，即所有 pass 默认执行。这导致存在精度风险或性能回退的 pass 只能在 `MeetRequirements` 中做条件判断规避，不够直观，也无法在 pass 初始化阶段就跳过实例创建。

`PassSwitch` 枚举（`register_custom_pass.h`，@since 9.3.0/2026-09）将注册默认值改为注册时声明的状态：

| 枚举值 | 语义 |
|--------|------|
| `PassSwitch::kOn` | pass 默认开启（与历史行为一致）。不传 switch 参数时的默认值 |
| `PassSwitch::kOff` | pass 默认关闭。仅当用户通过 JSON 或 graph option 显式开启时才执行 |

### 8.2 注册时声明默认开关

三个注册宏保持原有签名不变，通过链式调用 `DefaultSwitch(PassSwitch)` 声明默认开关状态。不调用 `DefaultSwitch` 时 impl 构造默认 `kOn`，与历史行为一致：

```cpp
// PatternFusionPass
REG_FUSION_PASS(MyPass).Stage(CustomPassStage::kBeforeInferShape);                              // 默认 kOn，兼容
REG_FUSION_PASS(RiskyPass).DefaultSwitch(PassSwitch::kOff).Stage(CustomPassStage::kAfterInferShape); // 默认 kOff

// DecomposePass
REG_DECOMPOSE_PASS(MyDecomposePass, {"Conv2D"}).Stage(CustomPassStage::kBeforeInferShape);                              // 默认 kOn，兼容
REG_DECOMPOSE_PASS(RiskyDecomposePass, {"Conv2D"}).DefaultSwitch(PassSwitch::kOff).Stage(CustomPassStage::kBeforeInferShape); // 默认 kOff

// 自定义 Pass（REGISTER_CUSTOM_PASS）
REGISTER_CUSTOM_PASS("MyCustomPass").Stage(CustomPassStage::kBeforeInferShape);                              // 默认 kOn，兼容
REGISTER_CUSTOM_PASS("RiskyCustomPass").DefaultSwitch(PassSwitch::kOff).Stage(CustomPassStage::kBeforeInferShape); // 默认 kOff
```

两套注册数据类（`FusionPassRegistrationData`、`PassRegistrationData`）新增 `DefaultSwitch(PassSwitch)` 链式方法和 `GetDefaultSwitch()` getter。`ToString()` 输出中也会包含 switch 信息，如 `"Pass Name[MyPass], stage[BeforeInferShape], switch[off]"`。

### 8.3 运行时配置覆盖注册默认值

`PassOptionUtils::IsPassEnable` 按显式 `on/off`、开关文件、注册默认值的顺序判断自定义 Pass 是否执行。`FusionPassExecutor` 单独处理内置融合 Pass：没有显式 `on/off` 时，先检查编译级别，通过后才考虑开关文件和注册默认值。

下表适用于自定义 Pass，以及编译级别允许执行的内置融合 Pass：

| 注册默认值 | 运行时配置 | 结果 |
|-----------|-----------|------|
| kOff | 无配置 | 跳过（pass 默认关闭） |
| kOff | JSON 精确 "on" | 执行（配置覆盖注册默认） |
| kOff | JSON "ALL":"on" | 执行（ALL 通配覆盖注册默认） |
| kOff | graph option "on" | 执行（option 覆盖注册默认） |
| kOn（默认） | 无配置 | 执行（与历史行为一致） |
| kOn（默认） | JSON 该 pass "off" | 跳过（与历史行为一致） |

### 8.4 兼容性注意事项

不调用 `DefaultSwitch()` 的注册代码，impl 构造时将 `default_switch_` 初始化为 `kOn`。这保证了：

- 现有算子仓代码无需修改即可用新头文件编译通过（源码兼容）
- 不调用 `DefaultSwitch` 编译的 `.so` 在旧版 GE 运行时上动态加载不受影响（ABI/运行时兼容）

链式调用 `DefaultSwitch(pass_switch)` 会引用该方法符号，该方法符号在 9.3.0 之前 GE 运行时不存在。算子仓若需在旧版 GE 上运行，须用 `COMPILER_VERSION_NUM` 编译宏保护：

```cpp
#if COMPILER_VERSION_NUM >= 9030000
REG_FUSION_PASS(MyPass).DefaultSwitch(PassSwitch::kOff).Stage(CustomPassStage::kBeforeInferShape);
#else
REG_FUSION_PASS(MyPass).Stage(CustomPassStage::kBeforeInferShape);
#endif
```

## 9. Python 与 C++ 的关系

Python 和 C++ 的 pass 都会接入 GE 的统一 pass 调度流程。

区别主要在开发体验和交付方式：

| 维度 | Python | C++ |
|------|--------|-----|
| 接入方式 | 通过 `ASCEND_GE_PY_PASS_PATH` 在运行时加载 `.py` 文件或目录 | 编译成 `.so` 后由 GE 加载 |
| Pattern 写法 | 推荐 `@pattern` 表达式写法，也兼容显式构图 | 使用 `EsGraphBuilder` 显式构图 |
| Replacement 写法 | 可返回表达式，例如 `return inputs[0]` | 返回 `GraphUniqPtr` |
| 适合场景 | 快速开发、业务侧按需接入 | 产品化交付、复用 C++ 代码、需要更强编译期控制 |

如果只是新增一个规则并验证效果，建议先用 Python 写。规则稳定后，如有交付形态或性能方面要求，再考虑 C++ 实现。

使用单个 `.py` 文件交付 Python Pass 时，加载器在执行插件期间临时加入该文件的父目录，允许显式导入同目录依赖，并在成功或异常退出后恢复 `sys.path`。插件期间导入的同目录模块会按 Python 标准规则保留在 `sys.modules` 中，不同插件目录下的同名依赖不保证隔离。

## 10. 开发前检查清单

写 pass 前先回答这些问题：

- 要处理的是“一段子图”还是“单个算子”？
- 如果是一段子图，pattern 的外部输入是否都声明了？
- 替换后仍会被外部使用的输出是否都声明了？
- 只是拓扑匹配就足够，还是需要在 `MeetRequirements` 里检查 dtype、shape、属性或 Const 值？
- replacement 的输入顺序是否和 pattern 边界一致？
- 注册阶段是否合适？如果在 InferShape 后运行，replacement 是否已经处理 shape 推导？
- pass 是否有精度风险或性能回退？是否需要声明 `PassSwitch::kOff` 默认关闭？
- 是否能通过 `DUMP_GE_GRAPH=1` 对比替换前后的图，确认规则确实生效？重复运行 BMM 样例的 `quick_verify.sh` 时，从脚本打印的本次 `verify_graph.*` 目录中查看两张图。
