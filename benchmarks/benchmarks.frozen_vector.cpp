#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <numeric>
#include <optional>
#include <vector>

#include <benchmark/benchmark.h>

#include <vault/frozen_vector/frozen_vector.hpp>
#include <vault/frozen_vector/frozen_vector_builder.hpp>
#include <vault/frozen_vector/local_shared_storage_policy.hpp>
#include <vault/frozen_vector/shared_storage_policy.hpp>
#include <vault/frozen_vector/unique_storage_policy.hpp>

using namespace frozen;

// ============================================================================
// CONFIGURATION
// ============================================================================

using StdVec = std::vector<int>;

using AtomicVec = frozen_vector_builder<int, shared_storage_policy<int>>;
using UniqueVec = frozen_vector_builder<int, unique_storage_policy<int>>;
using LocalVec  = frozen_vector_builder<int, local_shared_storage_policy<int>>;

// ============================================================================
// BENCHMARK: Copying (The Key Differentiator)
// ============================================================================

template <typename VecT>
static void run_batched_copy(benchmark::State& state, VecT const& src, std::size_t n) {
  // Batch copies so destructor teardown under PauseTiming() is amortized across
  // enough work to avoid per-iteration timer overhead.
  constexpr std::size_t kCopyBatch = 1024;
  auto const            batch      = std::is_same_v<VecT, StdVec> ? std::max<std::size_t>(1, 16384 / n) : kCopyBatch;
  std::vector<std::optional<VecT>> copies(batch);

  for (auto _ : state) {
    for (auto& slot : copies) {
      auto& copy = slot.emplace(src);
      benchmark::DoNotOptimize(copy.data());
    }
    benchmark::ClobberMemory();

    state.PauseTiming();
    for (auto& slot : copies) {
      slot.reset();
    }
    state.ResumeTiming();
  }
  state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(batch));
}

static void BM_StdVector_Copy(benchmark::State& state) {
  auto const n = static_cast<std::size_t>(state.range(0));
  StdVec     src(n);
  run_batched_copy(state, src, n);
}

static void BM_AtomicShared_Copy(benchmark::State& state) {
  auto const n = static_cast<std::size_t>(state.range(0));
  AtomicVec  builder(n);
  auto       src = std::move(builder).freeze();
  run_batched_copy(state, src, n);
}

static void BM_LocalShared_Copy(benchmark::State& state) {
  auto const n = static_cast<std::size_t>(state.range(0));
  LocalVec   builder(n);
  // Explicitly freeze to local const handle
  auto src = std::move(builder).freeze<local_shared_ptr<const int[]>>();
  run_batched_copy(state, src, n);
}

// ============================================================================
// BENCHMARK: Construction (Allocation Overhead)
// ============================================================================

template <typename VecT>
static void run_batched_construct(benchmark::State& state) {
  auto const                       n     = static_cast<std::size_t>(state.range(0));
  auto const                       batch = std::max<std::size_t>(1, 16384 / n);
  std::vector<std::optional<VecT>> slots(batch);

  for (auto _ : state) {
    for (auto& slot : slots) {
      auto& v = slot.emplace(n);
      benchmark::DoNotOptimize(v.data());
    }
    benchmark::ClobberMemory();

    state.PauseTiming();
    for (auto& slot : slots) {
      slot.reset();
    }
    state.ResumeTiming();
  }
  state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(batch));
}

static void BM_StdVector_Construct(benchmark::State& state) {
  run_batched_construct<StdVec>(state);
}

static void BM_AtomicShared_Construct(benchmark::State& state) {
  run_batched_construct<AtomicVec>(state);
}

static void BM_Unique_Construct(benchmark::State& state) {
  run_batched_construct<UniqueVec>(state);
}

static void BM_LocalShared_Construct(benchmark::State& state) {
  run_batched_construct<LocalVec>(state);
}

// ============================================================================
// BENCHMARK: Interleaved Work (Latency Hiding)
// Purpose: Demonstrate how non-atomic ops allow ILP (Instruction Level
// Parallelism) to hide the cost of the copy, whereas atomics force
// serialization.
// ============================================================================

template <typename VectorType>
static void BM_InterleavedWork(benchmark::State& state) {
  size_t     N = 1000; // Small vector to keep data in cache
  VectorType builder(N);
  auto       src = std::move(builder).freeze();

  int seed = 42;

  for (auto _ : state) {
    benchmark::DoNotOptimize(seed);
    int a0 = seed;
    int a1 = seed + 1;
    int a2 = seed + 2;
    int a3 = seed + 3;

    // Block 1: 4 independent accumulator chains (genuine ILP)
    a0 += 3;
    a1 += 5;
    a2 += 7;
    a3 += 11;
    a0 ^= (a0 << 1);
    a1 ^= (a1 << 1);
    a2 ^= (a2 << 1);
    a3 ^= (a3 << 1);
    a0 += 13;
    a1 += 17;
    a2 += 19;
    a3 += 23;
    a0 ^= (a0 >> 1);
    a1 ^= (a1 >> 1);
    a2 ^= (a2 >> 1);
    a3 ^= (a3 >> 1);

    // INTERFERENCE: Copy the vector
    // Atomic: Acts as a fence. Stops the math pipeline.
    // Local: CPU schedules this independently.
    auto copy = src;

    // Block 2: 4 independent accumulator chains
    a0 += 29;
    a1 += 31;
    a2 += 37;
    a3 += 41;
    a0 ^= (a0 << 2);
    a1 ^= (a1 << 2);
    a2 ^= (a2 << 2);
    a3 ^= (a3 << 2);
    a0 += 43;
    a1 += 47;
    a2 += 53;
    a3 += 59;
    a0 ^= (a0 >> 2);
    a1 ^= (a1 >> 2);
    a2 ^= (a2 >> 2);
    a3 ^= (a3 >> 2);

    int total = a0 + a1 + a2 + a3;
    benchmark::DoNotOptimize(total);
    benchmark::DoNotOptimize(copy.data());
  }
  state.SetItemsProcessed(state.iterations());
}

// ============================================================================
// REGISTER BENCHMARKS
// ============================================================================

BENCHMARK(BM_StdVector_Copy)->Range(1024, 1024 * 1024);
BENCHMARK(BM_AtomicShared_Copy)->Range(1024, 1024 * 1024);
BENCHMARK(BM_LocalShared_Copy)->Range(1024, 1024 * 1024);

BENCHMARK(BM_StdVector_Construct)->Range(1024, 1024 * 1024);
BENCHMARK(BM_AtomicShared_Construct)->Range(1024, 1024 * 1024);
BENCHMARK(BM_Unique_Construct)->Range(1024, 1024 * 1024);
BENCHMARK(BM_LocalShared_Construct)->Range(1024, 1024 * 1024);

BENCHMARK_TEMPLATE(BM_InterleavedWork, AtomicVec);
BENCHMARK_TEMPLATE(BM_InterleavedWork, LocalVec);

BENCHMARK_MAIN();
