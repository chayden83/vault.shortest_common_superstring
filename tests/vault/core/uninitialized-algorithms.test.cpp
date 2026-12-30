#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <forward_list>
#include <iterator>
#include <list>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

#include <vault/core/uninitialized-copy.hpp>
#include <vault/core/uninitialized-relocate.hpp>

namespace {

  struct tracked_value {
    int value{0};

    inline static int live_count{0};
    inline static int copy_count{0};
    inline static int move_count{0};
    inline static int destroy_count{0};
    inline static int throw_after{-1};

    static auto reset() noexcept -> void {
      live_count    = 0;
      copy_count    = 0;
      move_count    = 0;
      destroy_count = 0;
      throw_after   = -1;
    }

    static auto maybe_throw() -> void {
      if (throw_after == 0) {
        throw std::runtime_error("tracked_value construction failure");
      }
      if (throw_after > 0) {
        --throw_after;
      }
    }

    explicit tracked_value(int v)
      : value{v} {
      ++live_count;
    }

    tracked_value(tracked_value const& other)
      : value{other.value} {
      maybe_throw();
      ++live_count;
      ++copy_count;
    }

    tracked_value(tracked_value&& other) noexcept
      : value{other.value} {
      other.value = -1;
      ++live_count;
      ++move_count;
    }

    ~tracked_value() {
      --live_count;
      ++destroy_count;
    }

    auto operator=(tracked_value const&) -> tracked_value& = delete;
    auto operator=(tracked_value&&) -> tracked_value&      = delete;
  };

  struct throwing_move_value {
    int value{0};

    inline static int live_count{0};
    inline static int copy_count{0};
    inline static int destroy_count{0};
    inline static int throw_after{-1};

    static auto reset() noexcept -> void {
      live_count    = 0;
      copy_count    = 0;
      destroy_count = 0;
      throw_after   = -1;
    }

    explicit throwing_move_value(int v)
      : value{v} {
      ++live_count;
    }

    throwing_move_value(throwing_move_value const& other)
      : value{other.value} {
      if (throw_after == 0) {
        throw std::runtime_error("throwing_move_value copy failure");
      }
      if (throw_after > 0) {
        --throw_after;
      }
      ++live_count;
      ++copy_count;
    }

    // Intentionally not noexcept so std::move_if_noexcept falls back to copy
    throwing_move_value(throwing_move_value&& other)
      : value{other.value} {
      ++live_count;
    }

    ~throwing_move_value() {
      --live_count;
      ++destroy_count;
    }
  };

  // Minimal single-pass input iterator for testing uninitialized_copy's
  // non-random-access counted_iterator path.
  template <typename T>
  class single_pass_input_iterator {
  public:
    using difference_type   = std::ptrdiff_t;
    using value_type        = T;
    using iterator_concept  = std::input_iterator_tag;
    using iterator_category = std::input_iterator_tag;

    single_pass_input_iterator() = default;

    explicit constexpr single_pass_input_iterator(T const* ptr) noexcept
      : ptr_{ptr} {}

    [[nodiscard]] constexpr auto operator*() const noexcept -> T const& {
      return *ptr_;
    }

    constexpr auto operator++() noexcept -> single_pass_input_iterator& {
      ++ptr_;
      return *this;
    }

    constexpr auto operator++(int) noexcept -> void {
      ++ptr_;
    }

    [[nodiscard]] constexpr auto operator==(single_pass_input_iterator const& other) const noexcept -> bool = default;

  private:
    T const* ptr_{nullptr};
  };

  static_assert(std::input_iterator<single_pass_input_iterator<int>>);
  static_assert(!std::forward_iterator<single_pass_input_iterator<int>>);

  template <typename T>
  struct raw_buffer {
    std::allocator<T> alloc{};
    T*                ptr{nullptr};
    std::size_t       cap{0};

    explicit raw_buffer(std::size_t n)
      : ptr{n > 0 ? alloc.allocate(n) : nullptr}
      , cap{n} {}

    ~raw_buffer() {
      if (ptr != nullptr) {
        alloc.deallocate(ptr, cap);
      }
    }

