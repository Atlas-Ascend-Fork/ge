# aclgrphBuildModel支持的配置参数

本章节介绍调用[aclgrphBuildModel](../aclgrphBuildModel.md)接口时，build_options配置参数支持的配置项。配置参数以map映射表形式传入，key为参数类型，value为参数值，均为字符串格式，用于描述离线模型编译配置信息，作用域为当前编译的Graph（graph级别）。若与[aclgrphBuildInitialize](../aclgrphBuildInitialize.md)接口传入的global_options中存在重复配置项，则以aclgrphBuildModel传入的为准。
