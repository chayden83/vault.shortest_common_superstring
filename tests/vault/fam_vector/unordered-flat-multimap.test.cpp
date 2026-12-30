#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <new>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include <vault/fam_vector/unordered-flat-multimap.hpp>

struct valid_mapped_target {
  int id;
};

struct alignas(1) invalid_mapped_target {
  char data;
};
struct incomplete_mapped_target;

static_assert(vault::detail::tagged_pointer_eligible<valid_mapped_target*>);
static_assert(!vault::detail::tagged_pointer_eligible<invalid_mapped_target*>);
static_assert(!vault::detail::tagged_pointer_eligible<incomplete_mapped_target*>);
static_assert(!vault::detail::tagged_pointer_eligible<int>);
static_assert(!vault::detail::tagged_pointer_eligible<std::uintptr_t>);
static_assert(!vault::detail::tagged_pointer_eligible<void*>);
static_assert(!vault::detail::tagged_pointer_eligible<void (*)()>);

namespace {

  struct test_map_alloc_base {
    static inline int         throw_after = -1; // -1 = disabled, 0 = throw next allocate
    static inline std::size_t alloc_count = 0;

    static auto reset(int limit = -1) noexcept -> void {
      throw_after = limit;
      alloc_count = 0;
    }
  };

  template <typename T, bool Pocca = true, bool Pocma = true, bool Pocs = true, bool AlwaysEqual = false>
  struct test_map_allocator : test_map_alloc_base {
    using value_type                             = T;
    using propagate_on_container_copy_assignment = std::bool_constant<Pocca>;
    using propagate_on_container_move_assignment = std::bool_constant<Pocma>;
    using propagate_on_container_swap            = std::bool_constant<Pocs>;
    using is_always_equal                        = std::bool_constant<AlwaysEqual>;

    template <typename U>
    struct rebind {
      using other = test_map_allocator<U, Pocca, Pocma, Pocs, AlwaysEqual>;
    };

    int id;

    explicit test_map_allocator(int i = 0) noexcept
      : id{i} {}

    template <typename U>
    test_map_allocator(test_map_allocator<U, Pocca, Pocma, Pocs, AlwaysEqual> const& o) noexcept
      : id{o.id} {}

    [[nodiscard]] auto allocate(std::size_t n) -> T* {
      if (throw_after == 0) {
        throw std::bad_alloc{};
      }
      if (throw_after > 0) {
        --throw_after;
      }
      ++alloc_count;
      return static_cast<T*>(::operator new(n * sizeof(T)));
    }

    auto deallocate(T* p, std::size_t) noexcept -> void {
      ::operator delete(p);
    }

    auto operator==(test_map_allocator const& rhs) const noexcept -> bool {
      if constexpr (AlwaysEqual) {
        return true;
      } else {
        return id == rhs.id;
      }
    }

    auto operator!=(test_map_allocator const& rhs) const noexcept -> bool {
      return !(*this == rhs);
    }
  };

  struct stateful_hash {
    std::size_t seed;

    explicit stateful_hash(std::size_t s = 0)
      : seed{s} {}

    auto operator()(int const& v) const -> std::size_t {
      return boost::hash<int>{}(v) ^ seed;
    }
  };

  struct stateful_eq {
    int offset;

    explicit stateful_eq(int o = 0)
      : offset{o} {}

    auto operator()(int const& a, int const& b) const -> bool {
      return (a + offset) == (b + offset);
    }
  };

  struct string_hash {
    using is_transparent = void;

    auto operator()(std::string_view sv) const -> std::size_t {
      return boost::hash<std::string_view>{}(sv);
    }
  };

  struct string_eq {
    using is_transparent = void;

    auto operator()(std::string_view a, std::string_view b) const -> bool {
      return a == b;
    }
  };

  struct non_ordered_value {
    int  id;
    auto operator==(non_ordered_value const&) const noexcept -> bool = default;
  };

  struct throwing_move_value {
    static inline bool should_throw = false;
    int                id;

    explicit throwing_move_value(int i = 0) noexcept
      : id{i} {}

    throwing_move_value(throwing_move_value const& o) noexcept
      : id{o.id} {}

    throwing_move_value(throwing_move_value&& o) noexcept
      : id{o.id} {}

    auto operator=(throwing_move_value const& o) noexcept -> throwing_move_value& {
      id = o.id;
      return *this;
    }

    auto operator=(throwing_move_value&& o) -> throwing_move_value& {
      if (should_throw) {
        throw std::runtime_error("move assign throw");
      }
      id = o.id;
      return *this;
    }

    ~throwing_move_value() {} // non-trivially destructible => non-LSB block
  };

  template <typename T>
  struct input_pair_iterator {
    using iterator_category = std::input_iterator_tag;
    using value_type        = T;
    using difference_type   = std::ptrdiff_t;
    using pointer           = T const*;
    using reference         = T const&;

    T const* ptr{};

    auto operator*() const -> reference {
      return *ptr;
    }

    auto operator++() -> input_pair_iterator& {
      ++ptr;
      return *this;
    }

    auto operator++(int) -> input_pair_iterator {
      auto tmp = *this;
      ++ptr;
      return tmp;
    }

    auto operator==(input_pair_iterator const& rhs) const -> bool = default;
  };

  template <typename M>
  concept can_call_mapped_values = requires(M&& m) { std::forward<M>(m).mapped_values(1); };

  template <typename M>
  concept can_call_buckets = requires(M&& m) { std::forward<M>(m).buckets(); };

} // namespace

using test_key_t    = int;
using test_mapped_t = valid_mapped_target*;
using map_type      = vault::unordered_flat_multimap<test_key_t, test_mapped_t>;
using str_map_type  = vault::unordered_flat_multimap<int, std::string>;

static valid_mapped_target targets[100];

static auto get_mock_ptr(int index) -> test_mapped_t {
  targets[index].id = index;
  return &targets[index];
}

namespace {

  struct explicit_entry {
    int           k;
    test_mapped_t v;

    explicit operator std::pair<int, test_mapped_t>() const {
      return {k, v};
    }

    explicit operator map_type::value_type() const {
      return {k, v};
    }
  };

} // namespace

