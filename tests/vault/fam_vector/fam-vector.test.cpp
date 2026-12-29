#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <ranges>
#include <sstream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <vault/fam_vector/fam-vector.hpp>

using namespace vault::containers;

namespace {

struct lifecycle_tracker {
    static inline std::size_t active = 0;
    static inline std::size_t copied = 0;
    static inline std::size_t moved = 0;
    int id;

    static auto reset() noexcept -> void { active = 0; copied = 0; moved = 0; }

    lifecycle_tracker() noexcept : id{0} { ++active; }
    explicit lifecycle_tracker(int v) noexcept : id{v} { ++active; }
    lifecycle_tracker(lifecycle_tracker const& o) noexcept : id{o.id} { ++active; ++copied; }
    lifecycle_tracker(lifecycle_tracker&& o) noexcept : id{o.id} { o.id = -1; ++active; ++moved; }
    ~lifecycle_tracker() { --active; }
    auto operator=(lifecycle_tracker const& o) noexcept -> lifecycle_tracker& { id = o.id; ++copied; return *this; }
    auto operator=(lifecycle_tracker&& o) noexcept -> lifecycle_tracker& { id = o.id; o.id = -1; ++moved; return *this; }
};

struct test_alloc_base {
    static inline std::size_t alloc_count = 0;
    static inline std::size_t max_size_override = 0;
    static auto reset() noexcept -> void { alloc_count = 0; max_size_override = 0; }
};

template <typename T, bool Pocca = true, bool Pocma = true, bool Pocs = true, bool AlwaysEqual = false>
struct test_allocator : test_alloc_base {
    using value_type = T;
    using propagate_on_container_copy_assignment = std::bool_constant<Pocca>;
    using propagate_on_container_move_assignment = std::bool_constant<Pocma>;
    using propagate_on_container_swap = std::bool_constant<Pocs>;
    using is_always_equal = std::bool_constant<AlwaysEqual>;

    template <typename U>
    struct rebind {
        using other = test_allocator<U, Pocca, Pocma, Pocs, AlwaysEqual>;
    };

    int id;

    explicit test_allocator(int i = 0) noexcept : id{i} {}
    template <typename U>
    test_allocator(test_allocator<U, Pocca, Pocma, Pocs, AlwaysEqual> const& o) noexcept : id{o.id} {}

    [[nodiscard]] auto allocate(std::size_t n) -> T* {
        ++alloc_count;
        return static_cast<T*>(::operator new(n * sizeof(T)));
    }
    auto deallocate(T* p, std::size_t) noexcept -> void { ::operator delete(p); }
    [[nodiscard]] auto max_size() const noexcept -> std::size_t {
        return max_size_override != 0 ? max_size_override : std::numeric_limits<std::size_t>::max() / sizeof(T);
    }
    auto operator==(test_allocator const& rhs) const noexcept -> bool {
        if constexpr (AlwaysEqual) { return true; } else { return id == rhs.id; }
    }
    auto operator!=(test_allocator const& rhs) const noexcept -> bool { return !(*this == rhs); }
};

struct custom_alloc_base {
    static inline int construct_calls = 0;
    static inline int destroy_calls = 0;
    static inline int throw_after = -1;
    static auto reset(int limit = -1) noexcept -> void {
        construct_calls = 0;
        destroy_calls = 0;
        throw_after = limit;
    }
};

template <typename T, bool NothrowConstruct>
struct custom_construct_allocator : custom_alloc_base {
    using value_type = T;

    template <typename U>
    struct rebind {
        using other = custom_construct_allocator<U, NothrowConstruct>;
    };

    custom_construct_allocator() = default;
    template <typename U>
    custom_construct_allocator(custom_construct_allocator<U, NothrowConstruct> const&) noexcept {}

    [[nodiscard]] auto allocate(std::size_t n) -> T* { return static_cast<T*>(::operator new(n * sizeof(T))); }
    auto deallocate(T* p, std::size_t) noexcept -> void { ::operator delete(p); }

    template <typename U, typename... Args>
    auto construct(U* p, Args&&... args) noexcept(NothrowConstruct) -> void {
        ++construct_calls;
        if constexpr (!NothrowConstruct) {
            if (throw_after >= 0 && construct_calls == throw_after) {
                throw std::runtime_error("simulated construct throw");
            }
        }
        ::new (static_cast<void*>(p)) U(std::forward<Args>(args)...);
    }