    raw_buffer(raw_buffer const&)                    = delete;
    auto operator=(raw_buffer const&) -> raw_buffer& = delete;
  };

  [[nodiscard]] constexpr auto test_constexpr_uninitialized_copy_counted() -> bool {
    auto  alloc = std::allocator<int>{};
    auto  src   = std::array<int, 4>{10, 20, 30, 40};
    auto* dst   = alloc.allocate(4);

    // Random-access (contiguous) path
    auto res1 = vault::algorithms::uninitialized_copy(src.data(), std::size_t{2}, dst, alloc);
    // Non-random-access (input iterator) path
    auto res2 = vault::algorithms::uninitialized_copy(
      single_pass_input_iterator<int>{src.data() + 2}, std::size_t{2}, res1.out, alloc
    );

    auto const ok = (res1.value == 2) && (res2.value == 2) && (res2.out == dst + 4) && (dst[0] == 10) &&
                    (dst[1] == 20) && (dst[2] == 30) && (dst[3] == 40);

    vault::algorithms::destroy(dst, dst + 4, alloc);
    alloc.deallocate(dst, 4);
    return ok;
  }

  [[nodiscard]] constexpr auto test_constexpr_uninitialized_relocate_counted() -> bool {
    auto  alloc = std::allocator<int>{};
    auto* src   = alloc.allocate(3);
    auto* dst   = alloc.allocate(3);

    std::construct_at(src + 0, 7);
    std::construct_at(src + 1, 8);
    std::construct_at(src + 2, 9);

    auto res = vault::algorithms::uninitialized_relocate(src, std::size_t{3}, dst, alloc);

    auto const ok = (res.in == src + 3) && (res.out == dst + 3) && (dst[0] == 7) && (dst[1] == 8) && (dst[2] == 9);

    vault::algorithms::destroy(dst, dst + 3, alloc);
    alloc.deallocate(dst, 3);
    alloc.deallocate(src, 3);
    return ok;
  }

  static_assert(test_constexpr_uninitialized_copy_counted());
  static_assert(test_constexpr_uninitialized_relocate_counted());

} // namespace

TEST_CASE("uninitialized_copy (iterator, size) - contiguous trivial fast path", "[core][uninitialized_copy]") {
  auto const src = std::array<int, 5>{1, 2, 3, 4, 5};
  auto       dst = raw_buffer<int>{5};

  auto res = vault::algorithms::uninitialized_copy(src.data(), std::size_t{5}, dst.ptr);
  REQUIRE(res.out == dst.ptr + 5);
  REQUIRE(res.value == 5);
  for (auto i = std::size_t{0}; i < 5; ++i) {
    CHECK(dst.ptr[i] == src[i]);
  }
}

TEST_CASE("uninitialized_copy (iterator, size) - move_iterator trivial fast path", "[core][uninitialized_copy]") {
  auto src = std::array<int, 4>{11, 22, 33, 44};
  auto dst = raw_buffer<int>{4};

  auto res = vault::algorithms::uninitialized_copy(std::make_move_iterator(src.data()), std::size_t{4}, dst.ptr);
  REQUIRE(res.out == dst.ptr + 4);
  REQUIRE(res.value == 4);
  CHECK(dst.ptr[0] == 11);
  CHECK(dst.ptr[1] == 22);
  CHECK(dst.ptr[2] == 33);
  CHECK(dst.ptr[3] == 44);
}

TEST_CASE("uninitialized_copy (iterator, size) - non-contiguous & input iterators", "[core][uninitialized_copy]") {
  SECTION("std::list bidirectional iterator") {
    auto const src = std::list<int>{10, 20, 30, 40};
    auto       dst = raw_buffer<int>{3};

    auto res = vault::algorithms::uninitialized_copy(src.begin(), std::size_t{3}, dst.ptr);
    REQUIRE(res.out == dst.ptr + 3);
    REQUIRE(res.value == 3);
    CHECK(dst.ptr[0] == 10);
    CHECK(dst.ptr[1] == 20);
    CHECK(dst.ptr[2] == 30);
  }

  SECTION("single-pass input iterator") {
    auto const src = std::array<int, 4>{5, 6, 7, 8};
    auto       dst = raw_buffer<int>{4};

    auto res =
      vault::algorithms::uninitialized_copy(single_pass_input_iterator<int>{src.data()}, std::size_t{4}, dst.ptr);
    REQUIRE(res.out == dst.ptr + 4);
    REQUIRE(res.value == 4);
    CHECK(dst.ptr[0] == 5);
    CHECK(dst.ptr[1] == 6);
    CHECK(dst.ptr[2] == 7);
    CHECK(dst.ptr[3] == 8);
  }
}