// ============================================================================
// 1. Construction, Observers, and Hash Policy
// ============================================================================

TEST_CASE("unordered_flat_multimap construction, observers, and hash policy", "[multimap][init]") {
  static_assert(std::is_same_v<map_type::key_type, test_key_t>);
  static_assert(std::is_same_v<map_type::mapped_type, test_mapped_t>);
  static_assert(std::is_same_v<map_type::value_type, std::pair<test_key_t const, test_mapped_t>>);
  static_assert(std::is_same_v<map_type::size_type, std::size_t>);
  static_assert(std::is_same_v<map_type::difference_type, std::ptrdiff_t>);
  static_assert(std::is_copy_constructible_v<map_type>);
  static_assert(std::is_move_constructible_v<map_type>);
  static_assert(std::is_copy_assignable_v<map_type>);
  static_assert(std::is_move_assignable_v<map_type>);
  static_assert(std::is_swappable_v<map_type>);

  using alloc_t     = test_map_allocator<std::pair<int const, test_mapped_t>>;
  using alloc_map_t = vault::unordered_flat_multimap<int, test_mapped_t, stateful_hash, stateful_eq, alloc_t>;
  static_assert(std::uses_allocator_v<alloc_map_t, alloc_t>);

  auto const                              p1 = get_mock_ptr(1);
  auto const                              p2 = get_mock_ptr(2);
  auto const                              p3 = get_mock_ptr(3);
  std::vector<map_type::value_type> const src{{1, p1}, {2, p2}, {2, p3}};

  auto def = std::make_obj_using_allocator<alloc_map_t>(alloc_t{84});
  REQUIRE(def.empty());
  REQUIRE(def.size() == 0);
  REQUIRE(def.get_allocator().id == 84);
  REQUIRE(def.begin() == def.end());
  REQUIRE(def.cbegin() == def.cend());
  REQUIRE(def.max_size() > 0);
  REQUIRE(def.load_factor() == 0.0f);
  def.max_load_factor(0.75f);
  REQUIRE(def.max_load_factor() > 0.0f);
  def.rehash(64);
  def.reserve(32);
  REQUIRE(def.bucket_count() >= 32);

  vault::unordered_flat_multimap<int, test_mapped_t, boost::hash<int>, std::equal_to<int>, alloc_t> m_ba(
    32, alloc_t{7}
  );
  REQUIRE(m_ba.get_allocator().id == 7);
  vault::unordered_flat_multimap<int, test_mapped_t, stateful_hash, std::equal_to<int>, alloc_t> m_bha(
    32, stateful_hash{5}, alloc_t{8}
  );
  REQUIRE(m_bha.hash_function().seed == 5);
  REQUIRE(m_bha.get_allocator().id == 8);
  vault::unordered_flat_multimap<int, test_mapped_t, stateful_hash, stateful_eq> m_he(
    stateful_hash{42}, stateful_eq{10}
  );
  REQUIRE(m_he.hash_function().seed == 42);
  REQUIRE(m_he.key_eq().offset == 10);
  vault::unordered_flat_multimap<int, test_mapped_t, stateful_hash, stateful_eq> m_bhe(
    100, stateful_hash{9}, stateful_eq{3}
  );
  REQUIRE(m_bhe.hash_function().seed == 9);
  REQUIRE(m_bhe.key_eq().offset == 3);

  map_type                                        from_ra_auto(src.begin(), src.end());
  map_type                                        from_ra_explicit(src.begin(), src.end(), 16);
  input_pair_iterator<map_type::value_type> const ib{src.data()}, ie{src.data() + src.size()};
  map_type                                        from_input(ib, ie);
  map_type                                        from_ilist{{1, p1}, {2, p2}, {2, p3}};
  map_type                                        from_sized(std::from_range, src);
  map_type                                        from_sized_explicit(std::from_range, src, 16);
  map_type                                        from_unsized(std::from_range, std::ranges::subrange(ib, ie));

  REQUIRE(from_ra_auto == from_ra_explicit);
  REQUIRE(from_ra_auto == from_input);
  REQUIRE(from_ra_auto == from_ilist);
  REQUIRE(from_ra_auto == from_sized);
  REQUIRE(from_ra_auto == from_sized_explicit);
  REQUIRE(from_ra_auto == from_unsized);
  REQUIRE(from_ra_auto.bucket_count() > 0);
}

// ============================================================================
// 2. Rule of Five, Allocator Propagation, and Swap
// ============================================================================

