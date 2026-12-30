#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include <vault/core/destroy.hpp>
#include <vault/core/lifetime.hpp>
#include <vault/core/uninitialized-fill.hpp>

namespace {

  struct fill_tracked {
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

    explicit fill_tracked(int v)
      : value{v} {
      ++live_count;
    }

    fill_tracked(fill_tracked const& other)
      : value{other.value} {
      if (throw_after == 0) {
        throw std::runtime_error("fill_tracked copy failure");
      }
      if (throw_after > 0) {
        --throw_after;
      }
      ++live_count;
      ++copy_count;
    }

    ~fill_tracked() {
      --live_count;
      ++destroy_count;
    }

    auto operator=(fill_tracked const&) -> fill_tracked& = delete;
  };

  template <typename T>
  struct counting_allocator {
    using value_type = T;

    int* constructs{nullptr};
    int* destroys{nullptr};

    counting_allocator() noexcept = default;

    counting_allocator(int* c, int* d) noexcept
      : constructs{c}
      , destroys{d} {}

    template <typename U>
    counting_allocator(counting_allocator<U> const& other) noexcept
      : constructs{other.constructs}
      , destroys{other.destroys} {}

    [[nodiscard]] auto allocate(std::size_t n) -> T* {
      return std::allocator<T>{}.allocate(n);
    }

    auto deallocate(T* p, std::size_t n) noexcept -> void {
      std::allocator<T>{}.deallocate(p, n);
    }

    template <typename U, typename... Args>
    auto construct(U* p, Args&&... args) -> void {
      if (constructs != nullptr) {
        ++(*constructs);
      }
      std::construct_at(p, std::forward<Args>(args)...);
    }

    template <typename U>
    auto destroy(U* p) noexcept -> void {
      if (destroys != nullptr) {
        ++(*destroys);
      }
      std::destroy_at(p);
    }

    template <typename U>
    [[nodiscard]] auto operator==(counting_allocator<U> const& other) const noexcept -> bool {
      return constructs == other.constructs && destroys == other.destroys;
    }
  };

  template <typename T>
  struct raw_storage {
    std::allocator<T> alloc{};
    T*                ptr{nullptr};
    std::size_t       cap{0};

    explicit raw_storage(std::size_t n)
      : ptr{n > 0 ? alloc.allocate(n) : nullptr}
      , cap{n} {}

    ~raw_storage() {
      if (ptr != nullptr) {
        alloc.deallocate(ptr, cap);
      }
    }

    raw_storage(raw_storage const&)                    = delete;
    auto operator=(raw_storage const&) -> raw_storage& = delete;
  };

  template <typename T>
  struct non_contiguous_forward_it {
    using difference_type   = std::ptrdiff_t;
    using value_type        = T;
    using iterator_concept  = std::forward_iterator_tag;
    using iterator_category = std::forward_iterator_tag;

    T* ptr{nullptr};

    [[nodiscard]] constexpr auto operator*() const noexcept -> T& {
      return *ptr;
    }

    [[nodiscard]] constexpr auto operator->() const noexcept -> T* {
      return ptr;
    }

    constexpr auto operator++() noexcept -> non_contiguous_forward_it& {
      ++ptr;
      return *this;
    }

    constexpr auto operator++(int) noexcept -> non_contiguous_forward_it {
      auto tmp = *this;
      ++ptr;
      return tmp;
    }

    [[nodiscard]] constexpr auto operator==(non_contiguous_forward_it const& other) const noexcept -> bool = default;
  };

  static_assert(std::forward_iterator<non_contiguous_forward_it<int>>);
  static_assert(!std::random_access_iterator<non_contiguous_forward_it<int>>);

  // Non-borrowed forward range wrapper for testing std::ranges::dangling
  template <typename T>
  struct non_borrowed_view {
    T* first{nullptr};
    T* last{nullptr};

    [[nodiscard]] auto begin() const noexcept -> T* {
      return first;
    }

    [[nodiscard]] auto end() const noexcept -> T* {
      return last;
    }
  };

  static_assert(std::ranges::forward_range<non_borrowed_view<int>>);
  static_assert(!std::ranges::borrowed_range<non_borrowed_view<int>>);

