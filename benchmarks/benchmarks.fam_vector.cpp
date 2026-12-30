#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <vector>

#include <benchmark/benchmark.h>

#include <vault/fam_vector/fam-vector.hpp>

namespace {

  constexpr std::uint64_t kSeed         = 12345;
  constexpr std::size_t   kLookupBatch  = 4096;
  constexpr std::size_t   kOverflowBase = 65'600; // > fam_vector's 16-bit max_inline_size (65'534)
  constexpr std::size_t   kOverflowCap  = 65'700;
  constexpr std::size_t   kOverflowOps  = 1024;

  template <typename T>
  using FamVec = vault::containers::fam_vector<T>;

  template <typename T>
  using StdVec = std::vector<T>;

  [[nodiscard]] auto make_random_indices(std::size_t count, std::size_t upper_bound) -> std::vector<std::size_t> {
    std::vector<std::size_t>                   indices(count);
    std::mt19937_64                            rng(kSeed + 1);
    std::uniform_int_distribution<std::size_t> dist(0, upper_bound - 1);
    for (auto& idx : indices) {
      idx = dist(rng);
    }
    return indices;
  }

  // -----------------------------------------------------------------------------
  // 1. Optimal for fam_vector: jagged array .size() scan (8 B vs 24 B handles)
  // -----------------------------------------------------------------------------

  template <typename Container>
  static void BM_JaggedArray_SizeScan(benchmark::State& state) {
    auto const             n = static_cast<std::size_t>(state.range(0));
    std::vector<Container> outer(n);

    std::mt19937_64                    rng(kSeed);
    std::uniform_int_distribution<int> coin(0, 1);
    std::uniform_int_distribution<int> len_dist(1, 4);

    for (std::size_t i = 0; i < n; ++i) {
      if (coin(rng) == 1) {
        int const len = len_dist(rng);
        outer[i].reserve(static_cast<std::size_t>(len));
        for (int j = 0; j < len; ++j) {
          outer[i].push_back(j);
        }
      }
    }

    auto const indices = make_random_indices(kLookupBatch, n);

    for (auto _ : state) {
      auto const* outer_ptr = outer.data();
      auto const* idx_ptr   = indices.data();
      benchmark::DoNotOptimize(outer_ptr);
      benchmark::DoNotOptimize(idx_ptr);

      std::size_t sum = 0;
      for (std::size_t i = 0; i < kLookupBatch; ++i) {
        sum += outer_ptr[idx_ptr[i]].size();
      }
      benchmark::DoNotOptimize(sum);
    }

    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(kLookupBatch));
  }

  // -----------------------------------------------------------------------------
  // 2. Optimal for fam_vector: sparse random reads (75% empty)
  // -----------------------------------------------------------------------------