TEST_CASE("unordered_flat_multimap rule of five and allocator propagation", "[multimap][rule_of_five]") {
  auto const p1 = get_mock_ptr(1);
  auto const p2 = get_mock_ptr(2);
  auto const p3 = get_mock_ptr(3);

  using stateful_map_t = vault::unordered_flat_multimap<int, test_mapped_t, stateful_hash, stateful_eq>;
  stateful_map_t orig(stateful_hash{42}, stateful_eq{10});
  orig.max_load_factor(0.5f);
  orig.emplace(1, p1);
  orig.emplace(2, p2);
  orig.emplace(2, p3);

  stateful_map_t copied(orig);
  stateful_map_t alloc_copied(orig, orig.get_allocator());
  stateful_map_t assigned;
  assigned = orig;
  assigned = assigned; // self-copy
  for (auto const* m : {&copied, &alloc_copied, &assigned}) {
    REQUIRE(m->hash_function().seed == 42);
    REQUIRE(m->key_eq().offset == 10);
    REQUIRE(m->max_load_factor() == orig.max_load_factor());
    REQUIRE(m->find(1)->second == p1);
    REQUIRE(m->count(2) == 2);
  }

  stateful_map_t moved(std::move(copied));
  moved = std::move(moved); // self-move
  REQUIRE(moved.size() == 3);
  REQUIRE(copied.empty());

  // POCCA=true, POCMA=false unequal & equal copy assignment
  using pocca_alloc_t = test_map_allocator<std::pair<int const, test_mapped_t>, true, false, false, false>;
  using pocca_map_t =
    vault::unordered_flat_multimap<int, test_mapped_t, boost::hash<int>, std::equal_to<int>, pocca_alloc_t>;
  pocca_map_t pdst(pocca_alloc_t{1});
  pocca_map_t psrc(pocca_alloc_t{2});
  pdst.emplace(1, p1);
  psrc.emplace(2, p2);
  psrc.emplace(2, p3);
  pdst = psrc;
  REQUIRE(pdst.get_allocator().id == 2);
  REQUIRE(pdst.size() == 2);
  REQUIRE(pdst.count(2) == 2);
  pdst = psrc; // equal allocator move path
  REQUIRE(pdst.size() == 2);

  // POCCA=false, POCMA=false unequal & equal moves (LSB-eligible)
  using strict_alloc_t = test_map_allocator<std::pair<int const, test_mapped_t>, false, false, false, false>;
  using strict_map_t =
    vault::unordered_flat_multimap<int, test_mapped_t, boost::hash<int>, std::equal_to<int>, strict_alloc_t>;
  strict_map_t ssrc(strict_alloc_t{1});
  ssrc.emplace(1, p1);
  ssrc.emplace(2, p2);
  ssrc.emplace(2, p3);
  strict_map_t smove_eq(std::move(ssrc), strict_alloc_t{1});
  REQUIRE(smove_eq.size() == 3);
  strict_map_t smove_un(std::move(smove_eq), strict_alloc_t{2});
  REQUIRE(smove_un.get_allocator().id == 2);
  REQUIRE(smove_un.size() == 3);
  REQUIRE(smove_eq.empty());

  strict_map_t sdst(strict_alloc_t{3});
  sdst = std::move(smove_un); // unequal POCMA=false
  REQUIRE(sdst.get_allocator().id == 3);
  REQUIRE(sdst.size() == 3);
  REQUIRE(smove_un.empty());
  sdst = ssrc; // POCCA=false
  REQUIRE(sdst.empty());
  strict_map_t sdst2(strict_alloc_t{3});
  sdst2 = std::move(sdst); // equal POCMA=false
  REQUIRE(sdst2.get_allocator().id == 3);

  // POCMA=true move assignment
  using pocma_alloc_t = test_map_allocator<std::pair<int const, test_mapped_t>, true, true, true, false>;
  using pocma_map_t =
    vault::unordered_flat_multimap<int, test_mapped_t, boost::hash<int>, std::equal_to<int>, pocma_alloc_t>;
  pocma_map_t m1(pocma_alloc_t{1});
  pocma_map_t m2(pocma_alloc_t{2});
  m2.emplace(1, p1);
  m1 = std::move(m2);
  REQUIRE(m1.get_allocator().id == 2);
  REQUIRE(m1.size() == 1);

  // Unequal allocator deep move for non-LSB mapped type (std::string)
  using str_alloc_t = test_map_allocator<std::pair<int const, std::string>, false, false, false, false>;
  using str_alloc_map_t =
    vault::unordered_flat_multimap<int, std::string, boost::hash<int>, std::equal_to<int>, str_alloc_t>;
  str_alloc_map_t str_src(str_alloc_t{1});
  str_src.emplace(1, "alpha_long_string_to_avoid_sso");
  str_src.emplace(1, "beta_long_string_to_avoid_sso");
  str_alloc_map_t str_dst(std::move(str_src), str_alloc_t{2});
  REQUIRE(str_dst.count(1) == 2);
  REQUIRE(str_src.empty());

  // operator=(initializer_list), member swap, ADL swap
  map_type sw1{{1, p1}};
  map_type sw2{{2, p2}, {2, p3}};
  sw1.swap(sw2);
  REQUIRE(sw1.size() == 2);
  REQUIRE(sw2.size() == 1);
  vault::swap(sw1, sw2);
  REQUIRE(sw1.size() == 1);
  REQUIRE(sw2.size() == 2);
  sw1 = {{10, p1}, {10, p2}};
  REQUIRE(sw1.size() == 2);
  REQUIRE(sw1.count(10) == 2);
}

// ============================================================================
// 3. Insertion, Emplacement, Lookup, and mapped_values
// ============================================================================

