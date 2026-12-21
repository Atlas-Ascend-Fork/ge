# build\_finalize

## 产品支持情况

全量芯片支持。

## 功能说明

系统完成模型构建后，通过该接口释放资源。

## 函数原型

```python
build_finalize() -> None
```

## 参数说明

无。

## 返回值说明

无。

## 约束说明

- 应用调用[build\_initialize](build_initialize.md)成功后，应在全部模型构建任务结束后、Python解释器退出前，显式调用本接口一次。
- 建议在应用的清理流程中调用本接口，避免依赖`__del__`在解释器退出时执行清理。