  [[nodiscard]] constexpr auto test_constexpr_lifetime_and_fill() -> bool {
    auto  alloc = std::allocator<int>{};
    auto* buf   = alloc.allocate(5);

    // construct_at({}, p, args...) default allocator with rebind
    auto*      p0  = vault::algorithms::construct_at({}, buf, 99);
    auto const ok0 = (p0 == buf) && (buf[0] == 99);
    vault::algorithms::destroy_at(buf);

    // uninitialized_fill (iterator, sentinel)
    auto r1 = vault::algorithms::uninitialized_fill(buf, buf + 2, 7, alloc);
    // uninitialized_fill (iterator, size) with random-access
    auto r2 = vault::algorithms::uninitialized_fill(r1.out, std::size_t{1}, 8, alloc);
    // uninitialized_fill (iterator, size) with non-contiguous forward iterator
    auto r3 = vault::algorithms::uninitialized_fill(non_contiguous_forward_it<int>{r2.out}, std::size_t{2}, 9, alloc);

    auto const ok1 = (r1.value == 2) && (r2.value == 1) && (r3.value == 2) &&
                     (r3.out == non_contiguous_forward_it<int>{buf + 5}) && (buf[0] == 7) && (buf[1] == 7) &&
                     (buf[2] == 8) && (buf[3] == 9) && (buf[4] == 9);

    vault::algorithms::destroy(buf, std::size_t{5}, alloc);
    alloc.deallocate(buf, 5);
    return ok0 && ok1;
  }

  static_assert(test_constexpr_lifetime_and_fill());

} // namespace

TEST_CASE("construct_at and destroy_at - default rebind and custom allocator", "[core][lifetime]") {
  SECTION("construct_at({}, p, args...) rebinds std::allocator<void> and returns p") {
    fill_tracked::reset();
    auto buf = raw_storage<fill_tracked>{1};

    auto* p = vault::algorithms::construct_at({}, buf.ptr, 42);
    REQUIRE(p == buf.ptr);
    CHECK(buf.ptr->value == 42);
    CHECK(fill_tracked::live_count == 1);

    vault::algorithms::destroy_at(buf.ptr);
    CHECK(fill_tracked::live_count == 0);
    CHECK(fill_tracked::destroy_count == 1);
  }

  SECTION("custom allocator hooks are invoked (including rebind from different value_type)") {
    auto constructs = 0;
    auto destroys   = 0;
    auto alloc_char = counting_allocator<char>{&constructs, &destroys};
    auto buf        = raw_storage<int>{1};

    auto* p = vault::algorithms::construct_at(alloc_char, buf.ptr, 123);
    REQUIRE(p == buf.ptr);
    CHECK(*buf.ptr == 123);
    CHECK(constructs == 1);

    vault::algorithms::destroy_at(buf.ptr, alloc_char);
    CHECK(destroys == 1);
  }
}

TEST_CASE("destroy - sentinel, count, and range overloads", "[core][destroy]") {
  fill_tracked::reset();
  auto buf = raw_storage<fill_tracked>{6};
  for (auto i = std::size_t{0}; i < 6; ++i) {
    vault::algorithms::construct_at({}, buf.ptr + i, static_cast<int>(i));
  }
  REQUIRE(fill_tracked::live_count == 6);

  // (iterator, sentinel) with default trailing allocator
  static_assert(std::is_void_v<decltype(vault::algorithms::destroy(buf.ptr, buf.ptr + 2))>);
  vault::algorithms::destroy(buf.ptr, buf.ptr + 2);
  CHECK(fill_tracked::live_count == 4);

  // (iterator, count) with non-contiguous forward iterator
  vault::algorithms::destroy(non_contiguous_forward_it<fill_tracked>{buf.ptr + 2}, std::size_t{2});
  CHECK(fill_tracked::live_count == 2);

  // (range) with explicit trailing allocator
  vault::algorithms::destroy(std::span{buf.ptr + 4, 2}, buf.alloc);
  CHECK(fill_tracked::live_count == 0);
  CHECK(fill_tracked::destroy_count == 6);
}