    template <typename U>
    auto destroy(U* p) noexcept -> void {
        ++destroy_calls;
        p->~U();
    }

    auto operator==(custom_construct_allocator const&) const noexcept -> bool { return true; }
    auto operator!=(custom_construct_allocator const&) const noexcept -> bool { return false; }
};

struct throwing_type {
    static inline int throw_after = -1;
    static inline int copies = 0;
    int val;

    static auto reset(int limit = -1) noexcept -> void { throw_after = limit; copies = 0; }

    throwing_type(int v = 0) noexcept : val{v} {}
    throwing_type(throwing_type const& o) : val{o.val} {
        if (throw_after >= 0 && ++copies == throw_after) {
            throw std::runtime_error("simulated copy throw");
        }
    }
    auto operator=(throwing_type const& o) noexcept -> throwing_type& = default;
    ~throwing_type() = default;
};

struct non_assignable_source { int v; };
struct from_source_target {
    int v;
    explicit from_source_target(int x = 0) noexcept : v{x} {}
    explicit from_source_target(non_assignable_source const& s) noexcept : v{s.v} {}
};

struct alignas(64) overaligned_type { int val; };

struct strict_input_iterator {
    using iterator_category = std::input_iterator_tag;
    using value_type = int;
    using difference_type = std::ptrdiff_t;
    using pointer = int*;
    using reference = int&;

    int cur;
    explicit strict_input_iterator(int start) : cur{start} {}
    strict_input_iterator(strict_input_iterator const&) = delete;
    strict_input_iterator(strict_input_iterator&&) = default;

    auto operator*() const -> int { return cur; }
    auto operator++() -> strict_input_iterator& { ++cur; return *this; }
    auto operator==(strict_input_iterator const& o) const -> bool { return cur == o.cur; }
    auto operator!=(strict_input_iterator const& o) const -> bool { return cur != o.cur; }
};

struct throwing_input_iterator {
    using iterator_category = std::input_iterator_tag;
    using value_type = int;
    using difference_type = std::ptrdiff_t;
    using pointer = int*;
    using reference = int&;

    int cur;
    int throw_at;
    throwing_input_iterator(int start, int trigger) : cur{start}, throw_at{trigger} {}

    auto operator*() const -> int {
        if (cur == throw_at) { throw std::runtime_error("iterator threw"); }
        return cur;
    }
    auto operator++() -> throwing_input_iterator& { ++cur; return *this; }
    auto operator==(throwing_input_iterator const& o) const -> bool { return cur == o.cur; }
    auto operator!=(throwing_input_iterator const& o) const -> bool { return cur != o.cur; }
};

} // namespace

// ============================================================================
// 1. Construction, Observers, Alignment, Raw Blocks, and Sentinel Overflow
// ============================================================================