TEST_CASE("unordered_flat_multimap insertion, emplacement, and lookup", "[multimap][insert][lookup]") {
  auto const p1 = get_mock_ptr(1);
  auto const p2 = get_mock_ptr(2);
  auto const p3 = get_mock_ptr(3);
  auto const p4 = get_mock_ptr(4);

  SECTION("All insert/emplace overloads, in-place append, growth, and lookups") {
    map_type map;
    REQUIRE(map.count(42) == 0);
    REQUIRE_FALSE(map.contains(42));
    REQUIRE(map.find(42) == map.end());
    REQUIRE(std::as_const(map).find(42) == map.cend());
    REQUIRE(map.equal_range(42).first == map.end());
    REQUIRE(std::as_const(map).equal_range(42).first == map.cend());
    REQUIRE(map.mapped_values(42).empty());
    REQUIRE(std::as_const(map).mapped_values(42).empty());

    map_type::value_type const lval{1, p1};
    map.insert(lval);
    map.insert(map_type::value_type{2, p2});
    map.emplace(3, p3);
    map.emplace_hint(map.cbegin(), 4, p4);
    REQUIRE(map.size() == 4);

    // Non-pair explicit_entry hits emplace fallback in insert(InputIt, InputIt) & insert_range
    std::vector<explicit_entry> const exp{{5, p1}, {6, p2}};
    map.insert(exp.begin(), exp.end());
    map.insert_range(exp);
    REQUIRE(map.count(5) == 2);
    REQUIRE(map.count(6) == 2);

    // Bulk insert on empty map (RA, non-RA, ilist, sized, unsized)
    std::vector<map_type::value_type> const         batch{{10, p1}, {11, p2}};
    input_pair_iterator<map_type::value_type> const ib{batch.data()}, ie{batch.data() + batch.size()};
    map_type                                        m_ra, m_in, m_il, m_sz, m_un;
    m_ra.insert(batch.begin(), batch.end());
    m_in.insert(ib, ie);
    m_il.insert({{10, p1}, {11, p2}});
    m_sz.insert_range(batch);
    m_un.insert_range(std::ranges::subrange(ib, ie));
    REQUIRE(m_ra == m_in);
    REQUIRE(m_ra == m_il);
    REQUIRE(m_ra == m_sz);
    REQUIRE(m_ra == m_un);

    // Inline -> block -> in-place append -> growth fallback (12 elements)
    for (int i = 0; i < 12; ++i) {
      auto it = map.emplace(77, get_mock_ptr(i));
      REQUIRE(it->first == 77);
      REQUIRE(it->second == get_mock_ptr(i));
    }
    REQUIRE(map.count(77) == 12);
    auto inline_range = map.equal_range(1);
    REQUIRE(std::distance(inline_range.first, inline_range.second) == 1);
    auto const_range = std::as_const(map).equal_range(77);
    REQUIRE(std::distance(const_range.first, const_range.second) == 12);
    REQUIRE(std::as_const(map).find(1)->second == p1);

    // Mutate inline entry via mapped_values & verify rvalue rejection
    static_assert(can_call_mapped_values<map_type&>);
    static_assert(can_call_mapped_values<map_type const&>);
    static_assert(!can_call_mapped_values<map_type>);
    static_assert(!can_call_mapped_values<map_type&&>);
    static_assert(!can_call_mapped_values<map_type const>);
    static_assert(!can_call_mapped_values<map_type const&&>);

    auto mut_span = map.mapped_values(1);
    REQUIRE(mut_span.size() == 1);
    mut_span[0] = p2;
    REQUIRE(map.find(1)->second == p2);
    REQUIRE(std::as_const(map).mapped_values(77).size() == 12);

    // Verify buckets() view: ref-qualification, range concepts, empty, inline, block-backed, mutation, and const
    static_assert(can_call_buckets<map_type&>);
    static_assert(can_call_buckets<map_type const&>);
    static_assert(!can_call_buckets<map_type>);
    static_assert(!can_call_buckets<map_type&&>);
    static_assert(!can_call_buckets<map_type const>);
    static_assert(!can_call_buckets<map_type const&&>);

    using mut_view_t       = decltype(std::declval<map_type&>().buckets());
    using const_view_t     = decltype(std::declval<map_type const&>().buckets());
    using expected_mut_ref = std::pair<test_key_t const&, std::span<test_mapped_t>>;
    using expected_cref    = std::pair<test_key_t const&, std::span<test_mapped_t const>>;
    static_assert(std::ranges::forward_range<mut_view_t>);
    static_assert(std::ranges::sized_range<mut_view_t>);
    static_assert(std::ranges::view<mut_view_t>);
    static_assert(std::ranges::forward_range<const_view_t>);
    static_assert(std::ranges::sized_range<const_view_t>);
    static_assert(std::ranges::view<const_view_t>);
    static_assert(std::is_same_v<std::ranges::range_reference_t<mut_view_t>, expected_mut_ref>);
    static_assert(std::is_same_v<std::ranges::range_reference_t<const_view_t>, expected_cref>);

    {
      auto empty_map = map_type{};
      REQUIRE(empty_map.buckets().empty());
      REQUIRE(empty_map.buckets().size() == 0);
      REQUIRE(std::as_const(empty_map).buckets().empty());
      REQUIRE(std::as_const(empty_map).buckets().size() == 0);
    }

    {
      auto bm = map_type{};
      bm.emplace(1, get_mock_ptr(10));
      bm.emplace(2, get_mock_ptr(20));
      bm.emplace(2, get_mock_ptr(21));

      auto const& cbm = bm;
      REQUIRE(cbm.buckets().size() == 2);

      auto total_elements = std::size_t{0};
      for (auto const& [k, vals] : cbm.buckets()) {
        total_elements += vals.size();
        if (k == 1) {
          REQUIRE(vals.size() == 1);
          REQUIRE(vals[0] == get_mock_ptr(10));
        } else {
          REQUIRE(k == 2);
          REQUIRE(vals.size() == 2);
          REQUIRE(vals[0] == get_mock_ptr(20));
          REQUIRE(vals[1] == get_mock_ptr(21));
        }
      }
      REQUIRE(total_elements == bm.size());

      for (auto const& [k, vals] : bm.buckets()) {
        if (k == 1) {
          vals[0] = get_mock_ptr(11);
        } else if (k == 2) {
          vals[1] = get_mock_ptr(22);
        }
      }
      REQUIRE(bm.mapped_values(1)[0] == get_mock_ptr(11));
      REQUIRE(bm.mapped_values(2)[0] == get_mock_ptr(20));
      REQUIRE(bm.mapped_values(2)[1] == get_mock_ptr(22));
    }

    {
      auto im = vault::unordered_flat_multimap<std::uint64_t, std::int32_t>{};
      im.emplace(1, 100);
      for (auto j = std::int32_t{0}; j < 32; ++j) {
        im.emplace(2, j);
      }

      REQUIRE(im.buckets().size() == 2);
      auto sum = std::int64_t{0};
      for (auto const& [k, vals] : std::as_const(im).buckets()) {
        (void)k;
        for (auto const v : vals) {
          sum += v;
        }
      }
      REQUIRE(sum == 100 + (31 * 32) / 2);

      for (auto const& [k, vals] : im.buckets()) {
        if (k == 1) {
          vals[0] = 200;
        }
      }
      REQUIRE(im.mapped_values(1)[0] == 200);
    }

    {
      auto sm = str_map_type{};
      sm.emplace(10, "alpha");
      sm.emplace(20, "beta");
      sm.emplace(20, "gamma");

      REQUIRE(sm.buckets().size() == 2);
      auto seen_count = std::size_t{0};
      for (auto const& [k, vals] : std::as_const(sm).buckets()) {
        seen_count += vals.size();
        if (k == 10) {
          REQUIRE(vals.size() == 1);
          REQUIRE(vals[0] == "alpha");
        } else {
          REQUIRE(k == 20);
          REQUIRE(vals.size() == 2);
          REQUIRE(vals[0] == "beta");
          REQUIRE(vals[1] == "gamma");
        }
      }
      REQUIRE(seen_count == sm.size());
    }
  }

  SECTION("Variadic emplace (0-arg & piecewise_construct) for non-LSB mapped type") {
    str_map_type sm;
    sm.emplace(); // 0-arg default pair
    sm.emplace(std::piecewise_construct, std::forward_as_tuple(2), std::forward_as_tuple(5, 'x'));
    sm.emplace(2, "alpha_long_string_to_avoid_sso");
    sm.emplace(2, "beta_long_string_to_avoid_sso");
    REQUIRE(sm.count(0) == 1);
    REQUIRE(sm.count(2) == 3);
    REQUIRE(sm.mapped_values(2)[0] == "xxxxx");
  }

  SECTION("Multiple-inheritance pointer adjustment and move-only keys") {
    struct Base1 {
      int a;
    };

    struct Base2 {
      int b;
    };

    struct Derived : Base1, Base2 {};

    Derived                                     d1{}, d2{};
    vault::unordered_flat_multimap<int, Base2*> mi;
    mi.insert(std::pair<int, Derived*>{1, &d1});
    REQUIRE(mi.find(1)->second == static_cast<Base2*>(&d1));
    mi.insert(std::pair<int, Derived*>{1, &d2});
    REQUIRE(mi.mapped_values(1)[1] == static_cast<Base2*>(&d2));

    vault::unordered_flat_multimap<
      std::unique_ptr<int>,
      test_mapped_t,
      boost::hash<std::unique_ptr<int>>,
      std::equal_to<std::unique_ptr<int>>>
         mo;
    auto k1 = std::make_unique<int>(1);
    mo.emplace(std::move(k1), p1);
    auto k2 = std::make_unique<int>(2);
    mo.insert(std::pair<std::unique_ptr<int>, test_mapped_t>{std::move(k2), p2});
    REQUIRE(mo.size() == 2);
    REQUIRE(k1 == nullptr);
  }

  SECTION("Heterogeneous std::string_view lookup and erase") {
    vault::unordered_flat_multimap<std::string, test_mapped_t, string_hash, string_eq> hm;
    hm.emplace("key", p1);
    hm.emplace("key", p2);
    std::string_view const q = "key";
    REQUIRE(hm.contains(q));
    REQUIRE(hm.count(q) == 2);
    REQUIRE(std::distance(hm.equal_range(q).first, hm.equal_range(q).second) == 2);
    REQUIRE(hm.erase(q) == 2);
    REQUIRE(hm.empty());
  }
}

