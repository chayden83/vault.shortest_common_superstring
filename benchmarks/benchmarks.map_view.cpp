#include "benchmarks.map_view.hpp"
#include <algorithm>
#include <benchmark/benchmark.h>
#include <boost/unordered/unordered_flat_map.hpp>
#include <memory>
#include <random>

/**
 * @brief Baseline: Direct access to the Boost flat map.
 * The compiler can fully inline the hash and search logic here.
 */
static void BM_DirectAccess_Inlined(benchmark::State& state)
{
  const auto count = static_cast<std::size_t>(state.range(0));

  // We recreate a local container to allow the compiler to see the type
  boost::unordered_flat_map<std::string, int> container;
  std::vector<std::string>                    keys;
  container.reserve(count);
  keys.reserve(count);

  for (std::size_t i = 0; i < count; ++i) {
    auto key       = "key_" + std::to_string(i);
    container[key] = static_cast<int>(i);
    keys.push_back(key);
  }

  // Match bench::get_opaque_view's deterministic shuffle order
  std::mt19937 gen(42);
  std::shuffle(keys.begin(), keys.end(), gen);

  auto       i    = std::size_t{0};
  const auto mask = keys.size() - 1;

  for (auto _ : state) {
    const auto& key = keys[i++ & mask];

    // Manual pointer extraction to match map_view's internal logic
    auto  it  = container.find(key);
    auto* ptr = (it != container.end()) ? std::addressof(it->second) : nullptr;

    benchmark::DoNotOptimize(ptr);
  }
  state.SetItemsProcessed(state.iterations());
}

/**
 * @brief Overhead: Access through the type-erased map_view.
 * The view is created in a separate TU, forcing an indirect call.
 */
static void BM_ViewAccess_Indirect(benchmark::State& state)
{
  const auto  count = static_cast<std::size_t>(state.range(0));
  auto        view  = bench::get_opaque_view(count);
  const auto& keys  = bench::get_keys();

  auto       i    = std::size_t{0};
  const auto mask = keys.size() - 1;

  for (auto _ : state) {
    const auto& key = keys[i++ & mask];

    // This triggers the indirect VTable jump
    auto* ptr = view.find(key);

    benchmark::DoNotOptimize(ptr);
  }
  state.SetItemsProcessed(state.iterations());
}

// Power-of-two sizes (L1/L2-resident and L3/DRAM-straining) for bitmask indexing
BENCHMARK(BM_DirectAccess_Inlined)->Arg(1024)->Arg(65536)->Unit(benchmark::kNanosecond);
BENCHMARK(BM_ViewAccess_Indirect)->Arg(1024)->Arg(65536)->Unit(benchmark::kNanosecond);

BENCHMARK_MAIN();
