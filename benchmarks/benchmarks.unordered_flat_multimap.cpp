#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <type_traits>
#include <utility>
#include <vector>

#include <benchmark/benchmark.h>

#include <boost/unordered/unordered_flat_map.hpp>

#include <vault/fam_vector/unordered-flat-multimap.hpp>

namespace {

  constexpr std::uint64_t kSeed        = 12345;
  constexpr std::size_t   kLookupBatch = 4096;
  constexpr std::uint64_t kMissBase    = 1'000'000'000ULL;

  struct Payload {
    std::uint64_t a;
    std::uint64_t b;
  };

  template <typename V>
  [[nodiscard]] auto value_of(V const& v) noexcept -> std::uint64_t {
    if constexpr (std::is_pointer_v<V>) {
      return v->a;
    } else {
      return static_cast<std::uint64_t>(v);
    }
  }

  // -----------------------------------------------------------------------------
  // Uniform adapter traits for vault::unordered_flat_multimap vs
  // boost::unordered_flat_map<K, std::vector<V>>
  // -----------------------------------------------------------------------------

  template <typename Map>
  struct MultimapTraits;

  template <typename K, typename V>
  struct MultimapTraits<vault::unordered_flat_multimap<K, V>> {
    using key_type    = K;
    using mapped_type = V;
    using map_type    = vault::unordered_flat_multimap<K, V>;

    static auto emplace_kv(map_type& m, K const& k, V const& v) -> void {
      (void)m.emplace(k, v);
    }

    [[nodiscard]] static auto lookup_sum(map_type const& m, K const& k) -> std::uint64_t {
      std::uint64_t sum = 0;
      for (auto const& v : m.mapped_values(k)) {
        sum += value_of(v);
      }
      return sum;
    }

    static auto erase_front_of_key(map_type& m, K const& k) -> void {
      if (auto it = m.find(k); it != m.end()) {
        (void)m.erase(it);
      }
    }

    static auto churn_1_to_2(map_type& m, K const& k, V const& v) -> void {
      auto it = m.emplace(k, v);
      (void)m.erase(it);
    }

    [[nodiscard]] static auto full_scan_sum(map_type const& m) -> std::uint64_t {
      std::uint64_t sum = 0;
      for (auto const& [k, vals] : m.buckets()) {
        (void)k;
        for (auto const& v : vals) {
          sum += value_of(v);
        }
      }
      return sum;
    }
  };

  template <typename K, typename V>
  struct MultimapTraits<boost::unordered_flat_map<K, std::vector<V>>> {
    using key_type    = K;
    using mapped_type = V;
    using map_type    = boost::unordered_flat_map<K, std::vector<V>>;

    static auto emplace_kv(map_type& m, K const& k, V const& v) -> void {
      m[k].push_back(v);
    }

    [[nodiscard]] static auto lookup_sum(map_type const& m, K const& k) -> std::uint64_t {
      std::uint64_t sum = 0;
      if (auto it = m.find(k); it != m.end()) {
        for (auto const& v : it->second) {
          sum += value_of(v);
        }
      }
      return sum;
    }

    static auto erase_front_of_key(map_type& m, K const& k) -> void {
      if (auto it = m.find(k); it != m.end() && !it->second.empty()) {
        (void)it->second.erase(it->second.begin());
      }
    }

    static auto churn_1_to_2(map_type& m, K const& k, V const& v) -> void {
      auto& vec = m[k];
      vec.push_back(v);
      vec.pop_back();
    }

    [[nodiscard]] static auto full_scan_sum(map_type const& m) -> std::uint64_t {
      std::uint64_t sum = 0;
      for (auto const& [k, vec] : m) {
        (void)k;
        for (auto const& v : vec) {
          sum += value_of(v);
        }
      }
      return sum;
    }
  };

  // -----------------------------------------------------------------------------
  // Data generation helpers (~90% unique keys, ~10% multiplicity 2..4)
  // -----------------------------------------------------------------------------

  template <typename Mapped>
  struct EntrySet {
    std::vector<Payload>                          payloads;
    std::vector<std::pair<std::uint64_t, Mapped>> entries;
    std::vector<std::uint64_t>                    present_keys;
  };