// ============================================================================
// 4. proxy_iterator Mechanics (LSB and Non-LSB)
// ============================================================================

TEST_CASE("unordered_flat_multimap proxy_iterator mechanics", "[multimap][iterators]") {
  using iter_t = map_type::iterator;
  static_assert(std::forward_iterator<iter_t>);
  static_assert(std::forward_iterator<map_type::const_iterator>);
  static_assert(!std::contiguous_iterator<iter_t>);
  static_assert(std::is_same_v<iter_t::iterator_category, std::input_iterator_tag>);
  static_assert(std::is_same_v<iter_t::iterator_concept, std::forward_iterator_tag>);
  static_assert(std::is_same_v<iter_t::value_type, map_type::value_type>);
  static_assert(std::is_same_v<iter_t::difference_type, std::ptrdiff_t>);
  static_assert(std::is_same_v<iter_t::reference, map_type::reference>);

  auto const p1 = get_mock_ptr(1);
  auto const p2 = get_mock_ptr(2);
  auto const p3 = get_mock_ptr(3);

  map_type::iterator       def_it;
  map_type::const_iterator def_cit(def_it);
  REQUIRE(def_it == def_cit);

  map_type map{{10, p1}, {20, p2}, {20, p3}};
  auto     it  = map.find(20);
  auto     old = it++;
  REQUIRE(old->second == p2);
  REQUIRE((*it).second == p3);
  REQUIRE(it != old);
  REQUIRE(old == map_type::const_iterator{old});
  REQUIRE(map_type::const_iterator{old} != it);

  int sum = 0;
  for (auto const& [k, v] : map) {
    sum += k + v->id;
  }
  REQUIRE(sum == (10 + 1 + 20 + 2 + 20 + 3));

  str_map_type sm;
  sm.emplace(1, "alpha_long_string_to_avoid_sso");
  sm.emplace(2, "beta_long_string_to_avoid_sso");
  sm.emplace(2, "gamma_long_string_to_avoid_sso");
  std::size_t seen = 0;
  for (auto const& [k, s] : sm) {
    (void)k;
    (void)s;
    ++seen;
  }
  for (auto const& [k, s] : std::as_const(sm)) {
    (void)k;
    (void)s;
  }
  REQUIRE(seen == 3);
}

// ============================================================================
// 5. Erasure and erase_if
// ============================================================================

