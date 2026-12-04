# AnnotatedArgs 声明式地址刷新自定义算子样例

本目录按在线、离线和语言组织样例，C++ 与 Python 分别提供独立实现：

- [online/cpp](./online/cpp/README.md)：C++ 在线性能对比样例。
- [online/python](./online/python/README.md)：Python 在线性能对比样例。
- [offline/cpp](./offline/cpp/README.md)：C++ AIR/OM 生成、AnnotatedArgs 声明和 ACL 执行样例。
- [offline/python](./offline/python/README.md)：Python 装饰器原型注册、infer-meta、地址声明以及离线 AIR/OM 执行样例。

在线入口适合比较有无地址刷新时的重复执行效果，离线入口演示 GE 如何将声明的下发数据保存到 OM。各入口的编译依赖和 ACL 运行要求见对应 README。