  template <typename Mapped>
  [[nodiscard]] auto make_mostly_singleton_entries(std::size_t target_count) -> EntrySet<Mapped> {
    EntrySet<Mapped> set;
    set.entries.reserve(target_count);
    set.present_keys.reserve(target_count);
    if constexpr (std::is_pointer_v<Mapped>) {
      set.payloads.resize(target_count);
    }

    std::mt19937_64                    rng(kSeed);
    std::uniform_int_distribution<int> pct(0, 9);
    std::uniform_int_distribution<int> mult_dist(2, 4);

    std::uint64_t key = 1;
    std::size_t   idx = 0;
    while (idx < target_count) {
      int const mult = (pct(rng) == 0) ? mult_dist(rng) : 1;
      set.present_keys.push_back(key);
      for (int m = 0; m < mult && idx < target_count; ++m, ++idx) {
        if constexpr (std::is_pointer_v<Mapped>) {
          set.payloads[idx] = Payload{idx, key};
          set.entries.emplace_back(key, &set.payloads[idx]);
        } else {
          set.entries.emplace_back(key, static_cast<Mapped>(idx));
        }
      }
      ++key;
    }

    std::shuffle(set.entries.begin(), set.entries.end(), rng);
    return set;
  }

  template <typename Mapped>
  [[nodiscard]] auto make_unique_entries(std::size_t count) -> std::vector<std::pair<std::uint64_t, Mapped>> {
    std::vector<std::pair<std::uint64_t, Mapped>> entries;
    entries.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
      entries.emplace_back(static_cast<std::uint64_t>(i + 1), static_cast<Mapped>(i));
    }
    std::mt19937_64 rng(kSeed);
    std::shuffle(entries.begin(), entries.end(), rng);
    return entries;
  }

  [[nodiscard]] auto
  make_lookup_keys(std::vector<std::uint64_t> const& present_keys, std::size_t batch_size, int miss_percent)
    -> std::vector<std::uint64_t> {
    std::vector<std::uint64_t>                 queries(batch_size);
    std::mt19937_64                            rng(kSeed + 7);
    std::uniform_int_distribution<int>         pct(0, 99);
    std::uniform_int_distribution<std::size_t> hit_dist(0, present_keys.size() - 1);

    for (std::size_t i = 0; i < batch_size; ++i) {
      if (pct(rng) < miss_percent) {
        queries[i] = kMissBase + i;
      } else {
        queries[i] = present_keys[hit_dist(rng)];
      }
    }
    return queries;
  }

  // -----------------------------------------------------------------------------
  // 1 & 2. Optimal: build with mostly singleton keys (LSB ptr / 4-byte inline)
  // -----------------------------------------------------------------------------

  template <typename Map>
  static void BM_Build_MostlySingletons(benchmark::State& state) {
    using traits = MultimapTraits<Map>;
    using mapped = typename traits::mapped_type;

    auto const n    = static_cast<std::size_t>(state.range(0));
    auto       data = make_mostly_singleton_entries<mapped>(n);

    std::optional<Map> m;
    for (auto _ : state) {
      auto& map = m.emplace();
      for (auto const& [k, v] : data.entries) {
        traits::emplace_kv(map, k, v);
      }
      benchmark::DoNotOptimize(map.size());
      benchmark::ClobberMemory();

      state.PauseTiming();
      m.reset();
      state.ResumeTiming();
    }

    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(n));
  }

  // -----------------------------------------------------------------------------
  // 3. Optimal: miss-heavy lookups (80% miss / 20% hit)
  // -----------------------------------------------------------------------------

  template <typename Map>
  static void BM_Lookup_MissHeavy(benchmark::State& state) {
    using traits = MultimapTraits<Map>;
    using mapped = typename traits::mapped_type;

    auto const n    = static_cast<std::size_t>(state.range(0));
    auto       data = make_mostly_singleton_entries<mapped>(n);
    Map        m;
    for (auto const& [k, v] : data.entries) {
      traits::emplace_kv(m, k, v);
    }
    auto const batch   = std::min<std::size_t>(n, 65536);
    auto const queries = make_lookup_keys(data.present_keys, batch, 80);

    for (auto _ : state) {
      auto const* q_ptr = queries.data();
      benchmark::DoNotOptimize(q_ptr);

      std::uint64_t sum = 0;
      for (std::size_t i = 0; i < batch; ++i) {
        sum += traits::lookup_sum(m, q_ptr[i]);
      }
      benchmark::DoNotOptimize(sum);
    }

    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(batch));
  }

  // -----------------------------------------------------------------------------
  // 4. Optimal: 100%-hit lookups reading mapped values
  // -----------------------------------------------------------------------------

  template <typename Map>
  static void BM_Lookup_HitValues(benchmark::State& state) {
    using traits = MultimapTraits<Map>;
    using mapped = typename traits::mapped_type;

    auto const n    = static_cast<std::size_t>(state.range(0));
    auto       data = make_mostly_singleton_entries<mapped>(n);
    Map        m;
    for (auto const& [k, v] : data.entries) {
      traits::emplace_kv(m, k, v);
    }
    auto const batch   = std::min<std::size_t>(n, 65536);
    auto const queries = make_lookup_keys(data.present_keys, batch, 0);

    for (auto _ : state) {
      auto const* q_ptr = queries.data();
      benchmark::DoNotOptimize(q_ptr);

      std::uint64_t sum = 0;
      for (std::size_t i = 0; i < batch; ++i) {
        sum += traits::lookup_sum(m, q_ptr[i]);
      }
      benchmark::DoNotOptimize(sum);
    }

    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(batch));
  }

  // -----------------------------------------------------------------------------
  // 5. Optimal: erasing from front of large buckets (O(1) swap-and-pop vs O(K))
  // -----------------------------------------------------------------------------

  template <typename Map>
  static void BM_Erase_LargeBuckets(benchmark::State& state) {
    using traits                        = MultimapTraits<Map>;
    constexpr std::size_t kNumKeys      = 128;
    constexpr std::size_t kValuesPerKey = 128;

    Map base;
    for (std::uint64_t k = 0; k < kNumKeys; ++k) {
      for (std::size_t j = 0; j < kValuesPerKey; ++j) {
        traits::emplace_kv(base, k, static_cast<std::int32_t>(j));
      }
    }

    std::optional<Map> m;
    for (auto _ : state) {
      state.PauseTiming();
      m.reset();
      auto& map = m.emplace(base);
      state.ResumeTiming();

      for (std::uint64_t k = 0; k < kNumKeys; ++k) {
        for (std::size_t j = 0; j < kValuesPerKey - 1; ++j) {
          traits::erase_front_of_key(map, k);
        }
      }
      benchmark::DoNotOptimize(map.size());
      benchmark::ClobberMemory();
    }

    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(kNumKeys * (kValuesPerKey - 1)));
  }

  // -----------------------------------------------------------------------------
  // 6. Pathological for unordered_flat_multimap: repeated 1 <-> 2 demote/promote
  // -----------------------------------------------------------------------------

  template <typename Map>
  static void BM_Churn_1To2_DemotePromote(benchmark::State& state) {
    using traits                = MultimapTraits<Map>;
    constexpr std::size_t kKeys = 1024;

    Map m;
    for (std::uint64_t k = 0; k < kKeys; ++k) {
      traits::emplace_kv(m, k, static_cast<std::int32_t>(k));
    }

    for (auto _ : state) {
      for (std::uint64_t k = 0; k < kKeys; ++k) {
        traits::churn_1_to_2(m, k, static_cast<std::int32_t>(k + 1));
      }
      benchmark::DoNotOptimize(m.size());
      benchmark::ClobberMemory();
    }

    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(kKeys));
  }

  // -----------------------------------------------------------------------------
  // 7. Pathological/non-inline: building 100%-unique 8-byte int64_t values
  // -----------------------------------------------------------------------------

  template <typename Map>
  static void BM_Build_Int64_UniqueKeys(benchmark::State& state) {
    using traits = MultimapTraits<Map>;

    auto const n       = static_cast<std::size_t>(state.range(0));
    auto const entries = make_unique_entries<std::int64_t>(n);

    std::optional<Map> m;
    for (auto _ : state) {
      auto& map = m.emplace();
      for (auto const& [k, v] : entries) {
        traits::emplace_kv(map, k, v);
      }
      benchmark::DoNotOptimize(map.size());
      benchmark::ClobberMemory();

      state.PauseTiming();
      m.reset();
      state.ResumeTiming();
    }

    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(n));
  }

  // -----------------------------------------------------------------------------
  // 8. Pathological: full scan of high-multiplicity buckets via proxy_iterator
  // -----------------------------------------------------------------------------

  template <typename Map>
  static void BM_FullScan_HighMultiplicity(benchmark::State& state) {
    using traits                        = MultimapTraits<Map>;
    constexpr std::size_t kNumKeys      = 256;
    constexpr std::size_t kValuesPerKey = 256;

    Map m;
    for (std::uint64_t k = 0; k < kNumKeys; ++k) {
      for (std::size_t j = 0; j < kValuesPerKey; ++j) {
        traits::emplace_kv(m, k, static_cast<std::int32_t>(j));
      }
    }

    for (auto _ : state) {
      auto const* m_ptr = &m;
      benchmark::DoNotOptimize(m_ptr);

      auto sum = traits::full_scan_sum(*m_ptr);
      benchmark::DoNotOptimize(sum);
    }

    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(kNumKeys * kValuesPerKey));
  }

  using FlatPtrMap  = vault::unordered_flat_multimap<std::uint64_t, Payload*>;
  using BoostPtrMap = boost::unordered_flat_map<std::uint64_t, std::vector<Payload*>>;
  using FlatI32Map  = vault::unordered_flat_multimap<std::uint64_t, std::int32_t>;
  using BoostI32Map = boost::unordered_flat_map<std::uint64_t, std::vector<std::int32_t>>;
  using FlatI64Map  = vault::unordered_flat_multimap<std::uint64_t, std::int64_t>;
  using BoostI64Map = boost::unordered_flat_map<std::uint64_t, std::vector<std::int64_t>>;

} // namespace

