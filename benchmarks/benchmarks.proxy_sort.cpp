#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <random>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include <benchmark/benchmark.h>

// ------------------------------------------------------------------------
// Types & Core Logic
// ------------------------------------------------------------------------

struct proxy_item {
  uint64_t         proxy;
  std::string_view key;
  int              value;
};

[[nodiscard]] constexpr auto
pair_comparator(const std::pair<std::string_view, int>& a, const std::pair<std::string_view, int>& b) noexcept -> bool {
  return a.first < b.first;
}

[[nodiscard]] constexpr auto proxy_comparator(const proxy_item& a, const proxy_item& b) noexcept -> bool {
  if (a.proxy != b.proxy) {
    return a.proxy < b.proxy;
  }
  return a.key < b.key;
}

[[nodiscard]] inline auto build_proxy(std::string_view s) noexcept -> uint64_t {
  auto       buffer   = uint64_t{0};
  const auto copy_len = std::min<std::size_t>(s.size(), sizeof(uint64_t));

  if (copy_len > 0) {
    std::memcpy(&buffer, s.data(), copy_len);
  }

  if constexpr (std::endian::native == std::endian::little) {
    return std::byteswap(buffer);
  }
  return buffer;
}

// ------------------------------------------------------------------------
// Data Generation
// ------------------------------------------------------------------------

enum class entropy_kind { high, mixed, low };

constexpr std::size_t kMaxElements  = 65536;
constexpr std::size_t kPermutations = 16; // power-of-two ring buffer to defeat branch-predictor memorization

[[nodiscard]] inline auto generate_strings(std::size_t num_elements, entropy_kind kind) -> std::vector<std::string> {
  auto result = std::vector<std::string>{};
  result.reserve(num_elements);
  auto rng  = std::mt19937_64{42};
  auto dist = std::uniform_int_distribution<std::uint64_t>{};

  for (auto i = std::size_t{0}; i < num_elements; ++i) {
    auto suffix = std::to_string(i);
    suffix.insert(suffix.begin(), 6 - std::min(std::size_t{6}, suffix.size()), '0');

    switch (kind) {
    case entropy_kind::high:
      result.push_back("id_" + suffix + "_trailing_padding_data_" + std::to_string(dist(rng) % 1000));
      break;
    case entropy_kind::mixed:
      // ~50% share an 8+ byte prefix ("property_"), ~50% have distinct prefixes ("id_XXXXXX")
      if ((i & 1u) == 0u) {
        result.push_back("property_" + suffix + "_padding_data");
      } else {
        result.push_back("id_" + suffix + "_trailing_padding_data");
      }
      break;
    case entropy_kind::low:
      result.push_back("property_" + suffix + "_padding_data");
      break;
    }
  }
  return result;
}

static const auto high_entropy_storage  = generate_strings(kMaxElements, entropy_kind::high);
static const auto mixed_entropy_storage = generate_strings(kMaxElements, entropy_kind::mixed);
static const auto low_entropy_storage   = generate_strings(kMaxElements, entropy_kind::low);

[[nodiscard]] inline auto get_storage(entropy_kind kind) -> const std::vector<std::string>& {
  switch (kind) {
  case entropy_kind::high:
    return high_entropy_storage;
  case entropy_kind::mixed:
    return mixed_entropy_storage;
  case entropy_kind::low:
    return low_entropy_storage;
  }
  return high_entropy_storage;
}

[[nodiscard]] inline auto make_pair_permutations(const std::vector<std::string>& storage, std::size_t n)
  -> std::vector<std::vector<std::pair<std::string_view, int>>> {
  auto base = std::vector<std::pair<std::string_view, int>>{};
  base.reserve(n);
  for (std::size_t i = 0; i < n; ++i) {
    base.emplace_back(storage[i], static_cast<int>(i));
  }

  auto perms = std::vector<std::vector<std::pair<std::string_view, int>>>(kPermutations, base);
  auto rng   = std::mt19937_64{42};
  for (auto& p : perms) {
    std::ranges::shuffle(p, rng);
  }
  return perms;
}

[[nodiscard]] inline auto make_proxy_permutations(const std::vector<std::string>& storage, std::size_t n)
  -> std::vector<std::vector<proxy_item>> {
  auto base = std::vector<proxy_item>{};
  base.reserve(n);
  for (std::size_t i = 0; i < n; ++i) {
    base.push_back(proxy_item{build_proxy(storage[i]), storage[i], static_cast<int>(i)});
  }

  auto perms = std::vector<std::vector<proxy_item>>(kPermutations, base);
  auto rng   = std::mt19937_64{42};
  for (auto& p : perms) {
    std::ranges::shuffle(p, rng);
  }
  return perms;
}

// ------------------------------------------------------------------------
// Benchmarks
// ------------------------------------------------------------------------

