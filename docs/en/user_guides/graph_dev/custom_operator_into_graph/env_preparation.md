# Environment Preparation

<!-- md-trans-meta sourceCommit=498ac6bfbd89b64dce1893d96f3cfe8089c6e11d translatedAt=2026-12-07T08:16:26.784Z pushedAt=2026-12-15T10:46:01.132Z nl=2 -->

- Install the firmware and CANN software package: See [Environment Preparation](env_preparation.md) to install the firmware and CANN software package, and set the environment variables.

    The CANN software package provides header files for GE, acl, and others (include/graph, include/register, include/external).

- Install PyTorch, TorchNPU, and TorchAir: This is mandatory in PyTorch scenarios. For the compatibility with the CANN software package, click [here](https://www.hiascend.com/document/detail/en/Pytorch/2610/releasenote/docs/en/release_notes/release_notes.md) and view the "Release Notes \> Related Product Version Mapping" section.

    For detailed installation instructions, click [here](https://www.hiascend.com/document/detail/en/Pytorch/2610/index/index.html) and view the "Installation Guide \> Software Installation \> Installing TorchNPU" section. TorchAir, as a third-party library of TorchNPU, is installed together with the TorchNPU package.