TEST_CASE("fam_vector construction, observers, and raw block lifecycle", "[fam_vector][init]") {
    lifecycle_tracker::reset();
    test_alloc_base::reset();
    using alloc_t = test_allocator<lifecycle_tracker>;

    SECTION("Default, allocator-only, count, fill, ilist, iterator, and from_range constructors") {
        fam_vector<lifecycle_tracker> def;
        REQUIRE(def.empty());
        REQUIRE(def.size() == 0);
        REQUIRE(def.capacity() == 0);
        REQUIRE(def.data() == nullptr);
        REQUIRE(def.max_size() > 0);

        fam_vector<lifecycle_tracker, alloc_t> with_alloc(alloc_t{9});
        REQUIRE(with_alloc.empty());
        REQUIRE(with_alloc.get_allocator().id == 9);

        fam_vector<lifecycle_tracker> zero_count(0);
        fam_vector<lifecycle_tracker> zero_fill(0, lifecycle_tracker{42});
        REQUIRE(zero_count.data() == nullptr);
        REQUIRE(zero_fill.data() == nullptr);
        REQUIRE(lifecycle_tracker::active == 0);

        fam_vector<lifecycle_tracker, alloc_t> counted(3, alloc_t{7});
        REQUIRE(counted.size() == 3);
        REQUIRE(counted.capacity() == 3);
        REQUIRE(counted.get_allocator().id == 7);
        REQUIRE(counted[0].id == 0);

        fam_vector<lifecycle_tracker, alloc_t> filled(2, lifecycle_tracker{11}, alloc_t{5});
        REQUIRE(filled.size() == 2);
        REQUIRE(filled[0].id == 11);
        REQUIRE(filled[1].id == 11);

        fam_vector<int> from_ilist{1, 2, 3, 4};
        REQUIRE(from_ilist.size() == 4);
        REQUIRE(from_ilist[3] == 4);

        std::vector<int> const empty_src;
        std::vector<int> const src{10, 20, 30};
        fam_vector<int> from_empty_fwd(empty_src.begin(), empty_src.end());
        fam_vector<int> from_fwd(src.begin(), src.end());
        fam_vector<int> from_input(strict_input_iterator{1}, strict_input_iterator{4});
        REQUIRE(from_empty_fwd.empty());
        REQUIRE(from_fwd == fam_vector<int>{10, 20, 30});
        REQUIRE(from_input == fam_vector<int>{1, 2, 3});

        fam_vector<int> from_sized(std::from_range, src);
        std::istringstream iss{"4 5 6"};
        fam_vector<int> from_unsized(std::from_range, std::views::istream<int>(iss));
        REQUIRE(from_sized == fam_vector<int>{10, 20, 30});
        REQUIRE(from_unsized == fam_vector<int>{4, 5, 6});
    }

    SECTION("max_size returns 0 when allocator max bytes fit within fam_block header") {
        test_alloc_base::max_size_override = 1;
        fam_vector<int, test_allocator<int>> v;
        REQUIRE(v.max_size() == 0);
        test_alloc_base::max_size_override = 0;
    }

    SECTION("Raw block adoption and release round-trip") {
        fam_vector<int> empty_v;
        REQUIRE(empty_v.release_raw_block() == nullptr);
        auto adopted_null = fam_vector<int>::adopt_raw_block(nullptr);
        REQUIRE(adopted_null.empty());
        REQUIRE(adopted_null.data() == nullptr);

        fam_vector<int> v{11, 22, 33};
        auto* raw = v.release_raw_block();
        REQUIRE(v.data() == nullptr);
        REQUIRE(v.size() == 0);
        REQUIRE(v.capacity() == 0);
        REQUIRE(raw->size == 3);
        REQUIRE(raw->capacity >= 3);
        REQUIRE(raw->data[0] == 11);

        auto adopted = fam_vector<int>::adopt_raw_block(raw);
        REQUIRE(adopted == fam_vector<int>{11, 22, 33});
    }

    SECTION("Over-aligned elements reside on requested boundary") {
        fam_vector<overaligned_type> v;
        v.emplace_back(42);
        v.emplace_back(99);
        REQUIRE(reinterpret_cast<std::uintptr_t>(&v[0]) % 64 == 0);
        REQUIRE(reinterpret_cast<std::uintptr_t>(&v[1]) % 64 == 0);
        REQUIRE(v[0].val == 42);
        REQUIRE(v[1].val == 99);
    }

    SECTION("16-bit inline-size sentinel overflow and underflow") {
        constexpr std::size_t max_inline = (1ULL << 16) - 2; // 65534
        fam_vector<std::byte> v(max_inline);
        REQUIRE(v.size() == max_inline);

        v.push_back(std::byte{0xAB}); // Crosses into size_sentinel (65535)
        REQUIRE(v.size() == max_inline + 1);
        v.push_back(std::byte{0xCD}); // 65536
        REQUIRE(v.size() == max_inline + 2);
        REQUIRE(v.back() == std::byte{0xCD});

        v.pop_back();
        v.pop_back(); // Drops back to inline tag
        REQUIRE(v.size() == max_inline);

        // Pre-reserved capacity verifies emplace_back_slow handles in-capacity overflow without reallocating
        fam_vector<std::byte> reserved;
        reserved.reserve(max_inline + 4);
        reserved.resize(max_inline);
        auto const* const base_ptr = reserved.data();
        reserved.push_back(std::byte{0x01}); // max_inline -> size_sentinel
        reserved.push_back(std::byte{0x02}); // size_sentinel -> size_sentinel + 1
        REQUIRE(reserved.data() == base_ptr);
        REQUIRE(reserved.size() == max_inline + 2);
        REQUIRE(reserved.back() == std::byte{0x02});
    }
}

// ============================================================================
// 2. Rule of Five and Allocator Propagation
// ============================================================================