template <entropy_kind Kind>
static void bm_baseline_sort(benchmark::State& state) {
  auto const n     = static_cast<std::size_t>(state.range(0));
  auto const perms = make_pair_permutations(get_storage(Kind), n);
  auto const batch = std::max<std::size_t>(1, 4096 / n);

  std::vector<std::vector<std::pair<std::string_view, int>>> work(batch);
  std::size_t                                                perm_idx = 0;

  for (auto _ : state) {
    state.PauseTiming();
    for (std::size_t b = 0; b < batch; ++b) {
      work[b] = perms[(perm_idx + b) & (kPermutations - 1)];
    }
    perm_idx += batch;
    state.ResumeTiming();

    for (auto& w : work) {
      std::sort(w.begin(), w.end(), pair_comparator);
      benchmark::DoNotOptimize(w.data());
    }
    benchmark::ClobberMemory();
  }
  state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(batch * n));
}

// End-to-end: builds proxy keys from pairs AND sorts (fair apples-to-apples vs baseline)
template <entropy_kind Kind>
static void bm_proxy_e2e_sort(benchmark::State& state) {
  auto const n     = static_cast<std::size_t>(state.range(0));
  auto const perms = make_pair_permutations(get_storage(Kind), n);
  auto const batch = std::max<std::size_t>(1, 4096 / n);

  std::vector<std::vector<proxy_item>> work(batch, std::vector<proxy_item>(n));
  std::size_t                          perm_idx = 0;

  for (auto _ : state) {
    auto const base_idx = perm_idx;
    perm_idx += batch;

    for (std::size_t b = 0; b < batch; ++b) {
      auto const& src = perms[(base_idx + b) & (kPermutations - 1)];
      auto&       dst = work[b];
      for (std::size_t i = 0; i < n; ++i) {
        dst[i] = proxy_item{build_proxy(src[i].first), src[i].first, src[i].second};
      }
      std::sort(dst.begin(), dst.end(), proxy_comparator);
      benchmark::DoNotOptimize(dst.data());
    }
    benchmark::ClobberMemory();
  }
  state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(batch * n));
}

// Amortized: sorts precomputed proxy items (setup copy excluded under batched PauseTiming)
template <entropy_kind Kind>
static void bm_proxy_precomputed_sort(benchmark::State& state) {
  auto const n     = static_cast<std::size_t>(state.range(0));
  auto const perms = make_proxy_permutations(get_storage(Kind), n);
  auto const batch = std::max<std::size_t>(1, 4096 / n);

  std::vector<std::vector<proxy_item>> work(batch);
  std::size_t                          perm_idx = 0;

  for (auto _ : state) {
    state.PauseTiming();
    for (std::size_t b = 0; b < batch; ++b) {
      work[b] = perms[(perm_idx + b) & (kPermutations - 1)];
    }
    perm_idx += batch;
    state.ResumeTiming();

    for (auto& w : work) {
      std::sort(w.begin(), w.end(), proxy_comparator);
      benchmark::DoNotOptimize(w.data());
    }
    benchmark::ClobberMemory();
  }
  state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(batch * n));
}

BENCHMARK_TEMPLATE(bm_baseline_sort, entropy_kind::high)
  ->Arg(32)
  ->Arg(256)
  ->Arg(4096)
  ->Arg(65536)
  ->Name("Baseline/HighEntropy");
BENCHMARK_TEMPLATE(bm_proxy_e2e_sort, entropy_kind::high)
  ->Arg(32)
  ->Arg(256)
  ->Arg(4096)
  ->Arg(65536)
  ->Name("ProxyE2E/HighEntropy");
BENCHMARK_TEMPLATE(bm_proxy_precomputed_sort, entropy_kind::high)
  ->Arg(32)
  ->Arg(256)
  ->Arg(4096)
  ->Arg(65536)
  ->Name("ProxyPrecomputed/HighEntropy");

BENCHMARK_TEMPLATE(bm_baseline_sort, entropy_kind::mixed)
  ->Arg(32)
  ->Arg(256)
  ->Arg(4096)
  ->Arg(65536)
  ->Name("Baseline/MixedEntropy");
BENCHMARK_TEMPLATE(bm_proxy_e2e_sort, entropy_kind::mixed)
  ->Arg(32)
  ->Arg(256)
  ->Arg(4096)
  ->Arg(65536)
  ->Name("ProxyE2E/MixedEntropy");
BENCHMARK_TEMPLATE(bm_proxy_precomputed_sort, entropy_kind::mixed)
  ->Arg(32)
  ->Arg(256)
  ->Arg(4096)
  ->Arg(65536)
  ->Name("ProxyPrecomputed/MixedEntropy");

BENCHMARK_TEMPLATE(bm_baseline_sort, entropy_kind::low)
  ->Arg(32)
  ->Arg(256)
  ->Arg(4096)
  ->Arg(65536)
  ->Name("Baseline/LowEntropy");
BENCHMARK_TEMPLATE(bm_proxy_e2e_sort, entropy_kind::low)
  ->Arg(32)
  ->Arg(256)
  ->Arg(4096)
  ->Arg(65536)
  ->Name("ProxyE2E/LowEntropy");
BENCHMARK_TEMPLATE(bm_proxy_precomputed_sort, entropy_kind::low)
  ->Arg(32)
  ->Arg(256)
  ->Arg(4096)
  ->Arg(65536)
  ->Name("ProxyPrecomputed/LowEntropy");