BENCHMARK_TEMPLATE(BM_Build_MostlySingletons, FlatPtrMap)
  ->RangeMultiplier(4)
  ->Range(4096, 262144)
  ->Name("BM_Build_PointerSingletons/FlatMultimap");
BENCHMARK_TEMPLATE(BM_Build_MostlySingletons, BoostPtrMap)
  ->RangeMultiplier(4)
  ->Range(4096, 262144)
  ->Name("BM_Build_PointerSingletons/BoostMapVector");

BENCHMARK_TEMPLATE(BM_Build_MostlySingletons, FlatI32Map)
  ->RangeMultiplier(4)
  ->Range(4096, 262144)
  ->Name("BM_Build_Int32Singletons/FlatMultimap");
BENCHMARK_TEMPLATE(BM_Build_MostlySingletons, BoostI32Map)
  ->RangeMultiplier(4)
  ->Range(4096, 262144)
  ->Name("BM_Build_Int32Singletons/BoostMapVector");

BENCHMARK_TEMPLATE(BM_Lookup_MissHeavy, FlatPtrMap)
  ->RangeMultiplier(4)
  ->Range(4096, 262144)
  ->Name("BM_Lookup_MissHeavy/Ptr/FlatMultimap");
BENCHMARK_TEMPLATE(BM_Lookup_MissHeavy, BoostPtrMap)
  ->RangeMultiplier(4)
  ->Range(4096, 262144)
  ->Name("BM_Lookup_MissHeavy/Ptr/BoostMapVector");
