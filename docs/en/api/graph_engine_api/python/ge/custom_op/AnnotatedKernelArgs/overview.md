# Overview

<!-- md-trans-meta sourceCommit=1ae14f31c8fb50fd45ed982f82fbb1189669f808 translatedAt=2026-12-07T07:28:42.478Z pushedAt=2026-12-16T02:04:46.588Z nl=2 -->

`AnnotatedKernelArgs` declares the parameter order of a single kernel launch. It can only be created by [AnnotatedArgsContext.create_kernel_args](../AnnotatedArgsContext/create_kernel_args.md) and cannot be constructed directly.

Each call to `append_input`, `append_output`, `append_workspace`, `append_scalar`, or `append_custom_data_block` appends a parameter to the end. The call order determines the parameter order of the kernel launch, and these methods have no fixed call sequence. After appending is complete, pass the object to [AnnotatedArgsContext.add_launch](../AnnotatedArgsContext/add_launch.md) to submit it.

This object is a borrowed object and can only be used within the current `declare_launch_args` callback. The object becomes invalid after the callback ends. After `add_launch` is called, the object is consumed. Both cases cause subsequent access to raise `RuntimeError`.