TEST_CASE("fam_vector rule of five and allocator propagation", "[fam_vector][rule_of_five]") {
    lifecycle_tracker::reset();
    test_alloc_base::reset();

    using prop_alloc_t = test_allocator<lifecycle_tracker, true, true, true, false>;
    using prop_vec_t = fam_vector<lifecycle_tracker, prop_alloc_t>;
    using strict_alloc_t = test_allocator<int, false, false, false, false>;
    using strict_vec_t = fam_vector<int, strict_alloc_t>;
    using eq_alloc_t = test_allocator<int, false, false, false, true>;
    using eq_vec_t = fam_vector<int, eq_alloc_t>;

    prop_alloc_t const a1{1};
    prop_alloc_t const a2{2};

    SECTION("Copy and move constructors including allocator-extended paths") {
        prop_vec_t empty_src(a1);
        prop_vec_t empty_copy(empty_src);
        prop_vec_t empty_move(std::move(empty_src));
        REQUIRE(empty_copy.empty());
        REQUIRE(empty_move.empty());

        prop_vec_t src(3, lifecycle_tracker{5}, a1);
        lifecycle_tracker::copied = 0;
        prop_vec_t copied(src);
        REQUIRE(copied.size() == 3);
        REQUIRE(copied.data() != src.data());
        REQUIRE(lifecycle_tracker::copied == 3);

        prop_vec_t diff_copy(src, a2);
        REQUIRE(diff_copy.get_allocator() == a2);
        REQUIRE(diff_copy.data() != src.data());

        auto const* src_ptr = src.data();
        prop_vec_t moved(std::move(src));
        REQUIRE(moved.data() == src_ptr);
        REQUIRE(src.data() == nullptr);

        prop_vec_t equal_move(std::move(moved), prop_alloc_t{1});
        REQUIRE(equal_move.data() == src_ptr);

        lifecycle_tracker::moved = 0;
        prop_vec_t unequal_move(std::move(equal_move), a2);
        REQUIRE(unequal_move.get_allocator() == a2);
        REQUIRE(unequal_move.data() != src_ptr);
        REQUIRE(lifecycle_tracker::moved == 3);

        eq_vec_t eq_src(2, 7, eq_alloc_t{1});
        auto const* eq_ptr = eq_src.data();
        eq_vec_t eq_moved(std::move(eq_src), eq_alloc_t{99});
        REQUIRE(eq_moved.data() == eq_ptr);
    }

    SECTION("Copy and move assignment with self-assignment and propagation traits") {
        prop_vec_t v1(2, lifecycle_tracker{10}, a1);
        prop_vec_t v2(3, lifecycle_tracker{20}, a2);

        auto const* p1 = v1.data();
        v1 = v1;
        v1 = std::move(v1);
        REQUIRE(v1.data() == p1);
        REQUIRE(v1.size() == 2);

        v1 = v2;
        REQUIRE(v1.size() == 3);
        REQUIRE(v1[0].id == 20);
        REQUIRE(v1.get_allocator() == a2);

        v1.reserve(10);
        auto const* reused = v1.data();
        v1 = v2; // POCCA=true with equal allocators reuses buffer
        REQUIRE(v1.data() == reused);

        auto const* v2_ptr = v2.data();
        v1 = std::move(v2);
        REQUIRE(v1.data() == v2_ptr);
        REQUIRE(v2.data() == nullptr);

        strict_vec_t s1(2, 42, strict_alloc_t{1});
        strict_vec_t s2(3, 99, strict_alloc_t{2});
        strict_vec_t s3(2, 55, strict_alloc_t{1});

        s1 = s2; // POCCA=false retains allocator
        REQUIRE(s1.size() == 3);
        REQUIRE(s1[0] == 99);
        REQUIRE(s1.get_allocator().id == 1);

        auto const* s3_ptr = s3.data();
        s1 = std::move(s3); // POCMA=false with equal allocators steals
        REQUIRE(s1.data() == s3_ptr);

        auto const* s2_ptr = s2.data();
        s1 = std::move(s2); // POCMA=false with unequal allocators moves elements
        REQUIRE(s1.data() != s2_ptr);
        REQUIRE(s1.get_allocator().id == 1);
        REQUIRE(s1[0] == 99);
        REQUIRE(s2.empty());
    }

    SECTION("std::uses_allocator and std::make_obj_using_allocator") {
        using int_alloc_t = test_allocator<int>;
        using int_vec_t = fam_vector<int, int_alloc_t>;
        static_assert(std::uses_allocator_v<int_vec_t, int_alloc_t>);
        static_assert(!std::uses_allocator_v<int_vec_t, std::allocator<int>>);

        auto const alloc = int_alloc_t{42};
        auto def = std::make_obj_using_allocator<int_vec_t>(alloc);
        REQUIRE(def.empty());
        REQUIRE(def.get_allocator().id == 42);

        int_vec_t orig(3, 99, int_alloc_t{10});
        test_alloc_base::reset();
        auto copied = std::make_obj_using_allocator<int_vec_t>(alloc, orig);
        REQUIRE(copied.get_allocator().id == 42);
        REQUIRE(test_alloc_base::alloc_count == 1);

        test_alloc_base::reset();
        auto moved = std::make_obj_using_allocator<int_vec_t>(alloc, std::move(orig));
        REQUIRE(moved.get_allocator().id == 42);
        REQUIRE(test_alloc_base::alloc_count == 1);
    }

    SECTION("Member swap and ADL std::swap") {
        using int_prop_alloc_t = test_allocator<int, true, true, true, false>;
        fam_vector<int, int_prop_alloc_t> v1(2, 10, int_prop_alloc_t{1});
        fam_vector<int, int_prop_alloc_t> v2(3, 20, int_prop_alloc_t{2});
        auto const* p1 = v1.data();
        auto const* p2 = v2.data();
        v1.swap(v2);
        REQUIRE(v1.data() == p2);
        REQUIRE(v2.data() == p1);
        REQUIRE(v1.get_allocator().id == 2);
        REQUIRE(v2.get_allocator().id == 1);

        strict_vec_t s1(1, 1, strict_alloc_t{1});
        strict_vec_t s2(2, 2, strict_alloc_t{1});
        std::swap(s1, s2);
        REQUIRE(s1.size() == 2);
        REQUIRE(s2.size() == 1);
    }
}

