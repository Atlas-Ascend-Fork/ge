# GetOption

## 产品支持情况

全量芯片支持。

## 头文件/库文件

- 头文件：\#include <exe\_graph/runtime/eager\_op\_execution\_context.h\>
- 库文件：liblowering.so

## 功能说明

选项按全局、会话、图三级合并语义查询（图级优先级最高），供自定义算子在[`Execute`](../../ge/EagerExecuteOp/Execute.md)回调中读取影响自身行为的配置项（如`ge.exec.atomicCleanPolicy`、`ge.hardwareInfo`等），无需感知选项的来源层级。

## 函数原型

```c++
ge::graphStatus GetOption(const ge::AscendString &option_key, ge::AscendString &option_value) const
```

## 参数说明

| 参数名 | 输入/输出 | 描述 |
| --- | --- | --- |
| option_key | 输入 | 选项key，如`ge.exec.atomicCleanPolicy`。 |
| option_value | 输出 | 查询到的选项取值。查询失败时不写出。 |

## 返回值说明

| 参数名 | 类型 | 说明 |
| --- | --- | --- |
| - | ge::graphStatus | 查询成功返回`GRAPH_SUCCESS`；选项未配置或当前上下文不可用时返回失败状态码（不写出value）。 |

## 约束说明

- 仅在[`Execute`](../../ge/EagerExecuteOp/Execute.md)回调内调用有效，读取当前执行上下文可见的选项，算子不应依赖跨轮一致性；选项取值为字符串语义，数值含义由选项自身约定，算子需自行解析。
- V2执行器仅向自定义算子透传以下option：
  - `ge.exec.staticMemoryPolicy`
  - `ge.exec.atomicCleanPolicy`
  - `ge.hardwareInfo`
- 其余key在异步执行线程上查询会返回失败。

## 调用示例

`Execute`回调定义于`ge::EagerExecuteOp`（非`BaseCustomOp`），在线执行时由框架调用：

```c++
class MyOp : public ge::EagerExecuteOp {
  ge::graphStatus Execute(gert::EagerOpExecutionContext *ctx) override {
    // 读取影响自身行为的配置项：无需感知选项来自全局、会话还是图级（三级已合并）
    ge::AscendString atomic_clean_policy;
    const ge::graphStatus ret = ctx->GetOption("ge.exec.atomicCleanPolicy", atomic_clean_policy);
    if (ret != ge::GRAPH_SUCCESS) {
      // 选项未配置或当前上下文不可用：此时option_value未被写出，不得使用
      return ge::GRAPH_FAILED;
    }
    // 取值为字符串语义，数值含义由选项自身约定，算子需自行解析
    // 例如atomic_clean_policy可能为"1"、"2"等字符串形式

    // 非透传的key在异步执行线程上查询会返回失败，算子需按失败路径处理
    ge::AscendString other_option;
    if (ctx->GetOption("ge.someOtherOption", other_option) != ge::GRAPH_SUCCESS) {
      // 走默认行为
    }
    // ...
    return ge::GRAPH_SUCCESS;
  }
};
```