TEST_CASE("uninitialized_copy (iterator, size) - zero count", "[core][uninitialized_copy]") {
  auto const src_vec  = std::vector<int>{1, 2, 3};
  auto const src_list = std::list<int>{1, 2, 3};
  auto       dst      = raw_buffer<int>{1};

  auto res_ra = vault::algorithms::uninitialized_copy(src_vec.data(), std::size_t{0}, dst.ptr);
  CHECK(res_ra.out == dst.ptr);
  CHECK(res_ra.value == 0);

  auto res_list = vault::algorithms::uninitialized_copy(src_list.begin(), std::size_t{0}, dst.ptr);
  CHECK(res_list.out == dst.ptr);
  CHECK(res_list.value == 0);
}

TEST_CASE("uninitialized_copy (iterator, size) - non-trivial and exception safety", "[core][uninitialized_copy]") {
  tracked_value::reset();

  auto src = std::list<tracked_value>{};
  src.emplace_back(100);
  src.emplace_back(200);
  src.emplace_back(300);
  src.emplace_back(400);

  REQUIRE(tracked_value::live_count == 4);

  auto dst = raw_buffer<tracked_value>{4};

  SECTION("successful copy preserves source and constructs destination") {
    auto res = vault::algorithms::uninitialized_copy(src.begin(), std::size_t{3}, dst.ptr);
    REQUIRE(res.out == dst.ptr + 3);
    REQUIRE(res.value == 3);
    CHECK(tracked_value::live_count == 7);
    CHECK(tracked_value::copy_count == 3);
    CHECK(dst.ptr[0].value == 100);
    CHECK(dst.ptr[1].value == 200);
    CHECK(dst.ptr[2].value == 300);

    vault::algorithms::destroy(dst.ptr, res.out, dst.alloc);
    CHECK(tracked_value::live_count == 4);
  }

  SECTION("exception mid-copy destroys already-constructed destination elements") {
    tracked_value::throw_after = 2; // succeed on 0, 1; throw on 2
    REQUIRE_THROWS_AS(vault::algorithms::uninitialized_copy(src.begin(), std::size_t{4}, dst.ptr), std::runtime_error);
    CHECK(tracked_value::live_count == 4);
    CHECK(tracked_value::destroy_count == 2);
  }
}

TEST_CASE("uninitialized_relocate (iterator, size) - contiguous trivial fast path", "[core][uninitialized_relocate]") {
  auto src = raw_buffer<int>{5};
  auto dst = raw_buffer<int>{5};
  for (auto i = std::size_t{0}; i < 5; ++i) {
    std::construct_at(src.ptr + i, static_cast<int>(i + 1) * 10);
  }

  auto res = vault::algorithms::uninitialized_relocate(src.ptr, std::size_t{5}, dst.ptr);
  REQUIRE(res.in == src.ptr + 5);
  REQUIRE(res.out == dst.ptr + 5);
  for (auto i = std::size_t{0}; i < 5; ++i) {
    CHECK(dst.ptr[i] == static_cast<int>(i + 1) * 10);
  }
}