// ============================================================================
// 3. Capacity, Resize, Element Access, and Iterators
// ============================================================================

TEST_CASE("fam_vector capacity, resize, and element access", "[fam_vector][capacity][access]") {
    SECTION("reserve, geometric growth, and all shrink_to_fit branches") {
        fam_vector<int> v;
        v.shrink_to_fit(); // size == capacity == 0
        REQUIRE(v.data() == nullptr);

        v.push_back(1); REQUIRE(v.capacity() == 1);
        v.push_back(2); REQUIRE(v.capacity() == 2);
        v.push_back(3); REQUIRE(v.capacity() == 4);
        v.push_back(4); REQUIRE(v.capacity() == 4);
        v.push_back(5); REQUIRE(v.capacity() == 8);

        auto const* ptr = v.data();
        v.reserve(4); // smaller: no-op
        REQUIRE(v.capacity() == 8);
        REQUIRE(v.data() == ptr);

        v.shrink_to_fit(); // 0 < size < capacity
        REQUIRE(v.size() == 5);
        REQUIRE(v.capacity() == 5);
        v.shrink_to_fit(); // size == capacity
        REQUIRE(v.capacity() == 5);

        v.clear();
        v.clear(); // clear on empty retains capacity
        REQUIRE(v.empty());
        REQUIRE(v.capacity() == 5);
        v.shrink_to_fit(); // size == 0 && capacity > 0
        REQUIRE(v.capacity() == 0);
        REQUIRE(v.data() == nullptr);
    }

    SECTION("resize(count) and resize(count, value) including aliasing") {
        fam_vector<int> v;
        v.resize(3);
        REQUIRE(v == fam_vector<int>{0, 0, 0});
        v.resize(3); // equal no-op
        REQUIRE(v.size() == 3);
        v.reserve(6);
        v.resize(5); // in-capacity grow
        REQUIRE(v.size() == 5);
        v.resize(2); // shrink
        REQUIRE(v.size() == 2);

        v.resize(2, 99); // equal no-op
        v.resize(4, 7);  // in-capacity grow with value
        REQUIRE(v == fam_vector<int>{0, 0, 7, 7});
        v.resize(1, 9);  // shrink
        REQUIRE(v == fam_vector<int>{0});

        auto const target = v.capacity() + 2;
        v.resize(target, v[0]); // realloc grow with self-alias
        REQUIRE(v.size() == target);
        REQUIRE(v.capacity() >= target);
        REQUIRE(v.back() == 0);

        v.resize(v.capacity() * 2, 42); // non-aliased realloc grow with value
        REQUIRE(v.back() == 42);
    }

    SECTION("Mutable and const element access, bounds checking, and iterators") {
        fam_vector<int> empty_v;
        REQUIRE(empty_v.begin() == empty_v.end());
        REQUIRE(empty_v.cbegin() == empty_v.cend());
        REQUIRE(empty_v.rbegin() == empty_v.rend());
        REQUIRE(empty_v.crbegin() == empty_v.crend());
        REQUIRE_THROWS_AS(empty_v.at(0), std::out_of_range);

        fam_vector<int> v{10, 20, 30};
        v.front() = 15;
        v.back() = 35;
        v.at(1) = 25;
        REQUIRE(v == fam_vector<int>{15, 25, 35});

        auto const& cv = v;
        REQUIRE(cv.data() == v.data());
        REQUIRE(cv[1] == 25);
        REQUIRE(cv.at(2) == 35);
        REQUIRE_THROWS_AS(cv.at(3), std::out_of_range);
        REQUIRE(cv.front() == 15);
        REQUIRE(cv.back() == 35);
        REQUIRE(std::distance(cv.begin(), cv.end()) == 3);
        REQUIRE(std::distance(cv.cbegin(), cv.cend()) == 3);

        std::vector<int> rev(v.rbegin(), v.rend());
        std::vector<int> crev(cv.crbegin(), cv.crend());
        REQUIRE(rev == std::vector<int>{35, 25, 15});
        REQUIRE(crev == rev);
    }
}

