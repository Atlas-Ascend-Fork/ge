# ge\_finalize

## 功能说明

终结GE，释放所有资源。

## 函数原型

```python
ge_finalize() -> int
```

## 参数说明

无

## 返回值说明

\(int\)终结结果，0 表示成功。

## 约束说明

- 应用调用[GeApi.ge\_initialize](ge_initialize.md)成功后，应在GE业务结束且异步任务全部完成后、Python解释器退出前，显式调用本接口释放资源。
- 建议在应用的清理流程中调用本接口，避免依赖`__del__`在解释器退出时执行清理。
- 如果终结失败，抛出RuntimeError。
