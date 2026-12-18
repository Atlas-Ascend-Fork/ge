# Running a Graph Synchronously

<!-- md-trans-meta sourceCommit=1794f5f4efa2f769d01bc6c05ed71ef1d6755e80 translatedAt=2026-12-07T08:11:47.314Z pushedAt=2026-12-15T10:46:01.127Z nl=2 -->

This section describes the main APIs involved in synchronously running a graph and provides calling examples.

## Feature Overview

After a graph is built, if you want to **directly compile and run the graph to obtain the running result**, refer to this section. The main APIs involved are as follows. For a Session example of compiling and running a graph, see [graph\_run](https://gitee.com/ascend/samples/tree/master/cplusplus/level1_single_api/8_graphrun/graph_run).

In the OM2 scenario:

- If a compute graph is passed in, configure `ge.modelFormat = "7"` through the `options` parameter when calling `AddGraph` to use the OM2 execution path.
- If an execution graph is passed in, the OM2 execution path is used directly.

For details about the configuration method, refer to [experimental_parameters](../../../api/graph_engine_api/cpp/ge/options_params/experimental_parameters.md).

![Illustration](../figures/feature_intro_3.png)

1. Call [GEInitializeV2](../../../api/graph_engine_api/cpp/ge/GeSession/GEInitializeV2.md) to perform system initialization (which can also be called before the graph is built) and request system resources.
2. Call the [GeSession](../../../api/graph_engine_api/cpp/ge/GeSession/GESession.md) to create a Session class object and apply for Session resources.
3. Call [AddGraph](../../../api/graph_engine_api/cpp/ge/GeSession/AddGraph.md) to add the defined graph to the Session class object.
4. Call [RunGraph](../../../api/graph_engine_api/cpp/ge/GeSession/RunGraph.md) to run the graph.
5. Call [GEFinalizeV2](../../../api/graph_engine_api/cpp/ge/GeSession/GEFinalizeV2.md) to release system resources.

## Development Example

1. Include the header files.

    ```c++
    #include "ge_api_v2.h"
    ```

2. Request system resources.

    After the graph is defined, call GEInitializeV2 to perform system initialization (it can also be called before the graph is defined) to request system resources. The example code is as follows:

    ```c++
    std::map<AscendString, AscendString>config = {{"ge.exec.deviceId", "0"},
                                                  {"ge.graphRunMode", "1"}};
    Status ret = ge::GEInitializeV2(config);
    ```

    You can pass the initialization information for GE running through config. The configuration parameters ge.exec.deviceId and ge.graphRunMode specify the device on which the GE instance runs and the graph execution mode, respectively (set to 0 for online inference and 1 for training). For more configurations, see [options Parameters](../../../api/graph_engine_api/cpp/ge/options_params/options_parameters_description.md).

3. Add a graph object and run the graph.

    To run the defined graph, first create a Session object, then call the AddGraph API to add the graph, and finally call the RunGraph API to run the graph. The sample code is as follows:

    ```c++
    std::map<AscendString, AscendString>options;
    // In the OM2 scenario, if a computation graph is passed in, configure ge.modelFormat as "7" through the options parameter during AddGraph to use the OM2 execution path
    std::map<AscendString, AscendString> graph_options = {{"ge.modelFormat", "7"}};
    // Create a Session object
    ge::GeSession *session = new GeSession(options);
    // Check whether the Session is created successfully
    if(session == nullptr) {
      std::cout << "Create session failed." << std::endl;
      // ...
      // ...
      // Release resources
      ge::GEFinalizeV2();
      return FAILED;
    }
    // Prepare the Graph ID to be added to the Session and create an empty Graph object
    uint32_t conv_graph_id = 0;
    ge::Graph conv_graph;

    // Add the Graph to the Session
    Status ret = session->AddGraph(conv_graph_id, conv_graph, graph_options);
    if(ret != SUCCESS) {
      // ...
      // ...
      // Release resources
      ge::GEFinalizeV2();
      delete session;
      return FAILED;
    }
    // Prepare the input and output tensors
    std::vector<gert::Tensor> input_cov;
    std::vector<gert::Tensor> output_cov;

    // Run the Graph with the specified ID
    ret = session->RunGraph(conv_graph_id, input_cov, output_cov);
    if(ret != SUCCESS) {
      // ...
      // ...
      // Release resources and destroy the Session
      ge::GEFinalizeV2();
      delete session;
      return FAILED;
    }
    ```

    Users can pass in **options** to configure graph running-related configuration information. For details about the configuration, see the [GESession constructor](../../../api/graph_engine_api/cpp/ge/GeSession/GESession.md).

    The data obtained after the graph runs is stored in the Tensor output\_cov.

4. After the graph runs, call GEFinalizeV2 to release resources.

    ```c++
    ret = ge::GEFinalizeV2();
    ```
