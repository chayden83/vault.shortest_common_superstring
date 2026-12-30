---
name: vault-test-bench
description: Use when writing, updating, or running Catch2 v3 unit tests or Google Benchmark harnesses.
---

# Unit Tests & Benchmarks

- **Unit tests:** Use Catch2 v3; run in a **Debug** build configuration.
- **Benchmarks:** Use Google Benchmark; run in a **Release** build configuration.
- Register new test/benchmark executables in the module's `CMakeLists.txt`.
- Report the exact CMake/CTest command and build type used for verification.
