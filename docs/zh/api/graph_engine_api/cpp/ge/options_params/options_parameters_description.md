# options参数说明

本章节介绍GE图开发接口中options配置参数的使用说明。[GEInitialize](../Session/GEInitialize.md)、[Session构造函数](../Session/Session_constructor_and_destructor.md)、[AddGraph](../Session/AddGraph.md)等接口的options参数均以map映射表形式传入，key为参数类型，value为参数值，均为字符串格式。各参数按生效范围分为全局、session、graph级别，配置时请注意参数的生效级别（详见各参数说明中的"生效级别"）。
