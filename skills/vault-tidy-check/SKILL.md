---
name: vault-tidy-check
description: Use when adding, modifying, or registering a custom vault-* clang-tidy AST check in src/vault/tidy/.
---

# Adding a `vault-*` clang-tidy Check

1. Create header and implementation under `src/vault/tidy/` following existing `*-check.{hpp,cpp}` naming.
2. Register the check in `src/vault/tidy/vault-tidy-module.cpp`.
3. Add or update the CMake target registration.
4. Add CMake regex-based test cases (do **not** use Catch2 for `clang-tidy` check validation).
5. Run the targeted CTest suite and verify regex matches pass before summarizing.
