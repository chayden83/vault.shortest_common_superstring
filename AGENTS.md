# C++23 Repository Rules

## Workflow & Safety

- Do not modify source files without explicit approval; construct a
  plan, present trade-offs (clarity vs. performance), and wait for
  instructions.
- When emitting or updating a source file, emit the complete file
  unless instructed otherwise.
- Do not remove pre-existing inline comments unless they are
  inaccurate.

## Language & Style

- Standard: C++23 unless instructed otherwise.
- Naming: `snake_case`.
- Initialization: prefer `auto x = y{...}` ("almost always auto").
- Move definitions to `.cpp` files to reduce compile times; notify me
  first if the performance impact is likely non-negligible even with
  LTO.
- Prefer iterators over raw pointers, compile-time constructs over
  runtime ones where feasible, and functional approaches over OOP.
- Annotate pure functions and constructors with `[[nodiscard]]`, and
  mark functions `constexpr` when possible.
- Use C++20 concepts for all templates (preferring standard concepts;
  place custom concepts in `<ns>::concepts`).
- Obey the C++ Core Guidelines; notify me before deviating.

## On-Demand Workflows (Skills)

- When adding or modifying `vault-*` clang-tidy checks, load the
  `vault-tidy-check` skill.
- When writing or updating unit tests or benchmarks, load the
  `vault-test-bench` skill.