BENCHMARK_TEMPLATE(BM_Lookup_MissHeavy, FlatI32Map)
  ->RangeMultiplier(4)
  ->Range(4096, 262144)
  ->Name("BM_Lookup_MissHeavy/Int32/FlatMultimap");
BENCHMARK_TEMPLATE(BM_Lookup_MissHeavy, BoostI32Map)
  ->RangeMultiplier(4)
  ->Range(4096, 262144)
  ->Name("BM_Lookup_MissHeavy/Int32/BoostMapVector");

BENCHMARK_TEMPLATE(BM_Lookup_HitValues, FlatPtrMap)
  ->RangeMultiplier(4)
  ->Range(4096, 262144)
  ->Name("BM_Lookup_HitValues/Ptr/FlatMultimap");
BENCHMARK_TEMPLATE(BM_Lookup_HitValues, BoostPtrMap)
  ->RangeMultiplier(4)
  ->Range(4096, 262144)
  ->Name("BM_Lookup_HitValues/Ptr/BoostMapVector");
BENCHMARK_TEMPLATE(BM_Lookup_HitValues, FlatI32Map)
  ->RangeMultiplier(4)
  ->Range(4096, 262144)
  ->Name("BM_Lookup_HitValues/Int32/FlatMultimap");
BENCHMARK_TEMPLATE(BM_Lookup_HitValues, BoostI32Map)
  ->RangeMultiplier(4)
  ->Range(4096, 262144)
  ->Name("BM_Lookup_HitValues/Int32/BoostMapVector");

BENCHMARK_TEMPLATE(BM_Erase_LargeBuckets, FlatI32Map)->Name("BM_Erase_LargeBuckets/FlatMultimap");
BENCHMARK_TEMPLATE(BM_Erase_LargeBuckets, BoostI32Map)->Name("BM_Erase_LargeBuckets/BoostMapVector");

BENCHMARK_TEMPLATE(BM_Churn_1To2_DemotePromote, FlatI32Map)->Name("BM_Churn_1To2_DemotePromote/FlatMultimap");
BENCHMARK_TEMPLATE(BM_Churn_1To2_DemotePromote, BoostI32Map)->Name("BM_Churn_1To2_DemotePromote/BoostMapVector");

BENCHMARK_TEMPLATE(BM_Build_Int64_UniqueKeys, FlatI64Map)
  ->RangeMultiplier(4)
  ->Range(4096, 131072)
  ->Name("BM_Build_Int64_UniqueKeys/FlatMultimap");
BENCHMARK_TEMPLATE(BM_Build_Int64_UniqueKeys, BoostI64Map)
  ->RangeMultiplier(4)
  ->Range(4096, 131072)
  ->Name("BM_Build_Int64_UniqueKeys/BoostMapVector");

BENCHMARK_TEMPLATE(BM_FullScan_HighMultiplicity, FlatI32Map)->Name("BM_FullScan_HighMultiplicity/FlatMultimap");
BENCHMARK_TEMPLATE(BM_FullScan_HighMultiplicity, BoostI32Map)->Name("BM_FullScan_HighMultiplicity/BoostMapVector");

BENCHMARK_MAIN();
