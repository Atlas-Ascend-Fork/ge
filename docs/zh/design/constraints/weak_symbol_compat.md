# 弱符号接口跨版本兼容约束

> 适用对象：自定义算子 / tiling / 自定义pass开发者（对外头文件接口的直接使用方），以及新增对外接口的GE开发者。
> 配套规则：编码红线GE框架规则3（对外接口API/ABI兼容、能力扩展方式、使用方侧代码注入管控）。

## 1. 机制背景

CANN各组件独立节奏发布，算子so编译所用toolkit版本与部署环境运行时toolkit版本的组合不受控（如9.3.0 toolkit编译的产物可能配套8.5.0~9.2.0运行时）。使用方so对新增对外接口的**引用形态**决定其在未引入该接口的老运行时上的可加载性：

| 引用形态 | 老运行时（未引入该接口）行为 |
|---|---|
| 强引用（U） | **整个so dlopen失败**——连带so内其他算子/能力全部不可用（连坐） |
| 弱引用（w） | 解析为nullptr，使用方判空后跳过该能力（降级），so可加载 |

对外头中不能inline的新增接口经准入评估后以双分支宏声明为弱符号（如`GE_CONTEXT_API_IMPORT`/`GE_GRAPH_API_IMPORT`）：框架侧（定义`GE_API_EXPORTS`）编译为强定义，使用方侧编译为`__attribute__((weak))`；签名/语义/布局零变化，符号存在的新运行时上行为与强引用完全一致。

## 2. 接口配套运行时最低版本的识别

- 各接口的**配套运行时最低版本 = 其Doxygen `@since`标注**；
- 运行时版本低于`@since`时，该接口弱引用解析为nullptr——这是判空降级的判定依据。

## 3. 使用方判空与降级规范（核心义务）

调用弱符号接口前必须判空；判空后跳过该能力，**不得解引用**。两种推荐形态：

（1）**版本门控优先**（整段路径前置）：自定义算子的TilingFunc/ExecuteFunc等框架驱动路径仅在注册成功后被触发，而注册经版本门控——门控不通过时算子不注册、弱符号不会被调用，天然安全；使用方应把对新增接口的依赖收敛在门控路径内。

（2）**PMF判空**（逐接口粒度，适用于门控外直接调用）：

```cpp
if (&gert::EagerOpExecutionContext::RequestAttachedStream != nullptr) {
  auto stream = ctx->RequestAttachedStream(key, flags);
} else {
  // 运行时低于该接口 @since：跳过该能力（降级），不得解引用
}
```

禁止：判空失败后仍解引用/调用；在静态初始化代码中**不判空直接**调用弱符号接口（静态初始化期无法抛异常恢复，漏判空即加载期崩溃——静态初始化期使用弱符号的前提是先判空、失败则跳过，官方`REG_OP_*`宏与§5示例均为此形态：探测弱引用判空后才调用）。

## 4. 不可判空场景与限制（使用方须知）

| 场景 | 限制 | 兜底方式 |
|---|---|---|
| 构造/析构/赋值运算符 | C++ 无PMF，不可取址判空 | 版本门控（不在老运行时上构造该类对象）；框架驱动的注册门控路径天然保护 |
| 链式调用（如`builder.IrDefInputsV2({...}).IrDefAttrsV2({...})`） | 中间环节无法插判空 | 整段路径前置版本门控 |
| 虚函数基类派生 | vtable/typeinfo强引用不受弱标记保护 | 使用方拆so规避（派生类与需老运行时兼容的能力分属不同so） |
| `.a`静态链形态 | 弱未定义引用不触发归档成员抽取（ld语义：仅强U触发） | 使用方定义`GE_API_EXPORTS`编译恢复强引用（逃生门） |
| `-Bsymbolic`链接选项 | 使用方本地弱定义兜底失效（插桩被禁用） | 只能依赖GE侧源头弱声明 |

## 5. 注册机制（使用方侧代码注入）自带的兼容封装

`REG_OP_*`系注册宏是算子接入的推荐路径。宏内已封装弱引用探测与版本门控：版本不足时跳过构造注册对象，使用方无需自行处理；宏形态的任何修改受编码红线“使用方侧代码注入管控”回归约束。

若使用方因特殊原因不经宏、直接调用`CustomOpCreatorRegister`构造器自行注册，宏内门控不生效，**门控义务自担**：构造器无PMF不可判空，必须前置版本探测——运行时低于该重载的配套版本时跳过构造或走低版本重载，不得解引用。各重载的配套运行时版本以头文件`@since`标注及版本说明书为准；V2注册框架本身引入于9.0.0，更早的运行时上无任何构造器可解析。

自行注册的门控写法须与官方宏同模式（版本探测用公开ACL API `aclsysGetVersionNum`弱引用，先判空再调用）：

```cpp
#include <memory>
static char pkg_name[] = "ge-executor";  // 真实签名首参为 char*，不可传字面量（const char[N]），用可写缓冲区
static int probe_version(char *, int32_t *) __attribute__((weakref("aclsysGetVersionNum")));
static int32_t version_num = 0;
static const bool probe_ok = (probe_version != nullptr && probe_version(pkg_name, &version_num) == 0 &&
                                version_num >= 90200000);  // 5参重载配套版本，以版本说明书为准
// 注册对象须为静态存储期（靠构造副作用注册，块作用域对象析构即撤销注册）；
// 与官方 REG_OP_* 宏同形态：静态初始化期对三元表达式求值，版本不足时为 nullptr、不构造
static const std::unique_ptr<ge::CustomOpCreatorRegister> g_reg =
    probe_ok ? std::unique_ptr<ge::CustomOpCreatorRegister>(
                 new ge::CustomOpCreatorRegister(op_type, backend, priority, engine, creator))
             : nullptr;
```

## 6. 提供方准入约束

弱符号**不作为**新增接口的默认要求：新接口须经“分层准入评估”（接口评审确认：有跨版本使用场景牵引、使用方自身方案无法解决、调用路径可判空/可门控）后方可弱声明（编码红线GE框架规则3能力扩展方式）。
