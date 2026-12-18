# Synchronous and Asynchronous API Description

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T06:27:22.689Z pushedAt=2026-12-16T02:04:46.473Z nl=2 -->

CANN Runtime supports the following types of explicit synchronization. After such an API is called, the host thread blocks until the related tasks are complete.

- **Device synchronization: for example, aclrtSynchronizeDevice**

    Blocks the current host thread until all explicitly or implicitly created streams on the device complete all previously submitted tasks. Use this function as little as possible to avoid delaying host execution.

- **Stream synchronization: for example, aclrtSynchronizeStream**

    Blocks the current host thread until all submitted tasks in the specified stream are complete.

- **Event synchronization: for example, aclrtSynchronizeEvent**

    Blocks the current host thread until the specified event is complete. This is a finer-grained synchronization.

**For asynchronous APIs**, after the host thread calls an asynchronous API, the call only dispatches the task and does not indicate that task execution has succeeded. Before the task is complete, the asynchronous API has already returned success to the host thread. You must explicitly call the synchronization APIs provided by Runtime to block the host thread and wait for task completion. Otherwise, unknown issues such as training or inference service exceptions and device disconnection or card loss may occur.
