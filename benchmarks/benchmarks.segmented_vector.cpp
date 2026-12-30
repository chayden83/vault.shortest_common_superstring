#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory_resource>
#include <optional>
#include <random>
#include <vector>

#include <benchmark/benchmark.h>

// Include your header here
#include <vault/segmented_vector/segmented_vector.hpp>

// -----------------------------------------------------------------------------
// Benchmarking Config
// -----------------------------------------------------------------------------
using ValueType = size_t; // Simple type to measure container overhead specifically

// -----------------------------------------------------------------------------
// 1. Pure Append Benchmark (Push Back)
// -----------------------------------------------------------------------------

template <typename Container>
static void BM_PushBack(benchmark::State& state) {
  auto const                            n     = static_cast<std::size_t>(state.range(0));
  auto const                            batch = std::max<std::size_t>(1, 16384 / n);
  std::vector<std::optional<Container>> slots(batch);

  for (auto _ : state) {
    for (auto& slot : slots) {
      auto& c = slot.emplace();
      for (std::size_t i = 0; i < n; ++i) {
        c.push_back(i);
      }
      benchmark::DoNotOptimize(c.size());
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

// Register for segmented_vector
BENCHMARK_TEMPLATE(BM_PushBack, segmented_vector<ValueType>)->RangeMultiplier(8)->Range(8, 2 << 15);

// Register for std::deque
BENCHMARK_TEMPLATE(BM_PushBack, std::deque<ValueType>)->RangeMultiplier(8)->Range(8, 2 << 15);

// Register for std::vector
BENCHMARK_TEMPLATE(BM_PushBack, std::vector<ValueType>)->RangeMultiplier(8)->Range(8, 2 << 15);

// -----------------------------------------------------------------------------
// 2. Pure Random Access Benchmark
// -----------------------------------------------------------------------------

template <typename Container>
static void BM_RandomAccess(benchmark::State& state) {
  // Setup container
  auto const n = static_cast<std::size_t>(state.range(0));
  Container  c;
  for (std::size_t i = 0; i < n; ++i) {
    c.push_back(i);
  }

  // Power-of-two index table scaled with N so large containers exercise L2/L3/DRAM
  auto const                                 table_size = std::min<std::size_t>(n, 65536);
  auto const                                 mask       = table_size - 1;
  std::vector<std::size_t>                   indices(table_size);
  std::mt19937_64                            rng(12345);
  std::uniform_int_distribution<std::size_t> dist(0, n - 1);
  for (auto& idx : indices) {
    idx = dist(rng);
  }

  std::size_t batch_idx = 0;

  for (auto _ : state) {
    // Prevent LICM across iterations while keeping inner loop barrier-free
    auto const* idx_ptr = indices.data();
    benchmark::DoNotOptimize(idx_ptr);

    std::size_t sum = 0;
    for (std::size_t i = 0; i < 1024; ++i) {
      sum += c[idx_ptr[batch_idx++ & mask]];
    }
    benchmark::DoNotOptimize(sum);
  }
  state.SetItemsProcessed(state.iterations() * 1024);
}

BENCHMARK_TEMPLATE(BM_RandomAccess, segmented_vector<ValueType>)->Range(1 << 10, 1 << 20); // 1K to 1M elements
BENCHMARK_TEMPLATE(BM_RandomAccess, std::deque<ValueType>)->Range(1 << 10, 1 << 20);
BENCHMARK_TEMPLATE(BM_RandomAccess, std::vector<ValueType>)->Range(1 << 10, 1 << 20);

// -----------------------------------------------------------------------------
// 3. Read/Write Ratio (The "Tipping Point" Test)
// -----------------------------------------------------------------------------
// Pre-generates a fixed batch of read/write operations and keeps the container
// bounded at max_size (pop_back + push_back on writes) to avoid per-op
// PauseTiming(), in-loop RNG overhead, and unbounded memory growth.
//
// Arguments:
// Arg(0): Container size (fixed at 100,000 for this test)
// Arg(1): Read Percentage (0 to 100).
//         0 = All Writes. 100 = All Reads.
// -----------------------------------------------------------------------------

template <typename Container>
static void BM_MixedReadWrite(benchmark::State& state) {
  auto const max_size        = static_cast<std::size_t>(state.range(0));
  auto const read_percentage = state.range(1);

  constexpr std::size_t kInitialSize = 1000;
  Container             base;
  for (std::size_t i = 0; i < kInitialSize; ++i) {
    base.push_back(static_cast<ValueType>(i));
  }

  struct Op {
    std::size_t idx;
    bool        is_read;
  };

  std::vector<Op> ops(max_size);

  std::mt19937_64                     rng(12345);
  std::uniform_int_distribution<long> op_dist(0, 99);
  std::size_t                         sim_size = kInitialSize;
  for (auto& op : ops) {
    op.is_read = (op_dist(rng) < read_percentage);
    if (op.is_read) {
      op.idx = std::uniform_int_distribution<std::size_t>(0, sim_size - 1)(rng);
    } else {
      op.idx = 0;
      ++sim_size;
    }
  }

  std::optional<Container> slot;
  for (auto _ : state) {
    state.PauseTiming();
    slot.reset();
    auto& c = slot.emplace(base);
    state.ResumeTiming();

    auto const* ops_ptr = ops.data();
    benchmark::DoNotOptimize(ops_ptr);

    ValueType sum = 0;
    for (std::size_t i = 0; i < max_size; ++i) {
      if (ops_ptr[i].is_read) {
        sum += c[ops_ptr[i].idx];
      } else {
        c.push_back(static_cast<ValueType>(i));
      }
    }
    benchmark::DoNotOptimize(sum);
    benchmark::DoNotOptimize(c.size());
    benchmark::ClobberMemory();
  }

  state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(max_size));
}

static void CustomArguments(benchmark::internal::Benchmark* b) {
  int N = 100000;
  b->Args({N, 0});   // 100% Write
  b->Args({N, 20});  // 80% Write, 20% Read
  b->Args({N, 50});  // 50% Write, 50% Read
  b->Args({N, 80});  // 20% Write, 80% Read
  b->Args({N, 90});  // 10% Write, 90% Read
  b->Args({N, 95});  // 5% Write, 95% Read
  b->Args({N, 99});  // 1% Write, 99% Read
  b->Args({N, 100}); // 100% Read
}

BENCHMARK_TEMPLATE(BM_MixedReadWrite, segmented_vector<ValueType>)->Apply(CustomArguments);
BENCHMARK_TEMPLATE(BM_MixedReadWrite, std::deque<ValueType>)->Apply(CustomArguments);
BENCHMARK_TEMPLATE(BM_MixedReadWrite, std::vector<ValueType>)->Apply(CustomArguments);

// Define PMR-compatible aliases for monotonic allocator comparison
using PmrSegmentedVector = segmented_vector<size_t, std::pmr::polymorphic_allocator<size_t>>;
using PmrVector          = std::pmr::vector<size_t>;
using PmrDeque           = std::pmr::deque<size_t>;

template <typename PmrContainer>
static void BM_PushBack_Monotonic(benchmark::State& state) {
  auto const n = static_cast<std::size_t>(state.range(0));

  // Large enough to hold N elements + geometric/spine growth overhead without upstream allocation.
  auto const             buffer_size = (n * sizeof(size_t)) * 4 + 8192;
  std::vector<std::byte> buffer(buffer_size);

  for (auto _ : state) {
    std::pmr::monotonic_buffer_resource pool(buffer.data(), buffer.size(), std::pmr::null_memory_resource());
    PmrContainer                        c(&pool);

    for (std::size_t i = 0; i < n; ++i) {
      c.push_back(i);
    }

    benchmark::DoNotOptimize(c.size());
    benchmark::DoNotOptimize(buffer.data());
    benchmark::ClobberMemory();
  }
  state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(n));
  state.SetComplexityN(state.range(0));
}

BENCHMARK_TEMPLATE(BM_PushBack_Monotonic, PmrSegmentedVector)->RangeMultiplier(8)->Range(8, 2 << 15)->Complexity();
BENCHMARK_TEMPLATE(BM_PushBack_Monotonic, PmrDeque)->RangeMultiplier(8)->Range(8, 2 << 15)->Complexity();
BENCHMARK_TEMPLATE(BM_PushBack_Monotonic, PmrVector)->RangeMultiplier(8)->Range(8, 2 << 15)->Complexity();

// -----------------------------------------------------------------------------
// 4. Iteration Benchmark (Traverse All Elements)
// -----------------------------------------------------------------------------

template <typename Container>
static void BM_Iteration(benchmark::State& state) {
  auto const n = static_cast<std::size_t>(state.range(0));
  Container  c;
  for (std::size_t i = 0; i < n; ++i) {
    c.push_back(static_cast<typename Container::value_type>(i));
  }

  for (auto _ : state) {
    // Prevent LICM across iterations without adding per-element barrier overhead
    auto const* c_ptr = &c;
    benchmark::DoNotOptimize(c_ptr);

    std::size_t sum = 0;
    for (const auto& val : *c_ptr) {
      sum += val;
    }
    benchmark::DoNotOptimize(sum);
  }

  state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(n));
}

BENCHMARK_TEMPLATE(BM_Iteration, segmented_vector<size_t>)->Range(1 << 12, 1 << 20);
BENCHMARK_TEMPLATE(BM_Iteration, std::deque<size_t>)->Range(1 << 12, 1 << 20);
BENCHMARK_TEMPLATE(BM_Iteration, std::vector<size_t>)->Range(1 << 12, 1 << 20);

template <typename Container>
static void BM_ForEachSegment(benchmark::State& state) {
  auto const n = static_cast<std::size_t>(state.range(0));
  Container  c;
  for (std::size_t i = 0; i < n; ++i) {
    c.push_back(i);
  }

  for (auto _ : state) {
    auto const* c_ptr = &c;
    benchmark::DoNotOptimize(c_ptr);

    std::size_t sum = 0;
    c_ptr->for_each_segment([&](size_t val) { sum += val; });
    benchmark::DoNotOptimize(sum);
  }
  state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(n));
}

BENCHMARK_TEMPLATE(BM_ForEachSegment, segmented_vector<size_t>)->Range(1 << 12, 1 << 20);

BENCHMARK_MAIN();