TEST_CASE(
  "uninitialized_relocate (iterator, size) - non-contiguous forward iterator",
  "[core][uninitialized_relocate]"
) {
  tracked_value::reset();

  // Use raw_buffer wrapped in a forward_list of pointers? No, std::forward_list
  // owns its nodes and will destroy them on destruction; relocating out of a
  // container that owns its elements would double-destroy unless we use a
  // custom forward iterator over raw storage.
  struct non_contiguous_forward_iterator {
    using difference_type   = std::ptrdiff_t;
    using value_type        = tracked_value;
    using iterator_concept  = std::forward_iterator_tag;
    using iterator_category = std::forward_iterator_tag;

    tracked_value* ptr{nullptr};

    [[nodiscard]] auto operator*() const noexcept -> tracked_value& {
      return *ptr;
    }

    [[nodiscard]] auto operator->() const noexcept -> tracked_value* {
      return ptr;
    }

    auto operator++() noexcept -> non_contiguous_forward_iterator& {
      ++ptr;
      return *this;
    }

    auto operator++(int) noexcept -> non_contiguous_forward_iterator {
      auto tmp = *this;
      ++ptr;
      return tmp;
    }

    [[nodiscard]] auto operator==(non_contiguous_forward_iterator const& other) const noexcept -> bool = default;
  };

  static_assert(std::forward_iterator<non_contiguous_forward_iterator>);
  static_assert(!std::random_access_iterator<non_contiguous_forward_iterator>);

  auto src = raw_buffer<tracked_value>{4};
  auto dst = raw_buffer<tracked_value>{4};
  for (auto i = std::size_t{0}; i < 4; ++i) {
    std::construct_at(src.ptr + i, static_cast<int>(i + 1) * 100);
  }
  REQUIRE(tracked_value::live_count == 4);

  auto first = non_contiguous_forward_iterator{src.ptr};
  auto res   = vault::algorithms::uninitialized_relocate(first, std::size_t{3}, dst.ptr);

  // Returned .in must be unwrapped to non_contiguous_forward_iterator (not counted_iterator)
  static_assert(std::same_as<decltype(res.in), non_contiguous_forward_iterator>);
  REQUIRE(res.in == non_contiguous_forward_iterator{src.ptr + 3});
  REQUIRE(res.out == dst.ptr + 3);

  // 3 relocated (moved + source destroyed) + 1 untouched in src => 4 live total
  CHECK(tracked_value::live_count == 4);
  CHECK(tracked_value::move_count == 3);
  CHECK(tracked_value::destroy_count == 3);
  CHECK(dst.ptr[0].value == 100);
  CHECK(dst.ptr[1].value == 200);
  CHECK(dst.ptr[2].value == 300);
  CHECK(src.ptr[3].value == 400);

  // Clean up remaining live objects: 3 in dst, 1 in src
  vault::algorithms::destroy(dst.ptr, res.out, dst.alloc);
  std::destroy_at(src.ptr + 3);
  CHECK(tracked_value::live_count == 0);
}

TEST_CASE("uninitialized_relocate (iterator, size) - zero count", "[core][uninitialized_relocate]") {
  auto src = raw_buffer<int>{2};
  auto dst = raw_buffer<int>{2};
  std::construct_at(src.ptr, 42);

  auto res = vault::algorithms::uninitialized_relocate(src.ptr, std::size_t{0}, dst.ptr);
  CHECK(res.in == src.ptr);
  CHECK(res.out == dst.ptr);
  CHECK(src.ptr[0] == 42);
}

TEST_CASE(
  "uninitialized_relocate (iterator, size) - exception safety rolls back destination and keeps source intact",
  "[core][uninitialized_relocate]"
) {
  throwing_move_value::reset();

  auto src = raw_buffer<throwing_move_value>{4};
  auto dst = raw_buffer<throwing_move_value>{4};
  for (auto i = std::size_t{0}; i < 4; ++i) {
    std::construct_at(src.ptr + i, static_cast<int>(i + 10));
  }
  REQUIRE(throwing_move_value::live_count == 4);

  throwing_move_value::throw_after = 2; // succeed on 0, 1; throw on 2
  REQUIRE_THROWS_AS(vault::algorithms::uninitialized_relocate(src.ptr, std::size_t{4}, dst.ptr), std::runtime_error);

  // Destination elements constructed before throw were destroyed; all 4 source elements remain intact
  CHECK(throwing_move_value::live_count == 4);
  CHECK(throwing_move_value::destroy_count == 2);
  for (auto i = std::size_t{0}; i < 4; ++i) {
    CHECK(src.ptr[i].value == static_cast<int>(i + 10));
  }

  vault::algorithms::destroy(src.ptr, src.ptr + 4, src.alloc);
  CHECK(throwing_move_value::live_count == 0);
}