  template <typename Container>
  static void BM_JaggedArray_SparseRandomRead(benchmark::State& state) {
    auto const             n = static_cast<std::size_t>(state.range(0));
    std::vector<Container> outer(n);

    std::mt19937_64                    rng(kSeed);
    std::uniform_int_distribution<int> sparse(0, 3);
    std::uniform_int_distribution<int> len_dist(1, 4);

    for (std::size_t i = 0; i < n; ++i) {
      if (sparse(rng) == 0) {
        int const len = len_dist(rng);
        outer[i].reserve(static_cast<std::size_t>(len));
        for (int j = 0; j < len; ++j) {
          outer[i].push_back(static_cast<int>(i) + j);
        }
      }
    }

    auto const indices = make_random_indices(kLookupBatch, n);

    for (auto _ : state) {
      auto const* outer_ptr = outer.data();
      auto const* idx_ptr   = indices.data();
      benchmark::DoNotOptimize(outer_ptr);
      benchmark::DoNotOptimize(idx_ptr);

      std::int64_t sum = 0;
      for (std::size_t i = 0; i < kLookupBatch; ++i) {
        auto const idx = idx_ptr[i];
        if (!outer_ptr[idx].empty()) {
          sum += outer_ptr[idx][0];
        }
      }
      benchmark::DoNotOptimize(sum);
    }

    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(kLookupBatch));
  }

  // -----------------------------------------------------------------------------
  // 3. Optimal for fam_vector: reversing an array of handles (3x less traffic)
  // -----------------------------------------------------------------------------

  template <typename Container>
  static void BM_HandleArray_Reverse(benchmark::State& state) {
    auto const             n = static_cast<std::size_t>(state.range(0));
    std::vector<Container> outer(n);

    for (std::size_t i = 0; i < n; i += 2) {
      outer[i].push_back(static_cast<int>(i));
    }

    for (auto _ : state) {
      std::reverse(outer.begin(), outer.end());
      benchmark::DoNotOptimize(outer.data());
      benchmark::ClobberMemory();
    }

    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(n));
  }

  // -----------------------------------------------------------------------------
  // 4. Baseline parity: sequential scan of a single contiguous vector
  // -----------------------------------------------------------------------------

  template <typename Container>
  static void BM_SequentialIteration(benchmark::State& state) {
    auto const n = static_cast<std::size_t>(state.range(0));
    Container  c;
    c.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
      c.push_back(static_cast<int>(i));
    }

    for (auto _ : state) {
      auto const* data_ptr = c.data();
      benchmark::DoNotOptimize(data_ptr);

      std::int64_t sum = 0;
      for (std::size_t i = 0; i < n; ++i) {
        sum += data_ptr[i];
      }
      benchmark::DoNotOptimize(sum);
    }

    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(n));
  }

  // -----------------------------------------------------------------------------
  // 5. Pathological for fam_vector: tight push_back loop on a single vector
  // -----------------------------------------------------------------------------

  template <typename Container, bool Reserve>
  static void BM_PushBack_SingleVector(benchmark::State& state) {
    auto const n = static_cast<std::size_t>(state.range(0));

    auto const                            batch = std::max<std::size_t>(1, 16384 / n);
    std::vector<std::optional<Container>> slots(batch);

    for (auto _ : state) {
      for (auto& slot : slots) {
        auto& c = slot.emplace();
        if constexpr (Reserve) {
          c.reserve(n);
        }
        for (std::size_t i = 0; i < n; ++i) {
          c.push_back(static_cast<int>(i));
        }
        benchmark::DoNotOptimize(c.data());
      }
      benchmark::ClobberMemory();

      state.PauseTiming();
      for (auto& slot : slots) {
        slot.reset();
      }
      state.ResumeTiming();
    }

    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(batch * n));
  }

  // -----------------------------------------------------------------------------
  // 6. Pathological for fam_vector: 16-bit inline-size sentinel overflow path
  // -----------------------------------------------------------------------------

  template <typename Container>
  static void BM_SizeSentinelOverflow_PushPop(benchmark::State& state) {
    Container c(kOverflowBase);
    c.reserve(kOverflowCap);

    for (auto _ : state) {
      std::size_t sum = 0;
      for (std::size_t i = 0; i < kOverflowOps; ++i) {
        c.push_back(std::byte{1});
        sum += c.size();
        c.pop_back();
      }
      benchmark::DoNotOptimize(sum);
    }

    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(kOverflowOps));
  }

} // namespace

BENCHMARK_TEMPLATE(BM_JaggedArray_SizeScan, FamVec<int>)->RangeMultiplier(4)->Range(4096, 524288);
BENCHMARK_TEMPLATE(BM_JaggedArray_SizeScan, StdVec<int>)->RangeMultiplier(4)->Range(4096, 524288);

BENCHMARK_TEMPLATE(BM_JaggedArray_SparseRandomRead, FamVec<int>)->RangeMultiplier(4)->Range(4096, 524288);
BENCHMARK_TEMPLATE(BM_JaggedArray_SparseRandomRead, StdVec<int>)->RangeMultiplier(4)->Range(4096, 524288);

BENCHMARK_TEMPLATE(BM_HandleArray_Reverse, FamVec<int>)->RangeMultiplier(4)->Range(4096, 262144);
BENCHMARK_TEMPLATE(BM_HandleArray_Reverse, StdVec<int>)->RangeMultiplier(4)->Range(4096, 262144);

BENCHMARK_TEMPLATE(BM_SequentialIteration, FamVec<int>)->RangeMultiplier(4)->Range(4096, 1 << 20);
BENCHMARK_TEMPLATE(BM_SequentialIteration, StdVec<int>)->RangeMultiplier(4)->Range(4096, 1 << 20);

BENCHMARK_TEMPLATE(BM_PushBack_SingleVector, FamVec<int>, false)
  ->RangeMultiplier(8)
  ->Range(64, 65536)
  ->Name("BM_PushBack_SingleVector/FamVec/Unreserved");
BENCHMARK_TEMPLATE(BM_PushBack_SingleVector, StdVec<int>, false)
  ->RangeMultiplier(8)
  ->Range(64, 65536)
  ->Name("BM_PushBack_SingleVector/StdVec/Unreserved");

BENCHMARK_TEMPLATE(BM_PushBack_SingleVector, FamVec<int>, true)
  ->RangeMultiplier(8)
  ->Range(64, 65536)
  ->Name("BM_PushBack_SingleVector/FamVec/Reserved");
BENCHMARK_TEMPLATE(BM_PushBack_SingleVector, StdVec<int>, true)
  ->RangeMultiplier(8)
  ->Range(64, 65536)
  ->Name("BM_PushBack_SingleVector/StdVec/Reserved");

BENCHMARK_TEMPLATE(BM_SizeSentinelOverflow_PushPop, FamVec<std::byte>);
BENCHMARK_TEMPLATE(BM_SizeSentinelOverflow_PushPop, StdVec<std::byte>);

BENCHMARK_MAIN();