// ============================================================================
// 4. Modifiers, Aliasing, Move-Only Elements, and Iterator Edge Cases
// ============================================================================

TEST_CASE("fam_vector modifiers and edge cases", "[fam_vector][modifiers]") {
    SECTION("push_back, emplace_back, pop_back, and self-aliasing") {
        fam_vector<std::string> v;
        v.pop_back(); // empty no-op
        std::string const s = "hello_fam_vector_long_string_to_avoid_sso";
        v.push_back(s);
        v.push_back(v[0]); // self-alias across realloc (cap 1 -> 2)
        v.push_back(std::string{"world"});
        auto& ref = v.emplace_back("!");
        REQUIRE(&ref == &v.back());
        REQUIRE(v.size() == 4);
        REQUIRE(v[0] == s);
        REQUIRE(v[1] == s);
        v.pop_back();
        REQUIRE(v.size() == 3);
    }

    SECTION("emplace, insert (all overloads and elems_after branches), and append_range") {
        fam_vector<int> v;
        v.insert(v.begin(), 0, 99); // count == 0 on empty
        v.emplace(v.end(), 10);     // emplace at end
        v.emplace(v.begin(), 5);    // emplace triggers realloc + split relocate
        v.reserve(20);
        v.emplace(v.begin() + 1, 7); // in-place middle shift
        REQUIRE(v == fam_vector<int>{5, 7, 10});

        int const lv = 12;
        v.insert(v.end(), lv);             // T const&
        v.insert(v.end(), 14);             // T&&
        v.insert(v.begin(), 0, 1);         // fill count == 0
        v.insert(v.end(), 2, 20);          // fill elems_after == 0
        v.insert(v.begin() + 1, 1, 6);     // fill elems_after > count
        v.insert(v.end() - 1, 3, 30);      // fill elems_after <= count
        v.insert(v.begin(), 2, v.front()); // aliased fill
        REQUIRE(v.front() == 5);

        std::vector<int> empty_src;
        std::vector<int> one{99};
        std::vector<int> three{41, 42, 43};
        v.insert(v.begin(), empty_src.begin(), empty_src.end()); // range count == 0
        v.insert(v.end(), one.begin(), one.end());               // range elems_after == 0
        v.insert(v.begin() + 1, one.begin(), one.end());         // range elems_after > count
        v.insert(v.end() - 1, three.begin(), three.end());       // range elems_after <= count
        v.insert(v.begin() + 1, strict_input_iterator{1}, strict_input_iterator{3}); // triggers std::rotate
        v.insert(v.end(), strict_input_iterator{70}, strict_input_iterator{72});     // no rotate
        v.insert(v.end(), {80, 81});

        std::istringstream iss1{"82 83"};
        v.insert_range(v.end(), three);
        v.insert_range(v.end(), std::views::istream<int>(iss1));
        std::istringstream iss2{"84 85"};
        v.append_range(one);
        v.append_range(std::views::istream<int>(iss2));
        REQUIRE(v.back() == 85);

        // Force insert_fill_impl & insert_range_impl reallocation paths
        v.shrink_to_fit();
        v.insert(v.begin() + 2, 4, 111);
        v.shrink_to_fit();
        v.insert(v.begin() + 2, three.begin(), three.end());
        REQUIRE(v[2] == 41);
    }

    SECTION("assign overloads, buffer reuse, input iterators, and non-assignable fallback") {
        fam_vector<int> v;
        v.assign(4, 42); // realloc
        v.assign(6, 7);  // realloc
        auto const* buf = v.data();
        v.assign(2, 9);  // shrink in-place
        REQUIRE(v.data() == buf);
        v.assign(4, v[0]); // self-aliased in-place
        REQUIRE(v == fam_vector<int>{9, 9, 9, 9});
        v.assign(4, 1); // equal size
        v.assign(3, 2); // shrink

        std::vector<int> small{10, 20};
        std::vector<int> big{1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
        v.assign(small.begin(), small.end()); // shrink in-place
        v.assign(big.begin(), big.end());     // realloc
        buf = v.data();
        v.assign({100, 200, 300});            // ilist shrink in-place
        REQUIRE(v.data() == buf);
        v.assign_range(small);                // sized range shrink
        v.assign_range(big);                  // sized range grow in-place
        std::istringstream iss{"5 6"};
        v.assign_range(std::views::istream<int>(iss)); // unsized shrinking input range
        REQUIRE(v == fam_vector<int>{5, 6});

        v.assign(strict_input_iterator{1}, strict_input_iterator{2}); // early end shrink
        REQUIRE(v == fam_vector<int>{1});
        v.assign(strict_input_iterator{10}, strict_input_iterator{15}); // grow past end_ptr
        REQUIRE(v == fam_vector<int>{10, 11, 12, 13, 14});

        fam_vector<from_source_target> conv;
        conv.reserve(6);
        conv.emplace_back(0);
        std::vector<non_assignable_source> const srcs{{3}, {4}};
        conv.assign(srcs.begin(), srcs.end()); // hits assign_element fallback
        conv.insert(conv.begin() + 1, srcs.begin(), srcs.end());
        REQUIRE(conv.size() == 4);
        REQUIRE(conv[0].v == 3);
        REQUIRE(conv[1].v == 3);
        REQUIRE(conv[2].v == 4);
        REQUIRE(conv[3].v == 4);
    }

    SECTION("erase single and range edge cases") {
        fam_vector<int> empty_v;
        REQUIRE(empty_v.erase(empty_v.cbegin()) == empty_v.end());
        REQUIRE(empty_v.erase(empty_v.cbegin(), empty_v.cend()) == empty_v.end());

        fam_vector<int> v{1, 2, 3, 4, 5};
        REQUIRE(v.erase(v.cbegin() - 1) == v.end());
        REQUIRE(v.erase(v.cend()) == v.end());
        REQUIRE(v.erase(v.cbegin() + 2, v.cbegin() + 2) == v.begin() + 2);
        REQUIRE(v.erase(v.cend(), v.cend() + 1) == v.cend());

        REQUIRE(*v.erase(v.cbegin()) == 2);         // front
        REQUIRE(*v.erase(v.cbegin() + 1) == 4);     // middle
        REQUIRE(v.erase(v.cend() - 1) == v.end());  // back
        REQUIRE(v == fam_vector<int>{2, 4});

        v.assign({1, 2, 3, 4, 5});
        auto it = v.erase(v.cbegin() + 1, v.cbegin() + 4);
        REQUIRE(it == v.begin() + 1);
        REQUIRE(v == fam_vector<int>{1, 5});
        v.erase(v.cbegin(), v.cend() + 5); // clamp last > cend()
        REQUIRE(v.empty());
    }

    SECTION("Move-only elements") {
        fam_vector<std::unique_ptr<int>> v;
        v.emplace_back(std::make_unique<int>(1));
        v.reserve(4);
        v.emplace_back(std::make_unique<int>(3));
        v.insert(v.begin() + 1, std::make_unique<int>(2));
        REQUIRE(v.size() == 3);
        REQUIRE(*v[1] == 2);
        v.erase(v.begin() + 1);
        REQUIRE(v.size() == 2);
        REQUIRE(*v[1] == 3);
    }
}

// ============================================================================
// 5. Custom Allocator Construct/Destroy and Strong Exception Safety
// ============================================================================

TEST_CASE("fam_vector custom allocator construct/destroy and exception safety", "[fam_vector][exception_safety]") {
    SECTION("Nothrow custom construct and destroy routing") {
        custom_alloc_base::reset();
        using alloc_t = custom_construct_allocator<int, true>;
        fam_vector<int, alloc_t> d(3);
        fam_vector<int, alloc_t> f(3, 7);
        REQUIRE(custom_alloc_base::construct_calls == 6);
        d.push_back(1);
        d.reserve(8);
        auto copy = d;
        REQUIRE(copy.size() == 4);
        d.clear();
        REQUIRE(custom_alloc_base::destroy_calls > 0);
    }

    SECTION("Throwing custom construct triggers range_guard rollback") {
        using alloc_t = custom_construct_allocator<int, false>;
        custom_alloc_base::reset(-1);
        fam_vector<int, alloc_t> ok_def(3);
        fam_vector<int, alloc_t> ok_fill(3, 9);
        REQUIRE(ok_def.size() == 3);
        REQUIRE(ok_fill[2] == 9);

        custom_alloc_base::reset(2);
        REQUIRE_THROWS_AS((fam_vector<int, alloc_t>(4)), std::runtime_error);
        REQUIRE(custom_alloc_base::destroy_calls == 1);

        custom_alloc_base::reset(2);
        REQUIRE_THROWS_AS((fam_vector<int, alloc_t>(4, 7)), std::runtime_error);
        REQUIRE(custom_alloc_base::destroy_calls == 1);
    }

    SECTION("Throwing element copy rolls back cleanly across all growth paths") {
        throwing_type::reset(3);
        REQUIRE_THROWS_AS(fam_vector<throwing_type>(5, throwing_type{42}), std::runtime_error);

        fam_vector<throwing_type> v(2);
        v[0].val = 10;
        v[1].val = 20;
        auto const* orig_ptr = v.data();

        throwing_type::reset(1);
        REQUIRE_THROWS_AS(v.reserve(10), std::runtime_error);
        REQUIRE(v.data() == orig_ptr);
        REQUIRE(v.size() == 2);

        throwing_type::reset(2);
        REQUIRE_THROWS_AS(v.emplace_back(30), std::runtime_error);
        REQUIRE(v.size() == 2);

        // Expand to 4 elements, then test relocate_to_split_block first-half & second-half throws
        throwing_type::reset(-1);
        v.emplace_back(30);
        v.emplace_back(40);
        REQUIRE(v.size() == 4);
        REQUIRE(v.capacity() == 4);

        throwing_type::reset(2); // throws in first half [0, split_idx)
        REQUIRE_THROWS_AS(v.emplace(v.begin() + 2, 99), std::runtime_error);
        REQUIRE(v.size() == 4);

        throwing_type::reset(4); // throws in second half [split_idx, old_size)
        REQUIRE_THROWS_AS(v.emplace(v.begin() + 2, 99), std::runtime_error);
        REQUIRE(v.size() == 4);
    }

    SECTION("Input iterator throws in construct_from_input_range and assign") {
        REQUIRE_THROWS_AS(
            (fam_vector<int>(throwing_input_iterator{0, 2}, throwing_input_iterator{5, 2})),
            std::runtime_error
        );

        fam_vector<int> v{100, 200};
        REQUIRE_THROWS_AS(v.assign(throwing_input_iterator{0, 3}, throwing_input_iterator{5, 3}), std::runtime_error);
        v.clear();
        REQUIRE(v.empty());
    }
}

// ============================================================================
// 6. Non-Member Comparisons and Erase Algorithms
// ============================================================================

TEST_CASE("fam_vector non-member comparisons and erase algorithms", "[fam_vector][nonmember]") {
    fam_vector<int> a{1, 2, 3};
    fam_vector<int> b{1, 2, 3};
    fam_vector<int> c{1, 2, 4};
    fam_vector<int> d{1, 2};

    REQUIRE(a == b);
    REQUIRE(a != c);
    REQUIRE(a != d);
    REQUIRE(a < c);
    REQUIRE(c > a);
    REQUIRE(a <= b);
    REQUIRE(a >= b);
    REQUIRE((a <=> b) == std::strong_ordering::equal);
    REQUIRE((a <=> c) == std::strong_ordering::less);
    REQUIRE((c <=> a) == std::strong_ordering::greater);
    REQUIRE((d <=> a) == std::strong_ordering::less);

    fam_vector<int> v{1, 2, 3, 2, 4, 2};
    REQUIRE(vault::containers::erase(v, 2) == 3);
    REQUIRE(v == fam_vector<int>{1, 3, 4});
    REQUIRE(vault::containers::erase_if(v, [](int x) -> bool { return x % 2 != 0; }) == 2);
    REQUIRE(v == fam_vector<int>{4});
}