TEST_CASE("uninitialized_fill - contiguous byte memset fast path", "[core][uninitialized_fill]") {
  SECTION("std::byte sentinel overload") {
    auto buf = raw_storage<std::byte>{8};
    auto res = vault::algorithms::uninitialized_fill(buf.ptr, buf.ptr + 8, std::byte{0xAB});
    REQUIRE(res.out == buf.ptr + 8);
    REQUIRE(res.value == 8);
    for (auto i = std::size_t{0}; i < 8; ++i) {
      CHECK(buf.ptr[i] == std::byte{0xAB});
    }
  }

  SECTION("std::uint8_t count overload") {
    auto buf = raw_storage<std::uint8_t>{6};
    auto res = vault::algorithms::uninitialized_fill(buf.ptr, std::size_t{6}, std::uint8_t{0x5A});
    REQUIRE(res.out == buf.ptr + 6);
    REQUIRE(res.value == 6);
    for (auto i = std::size_t{0}; i < 6; ++i) {
      CHECK(buf.ptr[i] == 0x5A);
    }
  }

  SECTION("custom allocator construct bypasses memset") {
    auto constructs = 0;
    auto destroys   = 0;
    auto alloc      = counting_allocator<std::uint8_t>{&constructs, &destroys};
    auto buf        = raw_storage<std::uint8_t>{4};

    auto res = vault::algorithms::uninitialized_fill(buf.ptr, std::size_t{4}, std::uint8_t{0x77}, alloc);
    REQUIRE(res.out == buf.ptr + 4);
    REQUIRE(res.value == 4);
    CHECK(constructs == 4);
    for (auto i = std::size_t{0}; i < 4; ++i) {
      CHECK(buf.ptr[i] == 0x77);
    }
  }
}

TEST_CASE("uninitialized_fill - multi-byte trivial, range, and zero-count", "[core][uninitialized_fill]") {
  SECTION("multi-byte int count and borrowed range") {
    auto buf = raw_storage<int>{5};
    auto r1  = vault::algorithms::uninitialized_fill(buf.ptr, std::size_t{3}, 42);
    REQUIRE(r1.out == buf.ptr + 3);
    REQUIRE(r1.value == 3);

    auto r2 = vault::algorithms::uninitialized_fill(std::span{r1.out, 2}, 99);
    REQUIRE(std::to_address(r2.out) == buf.ptr + 5);
    REQUIRE(r2.value == 2);

    CHECK(buf.ptr[0] == 42);
    CHECK(buf.ptr[1] == 42);
    CHECK(buf.ptr[2] == 42);
    CHECK(buf.ptr[3] == 99);
    CHECK(buf.ptr[4] == 99);
  }

  SECTION("non-borrowed rvalue range returns std::ranges::dangling") {
    auto buf = raw_storage<int>{3};
    auto res = vault::algorithms::uninitialized_fill(non_borrowed_view<int>{buf.ptr, buf.ptr + 3}, 17);
    static_assert(std::same_as<decltype(res.out), std::ranges::dangling>);
    REQUIRE(res.value == 3);
    CHECK(buf.ptr[0] == 17);
    CHECK(buf.ptr[1] == 17);
    CHECK(buf.ptr[2] == 17);
  }

  SECTION("zero count and empty range") {
    auto buf = raw_storage<std::byte>{2};
    auto r1  = vault::algorithms::uninitialized_fill(buf.ptr, std::size_t{0}, std::byte{0xFF});
    CHECK(r1.out == buf.ptr);
    CHECK(r1.value == 0);

    auto r2 = vault::algorithms::uninitialized_fill(buf.ptr, buf.ptr, std::byte{0xFF});
    CHECK(r2.out == buf.ptr);
    CHECK(r2.value == 0);
  }
}

TEST_CASE("uninitialized_fill - non-contiguous forward iterator and exception safety", "[core][uninitialized_fill]") {
  fill_tracked::reset();
  auto const prototype = fill_tracked{777};
  REQUIRE(fill_tracked::live_count == 1);

  auto buf = raw_storage<fill_tracked>{4};

  SECTION("non-contiguous forward iterator unwraps .base()") {
    auto first = non_contiguous_forward_it<fill_tracked>{buf.ptr};
    auto res   = vault::algorithms::uninitialized_fill(first, std::size_t{3}, prototype);

    static_assert(std::same_as<decltype(res.out), non_contiguous_forward_it<fill_tracked>>);
    REQUIRE(res.out == non_contiguous_forward_it<fill_tracked>{buf.ptr + 3});
    REQUIRE(res.value == 3);
    CHECK(fill_tracked::live_count == 4);
    CHECK(fill_tracked::copy_count == 3);
    CHECK(buf.ptr[0].value == 777);
    CHECK(buf.ptr[1].value == 777);
    CHECK(buf.ptr[2].value == 777);

    vault::algorithms::destroy(buf.ptr, std::size_t{3});
    CHECK(fill_tracked::live_count == 1);
  }

  SECTION("exception mid-fill rolls back already-constructed elements") {
    fill_tracked::throw_after = 2; // succeed on 0, 1; throw on 2
    REQUIRE_THROWS_AS(vault::algorithms::uninitialized_fill(buf.ptr, std::size_t{4}, prototype), std::runtime_error);
    CHECK(fill_tracked::live_count == 1);
    CHECK(fill_tracked::destroy_count == 2);
  }
}