TEST_CASE("unordered_flat_multimap erasure and erase_if", "[multimap][erase]") {
  auto const p1 = get_mock_ptr(1);
  auto const p2 = get_mock_ptr(2);
  auto const p3 = get_mock_ptr(3);
  auto const p4 = get_mock_ptr(4);
  auto const p5 = get_mock_ptr(5);
  auto const p6 = get_mock_ptr(6);
  auto const p7 = get_mock_ptr(7);
  auto const p8 = get_mock_ptr(8);
  auto const p9 = get_mock_ptr(9);

  SECTION("erase(iterator), erase(const_iterator), swap-and-pop, and inline demotion") {
    map_type map;
    REQUIRE(map.erase(map.end()) == map.end());
    REQUIRE(map.erase(map.cend()) == map.end());
    REQUIRE(map.erase(99) == 0);

    map.emplace(1, p1);
    REQUIRE(map.erase(map.find(1)) == map.end());
    map.emplace(1, p1);
    REQUIRE(map.erase(map.cbegin()) == map.end());

    // 4-element bucket: erase index 1 (swap-and-pop moves p4 into index 1)
    map.emplace(10, p1);
    map.emplace(10, p2);
    map.emplace(10, p3);
    map.emplace(10, p4);
    auto it = map.find(10);
    ++it;
    REQUIRE(map.erase(it)->second == p4);
    REQUIRE(map.count(10) == 3);

    // Erase via const_iterator down to 2 -> 1 (demotion at vec_idx 0)
    auto after_cit = map.erase(map_type::const_iterator{map.find(10)});
    REQUIRE(map.count(10) == 2);
    auto after_demote0 = map.erase(after_cit);
    REQUIRE(map.count(10) == 1);
    REQUIRE(after_demote0->first == 10);
    REQUIRE(map.erase(map_type::const_iterator{after_demote0}) == map.end());

    // 2 -> 1 demotion at vec_idx == 1 returns std::next(map_it)
    map.emplace(20, p1);
    map.emplace(20, p2);
    auto last_it = map.find(20);
    ++last_it;
    auto after_demote1 = map.erase(last_it);
    REQUIRE(after_demote1 == map.end());
    REQUIRE(map.find(20)->second == p1);

    // Erase 1-element block and last element of multi-element block for non-LSB type
    str_map_type sm;
    sm.emplace(1, "solo_long_string_to_avoid_sso");
    REQUIRE(sm.erase(sm.cbegin()) == sm.end());
    sm.emplace(2, "a_long_string_to_avoid_sso");
    sm.emplace(2, "b_long_string_to_avoid_sso");
    auto sit = sm.find(2);
    ++sit;
    REQUIRE(sm.erase(sit) == sm.end());
    REQUIRE(sm.erase(sm.find(2)) == sm.end());
    sm.emplace(3, "c_long_string_to_avoid_sso");
    REQUIRE(sm.erase(3) == 1);
    REQUIRE(sm.empty());
  }

  SECTION("erase(first, last) same-bucket, cross-bucket, and empty ranges") {
    map_type empty_m;
    REQUIRE(empty_m.erase(empty_m.cend(), empty_m.cend()) == empty_m.end());

    map_type same{{42, p1}, {42, p2}, {42, p3}, {42, p4}, {42, p5}};
    auto     s_it = same.find(42);
    REQUIRE(same.erase(s_it, s_it) == s_it);

    auto f = same.find(42);
    auto l = f;
    std::advance(f, 1);
    std::advance(l, 4);
    REQUIRE(same.erase(f, l)->second == p5); // leaves [p1, p5]
    REQUIRE(same.count(42) == 2);
    auto tail_start = same.find(42);
    ++tail_start;
    REQUIRE(same.erase(tail_start, same.end()) == same.end()); // demotes to inline [p1]
    REQUIRE(same.count(42) == 1);

    // Cross-bucket partial tail + full middle bucket + partial head (demoting last bucket to 1)
    auto make_3x3 = [&]() {
      return map_type{{1, p1}, {1, p2}, {1, p3}, {2, p4}, {2, p5}, {2, p6}, {3, p7}, {3, p8}, {3, p9}};
    };

    {
      auto       cross = make_3x3();
      auto       it    = cross.begin();
      auto const key0  = it->first;
      std::advance(it, 3);
      auto const key1 = it->first;
      std::advance(it, 3);
      auto const key2 = it->first;
      std::advance(it, 2);
      auto const tail_val = it->second;

      auto first = cross.begin();
      std::advance(first, 1);
      auto last = cross.begin();
      std::advance(last, 8);
      auto next = cross.erase(first, last);
      REQUIRE(cross.size() == 2);
      REQUIRE(cross.count(key0) == 1);
      REQUIRE(cross.count(key1) == 0);
      REQUIRE(cross.count(key2) == 1);
      REQUIRE(next->first == key2);
      REQUIRE(next->second == tail_val);
    }

    // Cross-bucket partial tail + full middle + partial head leaving >1 in last bucket
    {
      auto cross = make_3x3();
      auto first = cross.begin();
      std::advance(first, 1);
      auto last = cross.begin();
      std::advance(last, 7);
      auto next = cross.erase(first, last);
      REQUIRE(cross.size() == 3);
      REQUIRE(next != cross.end());
    }

    // Full leading bucket + partial head
    {
      auto       cross = make_3x3();
      auto       it    = cross.begin();
      auto const key0  = it->first;
      std::advance(it, 4);
      auto const key1          = it->first;
      auto const head_next_val = it->second;

      auto last = cross.begin();
      std::advance(last, 4);
      auto next = cross.erase(cross.begin(), last);
      REQUIRE(cross.size() == 5);
      REQUIRE(cross.count(key0) == 0);
      REQUIRE(cross.count(key1) == 2);
      REQUIRE(next->first == key1);
      REQUIRE(next->second == head_next_val);
    }

    // Full leading bucket to exact boundary (last.vec_idx_ == 0) and full clear via erase
    {
      auto cross = make_3x3();
      auto last  = cross.begin();
      std::advance(last, 3);
      auto next = cross.erase(cross.begin(), last);
      REQUIRE(cross.size() == 6);
      REQUIRE(next != cross.end());
      REQUIRE(cross.erase(cross.begin(), cross.end()) == cross.end());
      REQUIRE(cross.empty());
    }
  }

  SECTION("clear and vault::erase_if across inline, large block, and non-LSB types") {
    map_type map;
    map.clear();
    for (int i = 0; i < 25; ++i) {
      map.emplace(99, get_mock_ptr(i));
    }
    map.emplace(1, p2);
    auto const removed =
      vault::erase_if(map, [](map_type::reference kv) { return kv.first == 1 || kv.second->id % 2 == 0; });
    REQUIRE(removed == 14);
    REQUIRE(map.size() == 12);
    REQUIRE(map.count(1) == 0);
    for (auto const& [k, v] : map) {
      REQUIRE(k == 99);
      REQUIRE(v->id % 2 == 1);
    }
    map.clear();
    REQUIRE(map.empty());

    str_map_type sm;
    sm.emplace(1, "keep_long_string_to_avoid_sso");
    sm.emplace(1, "drop_long_string_to_avoid_sso");
    REQUIRE(vault::erase_if(sm, [](str_map_type::reference kv) { return kv.second.starts_with("drop"); }) == 1);
    REQUIRE(sm.size() == 1);
  }
}

// ============================================================================
// 6. Equality Comparisons
// ============================================================================

TEST_CASE("unordered_flat_multimap equality comparisons", "[multimap][equality]") {
  auto const p1 = get_mock_ptr(1);
  auto const p2 = get_mock_ptr(2);
  auto const p3 = get_mock_ptr(3);

  // size mismatch, bucket-count mismatch, missing key, bucket-size mismatch
  REQUIRE_FALSE((map_type{{1, p1}} == map_type{{1, p1}, {2, p2}}));
  REQUIRE_FALSE((map_type{{1, p1}, {1, p2}} == map_type{{1, p1}, {2, p2}}));
  REQUIRE_FALSE((map_type{{1, p1}} == map_type{{2, p1}}));
  REQUIRE_FALSE((map_type{{1, p1}, {1, p2}, {2, p3}} == map_type{{1, p1}, {2, p2}, {2, p3}}));

  // size == 1 fast path
  REQUIRE((map_type{{1, p1}} == map_type{{1, p1}}));
  REQUIRE_FALSE((map_type{{1, p1}} == map_type{{1, p2}}));

  // 2..32 is_permutation path
  REQUIRE((map_type{{1, p1}, {1, p2}} == map_type{{1, p2}, {1, p1}}));
  REQUIRE_FALSE((map_type{{1, p1}, {1, p2}} == map_type{{1, p1}, {1, p3}}));

  // > 32 <-comparable sorted-pointer path (50 elements)
  constexpr int big = 50;
  map_type      lhs, rhs;
  for (int i = 0; i < big; ++i) {
    lhs.emplace(42, get_mock_ptr(i));
    rhs.emplace(42, get_mock_ptr(big - 1 - i));
  }
  REQUIRE(lhs == rhs);
  rhs.erase(rhs.find(42));
  rhs.emplace(42, get_mock_ptr(big + 1));
  REQUIRE_FALSE(lhs == rhs);

  // > 32 non-ordered fallback to std::is_permutation (40 elements)
  using no_ord_map_t = vault::unordered_flat_multimap<int, non_ordered_value>;
  no_ord_map_t nlhs, nrhs;
  for (int i = 0; i < 40; ++i) {
    nlhs.emplace(7, non_ordered_value{i});
    nrhs.emplace(7, non_ordered_value{39 - i});
  }
  REQUIRE(nlhs == nrhs);
  nrhs.erase(nrhs.find(7));
  nrhs.emplace(7, non_ordered_value{999});
  REQUIRE_FALSE(nlhs == nrhs);
}

// ============================================================================
// 7. Exception Safety and Rollback
// ============================================================================

TEST_CASE("unordered_flat_multimap exception safety and rollback", "[multimap][exception]") {
  using throwing_alloc_t = test_map_allocator<std::pair<int const, test_mapped_t>, false, false, false, false>;
  using throwing_map_t =
    vault::unordered_flat_multimap<int, test_mapped_t, boost::hash<int>, std::equal_to<int>, throwing_alloc_t>;
  using throwing_str_alloc_t = test_map_allocator<std::pair<int const, std::string>, false, false, false, false>;
  using throwing_str_map_t =
    vault::unordered_flat_multimap<int, std::string, boost::hash<int>, std::equal_to<int>, throwing_str_alloc_t>;

  auto const p1 = get_mock_ptr(1);
  auto const p2 = get_mock_ptr(2);
  auto const p3 = get_mock_ptr(3);

  SECTION("insert_impl rollback for inline->block, block growth, and brand-new non-LSB key") {
    test_map_alloc_base::reset();
    throwing_map_t map;
    map.emplace(10, p1);
    test_map_alloc_base::reset(0);
    REQUIRE_THROWS_AS(map.emplace(10, p2), std::bad_alloc);
    test_map_alloc_base::reset();
    REQUIRE(map.size() == 1);
    REQUIRE(map.find(10)->second == p1);

    map.emplace(20, p1);
    map.emplace(20, p2); // capacity == 2
    test_map_alloc_base::reset(0);
    REQUIRE_THROWS_AS(map.emplace(20, p3), std::bad_alloc);
    test_map_alloc_base::reset();
    REQUIRE(map.count(20) == 2);
    auto span = map.mapped_values(20);
    REQUIRE((span[0] == p1 || span[1] == p1));
    REQUIRE((span[0] == p2 || span[1] == p2));

    throwing_str_map_t sm;
    test_map_alloc_base::reset(1); // map try_emplace succeeds, fam_vector push_back throws
    REQUIRE_THROWS_AS(sm.emplace(1, "long_string_to_avoid_sso"), std::bad_alloc);
    test_map_alloc_base::reset();
    REQUIRE(sm.empty());
  }

  SECTION("Constructor and transfer_elements_from rollback across allocation failures") {
    std::vector<throwing_map_t::value_type> const src{{1, p1}, {1, p2}, {2, p3}, {3, p1}};
    bool                                          ctor_it_threw  = false;
    bool                                          ctor_rng_threw = false;
    bool                                          copy_threw     = false;
    bool                                          move_threw     = false;

    for (int limit = 0; limit < 8; ++limit) {
      test_map_alloc_base::reset(limit);
      try {
        throwing_map_t m(src.begin(), src.end());
      } catch (std::bad_alloc const&) {
        ctor_it_threw = true;
      }
      test_map_alloc_base::reset(limit);
      try {
        throwing_map_t m(std::from_range, src);
      } catch (std::bad_alloc const&) {
        ctor_rng_threw = true;
      }
    }

    test_map_alloc_base::reset();
    throwing_map_t base(throwing_alloc_t{1});
    base.emplace(1, p1);
    base.emplace(1, p2);
    base.emplace(2, p3);
    for (int limit = 0; limit < 8; ++limit) {
      test_map_alloc_base::reset(limit);
      try {
        throwing_map_t c(base);
      } catch (std::bad_alloc const&) {
        copy_threw = true;
      }
      test_map_alloc_base::reset(limit);
      try {
        throwing_map_t m(std::move(base), throwing_alloc_t{2});
      } catch (std::bad_alloc const&) {
        move_threw = true;
      }
    }
    test_map_alloc_base::reset();
    REQUIRE(ctor_it_threw);
    REQUIRE(ctor_rng_threw);
    REQUIRE(copy_threw);
    REQUIRE(move_threw);
  }

  SECTION("erase_subrange rollback on throwing move-assignment") {
    using tm_map_t                    = vault::unordered_flat_multimap<int, throwing_move_value>;
    throwing_move_value::should_throw = false;

    // Same-bucket subrange
    tm_map_t m1;
    for (int i = 0; i < 4; ++i) {
      m1.emplace(1, throwing_move_value{i});
    }
    auto f = m1.begin();
    ++f;
    auto l = f;
    std::advance(l, 2);
    throwing_move_value::should_throw = true;
    REQUIRE_THROWS_AS(m1.erase(f, l), std::runtime_error);
    throwing_move_value::should_throw = false;
    REQUIRE(m1.size() == 4);

    // Cross-bucket partial head
    tm_map_t m2;
    for (int i = 0; i < 3; ++i) {
      m2.emplace(1, throwing_move_value{i});
      m2.emplace(2, throwing_move_value{i + 10});
    }
    auto l2 = m2.begin();
    std::advance(l2, 4);
    throwing_move_value::should_throw = true;
    REQUIRE_THROWS_AS(m2.erase(m2.begin(), l2), std::runtime_error);
    throwing_move_value::should_throw = false;
    REQUIRE(m2.size() == 3);
  }
}

// ============================================================================
// 8. 4-Byte Inline Value Storage and CTAD Deduction Guides
// ============================================================================

TEST_CASE("unordered_flat_multimap inline small values and CTAD", "[multimap][inline_value][ctad]") {
  using int_alloc_t = test_map_allocator<std::pair<int const, int>, false, false, false, false>;
  using int_map_t   = vault::unordered_flat_multimap<int, int, boost::hash<int>, std::equal_to<int>, int_alloc_t>;

  SECTION("Unique <= 4-byte trivially-copyable values perform zero block allocations") {
    test_map_alloc_base::reset();
    int_map_t m(int_alloc_t{1});
    m.reserve(16);
    test_map_alloc_base::reset();

    for (int k = 0; k < 10; ++k) {
      auto it = m.emplace(k, k * 2 + 1); // odd values must not collide with tag bit
      REQUIRE(it->second == k * 2 + 1);
    }
    REQUIRE(test_map_alloc_base::alloc_count == 0);

    // Mutate inline entry through iterator reference and mapped_values span
    auto it = m.find(0);
    static_assert(std::is_same_v<decltype(it->second), int&>);
    it->second = 1;
    REQUIRE(m.find(0)->second == 1);
    m.mapped_values(0)[0] = 3;
    REQUIRE(m.find(0)->second == 3);

    // Rollback on failed inline -> block transition leaves inline value intact
    test_map_alloc_base::reset(0);
    REQUIRE_THROWS_AS(m.emplace(0, -1), std::bad_alloc);
    test_map_alloc_base::reset();
    REQUIRE(m.count(0) == 1);
    REQUIRE(m.find(0)->second == 3);

    // Inline -> block transition allocates exactly once; append & growth work normally
    m.emplace(0, -1);
    REQUIRE(test_map_alloc_base::alloc_count == 1);
    for (int i = 0; i < 10; ++i) {
      m.emplace(0, 100 + i);
    }
    REQUIRE(m.count(0) == 12);

    // 2 -> 1 inline demotion on erase(iterator), erase(const_iterator), and erase(first, last)
    int_map_t dm;
    dm.emplace(1, 11);
    dm.emplace(1, 13);
    REQUIRE(dm.erase(dm.find(1))->second == 13);
    REQUIRE(dm.count(1) == 1);
    dm.emplace(1, 15);
    REQUIRE(dm.erase(int_map_t::const_iterator{dm.find(1)})->second == 15);
    dm.emplace(1, 17);
    auto tail = dm.find(1);
    ++tail;
    REQUIRE(dm.erase(tail, dm.end()) == dm.end());
    REQUIRE(dm.find(1)->second == 15);

    // Copy, move, unequal-allocator deep move, and erase_if
    int_map_t copy_m(m);
    REQUIRE(copy_m == m);
    int_map_t move_un(std::move(copy_m), int_alloc_t{2});
    REQUIRE(move_un == m);
    REQUIRE(copy_m.empty());
    REQUIRE(vault::erase_if(dm, [](int_map_t::reference kv) { return (kv.second & 1) == 1; }) == 1);
    REQUIRE(dm.empty());
  }

  SECTION("Sub-4-byte char values, > 32 integral equality fast path, and float NaN fallback") {
    vault::unordered_flat_multimap<int, char> cm;
    cm.emplace(1, char{1});
    cm.emplace(2, char{-1});
    REQUIRE(cm.find(1)->second == char{1});
    cm.mapped_values(1)[0] = char{3};
    REQUIRE(cm.find(1)->second == char{3});
    cm.emplace(1, char{5});
    REQUIRE(cm.count(1) == 2);

    vault::unordered_flat_multimap<int, int> lhs, rhs;
    for (int i = 0; i < 40; ++i) {
      lhs.emplace(7, i);
      rhs.emplace(7, 39 - i);
    }
    REQUIRE(lhs == rhs);
    rhs.erase(rhs.find(7));
    rhs.emplace(7, 999);
    REQUIRE_FALSE(lhs == rhs);

    vault::unordered_flat_multimap<int, float> fm1, fm2;
    float const                                qnan = std::numeric_limits<float>::quiet_NaN();
    for (int i = 0; i < 34; ++i) {
      fm1.emplace(1, static_cast<float>(i));
      fm2.emplace(1, static_cast<float>(33 - i));
    }
    fm1.emplace(1, qnan);
    fm2.emplace(1, qnan);
    REQUIRE_FALSE(fm1 == fm2);
  }

  SECTION("CTAD deduction guides for iterator pair, initializer_list, and from_range") {
    std::vector<std::pair<int const, int>> const src{{1, 10}, {2, 20}, {2, 30}};
    vault::unordered_flat_multimap               from_it(src.begin(), src.end());
    vault::unordered_flat_multimap               from_il{std::pair{1, 10}, std::pair{2, 20}, std::pair{2, 30}};
    vault::unordered_flat_multimap               from_rg(std::from_range, src);
    static_assert(std::is_same_v<decltype(from_it), vault::unordered_flat_multimap<int, int>>);
    static_assert(std::is_same_v<decltype(from_il), vault::unordered_flat_multimap<int, int>>);
    static_assert(std::is_same_v<decltype(from_rg), vault::unordered_flat_multimap<int, int>>);
    REQUIRE(from_it == from_il);
    REQUIRE(from_it == from_rg);
  }
}
