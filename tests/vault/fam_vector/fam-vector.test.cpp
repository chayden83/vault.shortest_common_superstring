#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_template_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <vault/fam_vector/fam-vector.hpp>

using namespace vault::containers;

// ============================================================================
// Mock Objects for Semantic Verification
// ============================================================================

struct lifecycle_tracker {
    static inline std::size_t active_instances = 0;
    static inline std::size_t total_constructed = 0;
    static inline std::size_t total_destroyed = 0;
    static inline std::size_t total_copied = 0;
    static inline std::size_t total_moved = 0;
    
    int id;

    static auto reset() -> void {
        active_instances = 0;
        total_constructed = 0;
        total_destroyed = 0;
        total_copied = 0;
        total_moved = 0;
    }

    lifecycle_tracker() noexcept : id{0} {
        ++active_instances;
        ++total_constructed;
    }
    
    explicit lifecycle_tracker(int val) noexcept : id{val} {
        ++active_instances;
        ++total_constructed;
    }

    lifecycle_tracker(lifecycle_tracker const& other) noexcept : id{other.id} {
        ++active_instances;
        ++total_constructed;
        ++total_copied;
    }

    lifecycle_tracker(lifecycle_tracker&& other) noexcept : id{other.id} {
        other.id = -1; // Invalidate source to verify move semantics
        ++active_instances;
        ++total_constructed;
        ++total_moved;
    }

    ~lifecycle_tracker() {
        --active_instances;
        ++total_destroyed;
    }
    
    auto operator=(lifecycle_tracker const& other) -> lifecycle_tracker& {
        id = other.id;
        ++total_copied;
        return *this;
    }
    
    auto operator=(lifecycle_tracker&& other) noexcept -> lifecycle_tracker& {
        id = other.id;
        other.id = -1;
        ++total_moved;
        return *this;
    }
};

template <typename T>
struct stateful_allocator {
    using value_type = T;
    
    // Explicit propagation traits for thorough container testing
    using propagate_on_container_copy_assignment = std::true_type;
    using propagate_on_container_move_assignment = std::true_type;
    using propagate_on_container_swap = std::true_type;
    using is_always_equal = std::false_type;

    int state_id;

    stateful_allocator(int id = 0) noexcept : state_id{id} {}
    
    template <typename U>
    stateful_allocator(stateful_allocator<U> const& other) noexcept : state_id{other.state_id} {}

    [[nodiscard]] auto allocate(std::size_t n) -> T* {
        return static_cast<T*>(::operator new(n * sizeof(T)));
    }
    
    auto deallocate(T* p, std::size_t) noexcept -> void {
        ::operator delete(p);
    }
    
    auto operator==(stateful_allocator const& rhs) const noexcept -> bool {
        return state_id == rhs.state_id;
    }
    
    auto operator!=(stateful_allocator const& rhs) const noexcept -> bool {
        return state_id != rhs.state_id;
    }
};

struct throwing_type {
    static inline int throw_on_copy_count = -1;
    static inline int current_copies = 0;
    
    int val;
    throwing_type(int v = 0) : val{v} {}
    throwing_type(throwing_type const& o) : val{o.val} {
        if (++current_copies == throw_on_copy_count) {
            throw std::runtime_error("Simulated copy exception");
        }
    }
};

struct alignas(64) overaligned_type {
    std::size_t value;
};

// ============================================================================
// Initialization & Zero-State Edge Cases
// ============================================================================

TEST_CASE("fam_vector zero-state initialization", "[fam_vector][init][zero_bounds]") {
    lifecycle_tracker::reset();

    SECTION("Default constructor allocates no memory") {
        auto vec = fam_vector<lifecycle_tracker>{};
        REQUIRE(vec.empty());
        REQUIRE(vec.size() == 0);
        REQUIRE(vec.capacity() == 0);
        REQUIRE(vec.data() == nullptr);
        REQUIRE(lifecycle_tracker::active_instances == 0);
    }

    SECTION("Zero-count constructor allocates no memory") {
        auto vec = fam_vector<lifecycle_tracker>(0);
        REQUIRE(vec.empty());
        REQUIRE(vec.capacity() == 0);
        REQUIRE(vec.data() == nullptr);
        REQUIRE(lifecycle_tracker::active_instances == 0);
    }

    SECTION("Zero-count fill constructor allocates no memory") {
        auto const template_val = lifecycle_tracker{42};
        auto vec = fam_vector<lifecycle_tracker>(0, template_val);
        REQUIRE(vec.empty());
        REQUIRE(vec.capacity() == 0);
        REQUIRE(vec.data() == nullptr);
        REQUIRE(lifecycle_tracker::active_instances == 1); // Only the template_val exists
    }

    SECTION("Explicit allocator default constructor") {
        auto const alloc = stateful_allocator<int>{99};
        auto vec = fam_vector<int, stateful_allocator<int>>(alloc);
        REQUIRE(vec.empty());
        REQUIRE(vec.get_allocator() == alloc);
        REQUIRE(vec.get_allocator().state_id == 99);
    }
}

// ============================================================================
// Sized Constructors & Allocator Injection
// ============================================================================

TEST_CASE("fam_vector sized constructors", "[fam_vector][init][allocator]") {
    lifecycle_tracker::reset();
    using alloc_t = stateful_allocator<lifecycle_tracker>;
    auto const custom_alloc = alloc_t{77};

    SECTION("Count constructor with default allocator") {
        auto vec = fam_vector<lifecycle_tracker>(5);
        REQUIRE(vec.size() == 5);
        REQUIRE(vec.capacity() == 5);
        REQUIRE(lifecycle_tracker::active_instances == 5);
        for (std::size_t i = 0; i < 5; ++i) {
            REQUIRE(vec[i].id == 0);
        }
    }

    SECTION("Count constructor with explicit allocator") {
        auto vec = fam_vector<lifecycle_tracker, alloc_t>(3, custom_alloc);
        REQUIRE(vec.size() == 3);
        REQUIRE(vec.get_allocator() == custom_alloc);
        REQUIRE(lifecycle_tracker::active_instances == 3);
    }

    SECTION("Fill constructor with default allocator") {
        auto const val = lifecycle_tracker{88};
        auto vec = fam_vector<lifecycle_tracker>(4, val);
        REQUIRE(vec.size() == 4);
        REQUIRE(lifecycle_tracker::active_instances == 5); // 4 in vec + 1 template
        for (std::size_t i = 0; i < 4; ++i) {
            REQUIRE(vec[i].id == 88);
        }
    }

    SECTION("Fill constructor with explicit allocator") {
        auto const val = lifecycle_tracker{11};
        auto vec = fam_vector<lifecycle_tracker, alloc_t>(2, val, custom_alloc);
        REQUIRE(vec.size() == 2);
        REQUIRE(vec.get_allocator() == custom_alloc);
        REQUIRE(vec[0].id == 11);
        REQUIRE(vec[1].id == 11);
    }
}

// ============================================================================
// The Rule of Five (Copy/Move Constructors)
// ============================================================================

TEST_CASE("fam_vector copy and move constructors", "[fam_vector][rule_of_five][constructors]") {
    lifecycle_tracker::reset();
    using alloc_t = stateful_allocator<lifecycle_tracker>;
    using vec_t = fam_vector<lifecycle_tracker, alloc_t>;

    auto const a1 = alloc_t{1};
    auto const a2 = alloc_t{2};

    SECTION("Copy construct from empty") {
        auto const original = vec_t{a1};
        auto copied = vec_t{original};
        REQUIRE(copied.empty());
        REQUIRE(copied.capacity() == 0);
        REQUIRE(copied.data() == nullptr);
        // Note: stateful_allocator traits dictate select_on_container_copy_construction behavior.
        // For simplicity in the mock, it copies the allocator.
        REQUIRE(copied.get_allocator() == a1);
    }

    SECTION("Copy construct from populated") {
        auto original = vec_t(3, lifecycle_tracker{5}, a1);
        lifecycle_tracker::total_copied = 0;
        auto copied = vec_t{original};

        REQUIRE(copied.size() == 3);
        REQUIRE(copied.capacity() == 3);
        REQUIRE(copied.data() != original.data()); // Strict deep copy
        REQUIRE(copied[0].id == 5);
        REQUIRE(lifecycle_tracker::total_copied == 3);
    }

    SECTION("Copy construct with explicitly injected allocator") {
        auto original = vec_t(2, lifecycle_tracker{7}, a1);
        auto copied = vec_t{original, a2}; // Force different allocator

        REQUIRE(copied.size() == 2);
        REQUIRE(copied.get_allocator() == a2);
        REQUIRE(copied.data() != original.data());
    }

    SECTION("Move construct from empty") {
        auto original = vec_t{a1};
        auto moved = vec_t{std::move(original)};
        
        REQUIRE(moved.empty());
        REQUIRE(moved.get_allocator() == a1);
        REQUIRE(original.data() == nullptr);
    }

    SECTION("Move construct from populated") {
        auto original = vec_t(4, lifecycle_tracker{9}, a1);
        lifecycle_tracker::total_copied = 0;
        auto const* orig_ptr = original.data();

        auto moved = vec_t{std::move(original)};

        REQUIRE(moved.size() == 4);
        REQUIRE(moved.data() == orig_ptr); // Pointer stolen
        REQUIRE(original.data() == nullptr);
        REQUIRE(original.size() == 0);
        REQUIRE(lifecycle_tracker::total_copied == 0); // No allocations/copies occurred
    }

    SECTION("Move construct with unequal explicit allocator triggers deep copy") {
        auto original = vec_t(2, lifecycle_tracker{3}, a1);
        auto const* orig_ptr = original.data();
        
        auto moved = vec_t{std::move(original), a2}; // Allocators differ! Must allocate & move-construct.
        
        REQUIRE(moved.size() == 2);
        REQUIRE(moved.get_allocator() == a2);
        REQUIRE(moved.data() != orig_ptr); // Could not steal pointer
        REQUIRE(lifecycle_tracker::total_moved == 2); // Elements moved into new block
    }
}

// ============================================================================
// The Rule of Five (Copy/Move Assignment)
// ============================================================================

TEST_CASE("fam_vector copy and move assignment", "[fam_vector][rule_of_five][assignment]") {
    lifecycle_tracker::reset();
    using alloc_t = stateful_allocator<lifecycle_tracker>;
    using vec_t = fam_vector<lifecycle_tracker, alloc_t>;

    auto const a1 = alloc_t{1};
    auto const a2 = alloc_t{2};

    auto v1 = vec_t(2, lifecycle_tracker{10}, a1);
    auto v2 = vec_t(3, lifecycle_tracker{20}, a2);

    SECTION("Copy assignment normalizes sizes and propagates allocator") {
        v1 = v2;
        
        REQUIRE(v1.size() == 3);
        REQUIRE(v1[0].id == 20);
        // propagate_on_container_copy_assignment is true for our mock
        REQUIRE(v1.get_allocator() == a2); 
    }

    SECTION("Self-copy assignment is safe and a no-op") {
        auto const* orig_ptr = v1.data();
        v1 = v1; 
        
        REQUIRE(v1.size() == 2);
        REQUIRE(v1.data() == orig_ptr); // No reallocation occurred
        REQUIRE(v1[0].id == 10);
    }

    SECTION("Move assignment steals block and propagates allocator") {
        auto const* v2_ptr = v2.data();
        v1 = std::move(v2);
        
        REQUIRE(v1.size() == 3);
        REQUIRE(v1.data() == v2_ptr);
        REQUIRE(v1.get_allocator() == a2); // propagate_on_container_move_assignment is true
        
        REQUIRE(v2.data() == nullptr);
        REQUIRE(v2.size() == 0);
    }

    SECTION("Self-move assignment is safe and a no-op") {
        auto const* orig_ptr = v1.data();
        v1 = std::move(v1);
        
        REQUIRE(v1.size() == 2);
        REQUIRE(v1.data() == orig_ptr);
        REQUIRE(v1[0].id == 10);
    }
}

// ============================================================================
// Capacity and Geometric Growth
// ============================================================================

TEST_CASE("fam_vector capacity management", "[fam_vector][capacity]") {
    lifecycle_tracker::reset();
    using vec_t = fam_vector<lifecycle_tracker>;

    SECTION("reserve manages block size without altering active elements") {
        auto vec = vec_t(2, lifecycle_tracker{1});
        REQUIRE(vec.size() == 2);
        REQUIRE(vec.capacity() == 2);

        // Reserve larger capacity
        vec.reserve(10);
        REQUIRE(vec.size() == 2);
        REQUIRE(vec.capacity() == 10);
        REQUIRE(vec[0].id == 1);
        REQUIRE(vec[1].id == 1);

        // Reserve smaller capacity (should be a no-op)
        auto const* orig_data = vec.data();
        vec.reserve(5);
        REQUIRE(vec.size() == 2);
        REQUIRE(vec.capacity() == 10);
        REQUIRE(vec.data() == orig_data); // Verify no reallocation occurred
    }

    SECTION("shrink_to_fit perfectly bounds memory") {
        auto vec = vec_t{};
        vec.reserve(20);
        vec.push_back(lifecycle_tracker{99});
        
        REQUIRE(vec.size() == 1);
        REQUIRE(vec.capacity() == 20);

        vec.shrink_to_fit();
        REQUIRE(vec.size() == 1);
        REQUIRE(vec.capacity() == 1); // Shrunk to exact size
        REQUIRE(vec[0].id == 99);

        // Shrink an empty vector (deallocates completely)
        vec.pop_back();
        vec.shrink_to_fit();
        REQUIRE(vec.size() == 0);
        REQUIRE(vec.capacity() == 0);
        REQUIRE(vec.data() == nullptr);
    }
}

TEST_CASE("fam_vector exponential growth", "[fam_vector][capacity][growth]") {
    auto vec = fam_vector<int>{};

    SECTION("push_back geometric expansion (x2 factor)") {
        REQUIRE(vec.capacity() == 0);
        
        vec.push_back(1);
        REQUIRE(vec.capacity() == 1);
        
        vec.push_back(2);
        REQUIRE(vec.capacity() == 2);
        
        vec.push_back(3);
        REQUIRE(vec.capacity() == 4);
        
        vec.push_back(4);
        REQUIRE(vec.capacity() == 4);
        
        vec.push_back(5);
        REQUIRE(vec.capacity() == 8);
    }
}

// ============================================================================
// Modifiers (Insertion, Erasure, and Clearing)
// ============================================================================

TEST_CASE("fam_vector modifiers", "[fam_vector][modifiers]") {
    lifecycle_tracker::reset();
    using vec_t = fam_vector<lifecycle_tracker>;
    auto vec = vec_t{};

    SECTION("push_back and emplace_back semantics") {
        auto const lvalue = lifecycle_tracker{10};
        vec.push_back(lvalue); // copy
        REQUIRE(vec.back().id == 10);
        
        vec.push_back(lifecycle_tracker{20}); // move
        REQUIRE(vec.back().id == 20);
        
        vec.emplace_back(30); // perfect forwarding (explicit int constructor)
        REQUIRE(vec.back().id == 30);
        
        REQUIRE(vec.size() == 3);
        REQUIRE(lifecycle_tracker::active_instances == 3 + 1); // 3 in vec + 1 lvalue
    }

    SECTION("pop_back cleanly destroys tail") {
        vec.push_back(lifecycle_tracker{1});
        vec.push_back(lifecycle_tracker{2});
        REQUIRE(lifecycle_tracker::active_instances == 2);
        
        vec.pop_back();
        REQUIRE(vec.size() == 1);
        REQUIRE(vec.back().id == 1);
        REQUIRE(lifecycle_tracker::active_instances == 1); // Verify exact destruction
    }

    SECTION("clear destroys all elements but retains capacity") {
        vec.reserve(5);
        vec.push_back(lifecycle_tracker{1});
        vec.push_back(lifecycle_tracker{2});
        
        vec.clear();
        REQUIRE(vec.empty());
        REQUIRE(vec.capacity() == 5);
        REQUIRE(lifecycle_tracker::active_instances == 0);
    }

    SECTION("assign replaces contents and dynamically sizes") {
        auto source = std::vector<lifecycle_tracker>{};
        source.emplace_back(100);
        source.emplace_back(200);

        vec.push_back(lifecycle_tracker{1});
        vec.assign(source.begin(), source.end());
        
        REQUIRE(vec.size() == 2);
        REQUIRE(vec[0].id == 100);
        REQUIRE(vec[1].id == 200);
    }
}

TEST_CASE("fam_vector erasure mechanics", "[fam_vector][modifiers][erase]") {
    lifecycle_tracker::reset();
    auto vec = fam_vector<lifecycle_tracker>{};
    vec.push_back(lifecycle_tracker{10});
    vec.push_back(lifecycle_tracker{20});
    vec.push_back(lifecycle_tracker{30});

    SECTION("Erase single element from middle shifts left") {
        auto it = vec.erase(vec.cbegin() + 1);
        
        REQUIRE(vec.size() == 2);
        REQUIRE(vec[0].id == 10);
        REQUIRE(vec[1].id == 30); // 30 shifted into 20's old slot
        REQUIRE(it == vec.begin() + 1);
        REQUIRE(lifecycle_tracker::active_instances == 2);
    }

    SECTION("Erase from front") {
        auto it = vec.erase(vec.cbegin());
        REQUIRE(vec.size() == 2);
        REQUIRE(vec[0].id == 20);
        REQUIRE(it == vec.begin());
    }

    SECTION("Erase from back") {
        auto it = vec.erase(vec.cend() - 1);
        REQUIRE(vec.size() == 2);
        REQUIRE(vec.back().id == 20);
        REQUIRE(it == vec.end());
    }

    SECTION("Erase out of bounds returns end") {
        auto it = vec.erase(vec.cend() + 5);
        REQUIRE(it == vec.end());
        REQUIRE(vec.size() == 3); // Unmodified
    }
}

TEST_CASE("fam_vector swap semantics", "[fam_vector][modifiers][swap]") {
    using alloc_t = stateful_allocator<int>;
    auto v1 = fam_vector<int, alloc_t>(2, 10, alloc_t{1});
    auto v2 = fam_vector<int, alloc_t>(3, 20, alloc_t{2});

    auto const* p1 = v1.data();
    auto const* p2 = v2.data();

    v1.swap(v2);

    // Verify pointer swap
    REQUIRE(v1.data() == p2);
    REQUIRE(v2.data() == p1);
    
    // Verify size swap
    REQUIRE(v1.size() == 3);
    REQUIRE(v2.size() == 2);
    
    // Verify allocator swap (since propagate_on_container_swap is true)
    REQUIRE(v1.get_allocator().state_id == 2);
    REQUIRE(v2.get_allocator().state_id == 1);
}

// ============================================================================
// Exception Safety (Strong Guarantee Verification)
// ============================================================================

TEST_CASE("fam_vector strong exception guarantee", "[fam_vector][exception_safety]") {
    throwing_type::current_copies = 0;
    throwing_type::throw_on_copy_count = -1;

    SECTION("Constructor leak prevention") {
        throwing_type::current_copies = 0;
        throwing_type::throw_on_copy_count = 3; 

        // Attempting to construct 5 items. The 3rd copy constructor will throw.
        REQUIRE_THROWS_AS(fam_vector<throwing_type>(5, throwing_type{42}), std::runtime_error);
        // The test passes if no memory leaks are detected by the OS/sanitizers.
        // RAII block_guard handles deallocation of the block and the 2 successful objects.
    }

    SECTION("Reallocation rollback on throw") {
        auto vec = fam_vector<throwing_type>(2); // Succeeds, capacity is 2
        vec[0].val = 10;
        vec[1].val = 20;

        auto const* original_data_ptr = vec.data();
        auto const original_capacity = vec.capacity();

        // Force a reallocation that will throw on the first element copied over.
        throwing_type::current_copies = 0;
        throwing_type::throw_on_copy_count = 1;

        REQUIRE_THROWS_AS(vec.reserve(10), std::runtime_error);

        // Verify the vector remains completely unmodified (Strong Guarantee)
        REQUIRE(vec.size() == 2);
        REQUIRE(vec.capacity() == original_capacity);
        REQUIRE(vec.data() == original_data_ptr);
        REQUIRE(vec[0].val == 10);
        REQUIRE(vec[1].val == 20);
    }
}

// ============================================================================
// Iterator Compliance
// ============================================================================

TEST_CASE("fam_vector iterators and algorithm compatibility", "[fam_vector][iterators]") {
    auto vec = fam_vector<int>{};
    vec.push_back(1);
    vec.push_back(2);
    vec.push_back(3);

    SECTION("Forward iteration") {
        auto sum = 0;
        for (auto const& val : vec) {
            sum += val;
        }
        REQUIRE(sum == 6);
    }

    SECTION("Standard algorithm compatibility") {
        // Because data() returns contiguous pointers, standard algorithms naturally optimize
        auto it = std::find(vec.cbegin(), vec.cend(), 2);
        REQUIRE(it != vec.cend());
        REQUIRE(*it == 2);

        auto const count = std::count_if(vec.begin(), vec.end(), [](int v) -> bool { return v > 1; });
        REQUIRE(count == 2);
    }

    SECTION("Pointer distance strictly matches size") {
        auto const dist = std::distance(vec.cbegin(), vec.cend());
        REQUIRE(dist == 3);
        REQUIRE(static_cast<std::size_t>(dist) == vec.size());
    }
}

// ============================================================================
// Advanced Allocator Propagation Mocks
// ============================================================================

template <typename T>
struct strict_allocator {
    using value_type = T;
    
    // Explicitly prohibit propagation on copy and move assignments
    using propagate_on_container_copy_assignment = std::false_type;
    using propagate_on_container_move_assignment = std::false_type;
    using propagate_on_container_swap = std::false_type;
    using is_always_equal = std::false_type;

    int id;

    explicit strict_allocator(int i = 0) noexcept : id{i} {}
    template <typename U> strict_allocator(strict_allocator<U> const& o) noexcept : id{o.id} {}

    [[nodiscard]] auto allocate(std::size_t n) -> T* { return static_cast<T*>(::operator new(n * sizeof(T))); }
    auto deallocate(T* p, std::size_t) noexcept -> void { ::operator delete(p); }
    
    auto operator==(strict_allocator const& rhs) const noexcept -> bool { return id == rhs.id; }
    auto operator!=(strict_allocator const& rhs) const noexcept -> bool { return id != rhs.id; }
};

// ============================================================================
// Allocator Rejection & Strict Propagation Traits
// ============================================================================

TEST_CASE("fam_vector advanced allocator propagation", "[fam_vector][allocator][traits]") {
    using alloc_t = strict_allocator<int>;
    using vec_t = fam_vector<int, alloc_t>;

    auto const a1 = alloc_t{1};
    auto const a2 = alloc_t{2};

    SECTION("Copy assignment blocks allocator propagation") {
        auto v1 = vec_t(2, 42, a1);
        auto v2 = vec_t(3, 99, a2);

        // Standard dictates: if POC_copy is false, destination retains its allocator.
        // Elements are copied using the destination's existing allocator.
        v1 = v2;
        
        REQUIRE(v1.size() == 3);
        REQUIRE(v1[0] == 99);
        REQUIRE(v1.get_allocator() == a1); // Must NOT propagate a2
    }

    SECTION("Move assignment falls back to element-wise move when allocators differ and propagation is blocked") {
        auto v1 = vec_t(2, 10, a1);
        auto v2 = vec_t(3, 20, a2);
        
        auto const* v2_orig_data = v2.data();

        // Standard dictates: if POC_move is false and allocators are unequal,
        // the container cannot steal the pointer. It must allocate a new block
        // using its own allocator and move-assign the elements.
        v1 = std::move(v2);

        REQUIRE(v1.size() == 3);
        REQUIRE(v1[0] == 20);
        REQUIRE(v1.get_allocator() == a1); // Retains a1
        REQUIRE(v1.data() != v2_orig_data); // Could not steal pointer!
    }

    SECTION("Swap triggers UB or throws if POC_swap is false and allocators differ") {
        // Since we cannot safely swap unequal allocators without POC_swap == true,
        // we verify that the type trait strictly registers as false to the compiler.
        REQUIRE_FALSE(std::allocator_traits<alloc_t>::propagate_on_container_swap::value);
    }
}

// ============================================================================
// Element Access and Bounds
// ============================================================================

TEST_CASE("fam_vector element access edge cases", "[fam_vector][access]") {
    auto vec = fam_vector<int>{};

    SECTION("data() safely returns nullptr on empty and shrinks") {
        REQUIRE(vec.data() == nullptr);
        
        vec.reserve(5);
        REQUIRE(vec.data() != nullptr); // Header allocated, even if size is 0
        
        vec.shrink_to_fit(); 
        REQUIRE(vec.data() == nullptr); // Reverts to null when capacity drops to 0
    }

    SECTION("front() and back() references remain stable") {
        vec.push_back(10);
        vec.push_back(20);
        vec.push_back(30);

        int& front_ref = vec.front();
        int& back_ref = vec.back();
        
        REQUIRE(front_ref == 10);
        REQUIRE(back_ref == 30);
        
        // Mutating through references
        front_ref = 15;
        back_ref = 35;
        
        REQUIRE(vec[0] == 15);
        REQUIRE(vec[2] == 35);
    }

    SECTION("operator[] correctly proxies contiguous block") {
        for (int i = 0; i < 100; ++i) {
            vec.push_back(i);
        }
        for (int i = 0; i < 100; ++i) {
            REQUIRE(vec[i] == i);
        }
    }
}

// ============================================================================
// Reverse Iterators & Algorithm Compatibility
// ============================================================================

TEST_CASE("fam_vector reverse iteration", "[fam_vector][iterators][reverse]") {
    auto vec = fam_vector<int>{};
    vec.push_back(1);
    vec.push_back(2);
    vec.push_back(3);

    SECTION("std::make_reverse_iterator standard compatibility") {
        auto rbegin = std::make_reverse_iterator(vec.end());
        auto rend = std::make_reverse_iterator(vec.begin());
        
        REQUIRE(rbegin != rend);
        REQUIRE(*rbegin == 3);
        
        ++rbegin;
        REQUIRE(*rbegin == 2);
        
        ++rbegin;
        REQUIRE(*rbegin == 1);
        
        ++rbegin;
        REQUIRE(rbegin == rend);
    }
}

// ============================================================================
// Exception Safety (Assign Iterators)
// ============================================================================

struct throwing_input_iterator {
    using iterator_category = std::input_iterator_tag;
    using value_type = int;
    using difference_type = std::ptrdiff_t;
    using pointer = int*;
    using reference = int&;

    int current;
    int throw_at;

    throwing_input_iterator(int start, int trigger) : current{start}, throw_at{trigger} {}

    auto operator*() const -> int {
        if (current == throw_at) {
            throw std::runtime_error("Iterator threw during assign");
        }
        return current;
    }

    auto operator++() -> throwing_input_iterator& {
        ++current;
        return *this;
    }
    
    // Postfix ++ omitted for brevity, not required by standard assign loops
    
    auto operator==(throwing_input_iterator const& other) const -> bool { return current == other.current; }
    auto operator!=(throwing_input_iterator const& other) const -> bool { return current != other.current; }
};

TEST_CASE("fam_vector exception safety during assign", "[fam_vector][exception_safety][assign]") {
    auto vec = fam_vector<int>{};
    vec.push_back(100);
    vec.push_back(200);

    SECTION("Assign loop throws halfway through") {
        auto begin = throwing_input_iterator{0, 3}; // Throws when it reaches 3
        auto end = throwing_input_iterator{5, 3};

        REQUIRE_THROWS_AS(vec.assign(begin, end), std::runtime_error);

        // Basic Exception Guarantee (matching std::vector::assign): container remains valid and usable.
        vec.clear();
        REQUIRE(vec.empty());
    }
}

// ============================================================================
// Stress Testing (Geometric Growth Mathematics)
// ============================================================================

TEST_CASE("fam_vector geometric growth stress test", "[fam_vector][stress][capacity]") {
    auto vec = fam_vector<std::size_t>{};

    SECTION("Sustained push_back maintains power-of-two (or equivalent) bounds") {
        std::size_t const target_elements = 10000;
        
        for (std::size_t i = 0; i < target_elements; ++i) {
            vec.push_back(i);
        }
        
        REQUIRE(vec.size() == target_elements);
        
        // Since we start from 0 -> 1 -> 2 -> 4, capacity should be the next power of 2 >= 10000
        REQUIRE(vec.capacity() == 16384); 
        
        // Verify no memory corruption occurred during the ~14 reallocations
        for (std::size_t i = 0; i < target_elements; ++i) {
            REQUIRE(vec[i] == i);
        }
    }
}

// ============================================================================
// fam_vector: Missing Edge Cases and Const Correctness
// ============================================================================

TEST_CASE("fam_vector empty edge cases and const access", "[fam_vector][edge_cases][const]") {
    auto vec = fam_vector<int>{};

    SECTION("pop_back on empty vector is safe and a no-op") {
        REQUIRE(vec.empty());
        vec.pop_back(); // Should not crash or decrement size below 0
        REQUIRE(vec.size() == 0);
        REQUIRE(vec.empty());
    }

    SECTION("Const element access functions") {
        vec.push_back(10);
        vec.push_back(20);
        
        auto const& cvec = vec;
        
        // Const element access
        REQUIRE(cvec[0] == 10);
        REQUIRE(cvec[1] == 20);
        REQUIRE(cvec.front() == 10);
        REQUIRE(cvec.back() == 20);
        REQUIRE(cvec.data() != nullptr);
        
        // Const iterators
        REQUIRE(*cvec.begin() == 10);
        REQUIRE(*cvec.cbegin() == 10);
        REQUIRE(*(cvec.end() - 1) == 20);
        REQUIRE(*(cvec.cend() - 1) == 20);
    }
}

// A strict input iterator that deletes copy semantics, ensuring fam_vector::assign
// evaluates properly without relying on random access or forward iteration traits.
struct strict_input_iterator {
    using iterator_category = std::input_iterator_tag;
    using value_type = int;
    using difference_type = std::ptrdiff_t;
    using pointer = int*;
    using reference = int&;

    int current;

    explicit strict_input_iterator(int start) : current{start} {}
    strict_input_iterator(strict_input_iterator const&) = delete;
    strict_input_iterator(strict_input_iterator&&) = default;

    auto operator*() const -> int { return current; }
    auto operator++() -> strict_input_iterator& {
        ++current;
        return *this;
    }
    
    auto operator==(strict_input_iterator const& other) const -> bool { return current == other.current; }
    auto operator!=(strict_input_iterator const& other) const -> bool { return current != other.current; }
};

TEST_CASE("fam_vector assign with strict input iterators", "[fam_vector][assign][input_iterator]") {
    auto vec = fam_vector<int>{};
    vec.push_back(99);
    
    SECTION("assign processes single-pass input iterators correctly") {
        auto begin = strict_input_iterator{1};
        auto end = strict_input_iterator{4};
        
        vec.assign(std::move(begin), std::move(end));
        
        REQUIRE(vec.size() == 3);
        REQUIRE(vec[0] == 1);
        REQUIRE(vec[1] == 2);
        REQUIRE(vec[2] == 3);
    }
}

// ============================================================================
// fam_vector: Allocator-Aware Container (AAC) Conformance
// ============================================================================

namespace {
    // AAC Mock Allocator to verify std::uses_allocator routing
    struct aac_tracker_allocator_base {
        static inline int allocations_performed = 0;
    };

    template <typename T>
    struct aac_tracker_allocator : aac_tracker_allocator_base {
        using value_type = T;
        
        int id;

        aac_tracker_allocator(int i = 0) noexcept : id{i} {}
        template <typename U> 
        aac_tracker_allocator(aac_tracker_allocator<U> const& o) noexcept : id{o.id} {}

        [[nodiscard]] auto allocate(std::size_t n) -> T* {
            ++allocations_performed;
            return static_cast<T*>(::operator new(n * sizeof(T)));
        }
        
        auto deallocate(T* p, std::size_t) noexcept -> void {
            ::operator delete(p);
        }
        
        auto operator==(aac_tracker_allocator const& rhs) const noexcept -> bool { return id == rhs.id; }
        auto operator!=(aac_tracker_allocator const& rhs) const noexcept -> bool { return id != rhs.id; }
    };
} // namespace

TEST_CASE("fam_vector standard allocator-aware container requirements", "[fam_vector][allocator][aac]") {
    using alloc_t = aac_tracker_allocator<int>;
    using vec_t = vault::containers::fam_vector<int, alloc_t>;
    
    aac_tracker_allocator<int>::allocations_performed = 0;
    auto const alloc = alloc_t{42};

    SECTION("std::uses_allocator trait is automatically true via allocator_type alias") {
        static_assert(std::uses_allocator_v<vec_t, alloc_t>, "fam_vector must satisfy uses_allocator");
        static_assert(!std::uses_allocator_v<vec_t, std::allocator<int>>, "Must strictly match allocator types");
    }

    SECTION("Allocator-extended default constructor integrates with std::make_obj_using_allocator") {
        auto vec = std::make_obj_using_allocator<vec_t>(alloc);
        
        REQUIRE(vec.empty());
        REQUIRE(vec.get_allocator().id == 42);
    }

    SECTION("Allocator-extended copy constructor routes via standard traits") {
        auto original = vec_t(3, 99, alloc_t{10});
        aac_tracker_allocator<int>::allocations_performed = 0; // Reset tracking
        
        auto copied = std::make_obj_using_allocator<vec_t>(alloc, original);
        
        REQUIRE(copied.size() == 3);
        REQUIRE(copied[0] == 99);
        REQUIRE(copied.get_allocator().id == 42); // Must use injected allocator
        REQUIRE(aac_tracker_allocator<int>::allocations_performed == 1);
    }

    SECTION("Allocator-extended move constructor routes via standard traits") {
        auto original = vec_t(3, 99, alloc_t{10});
        aac_tracker_allocator<int>::allocations_performed = 0;
        
        // Because allocs differ (id 10 vs 42), std::make_obj_using_allocator forces a deep move via alloc.
        auto moved = std::make_obj_using_allocator<vec_t>(alloc, std::move(original));
        
        REQUIRE(moved.size() == 3);
        REQUIRE(moved.get_allocator().id == 42); 
        REQUIRE(aac_tracker_allocator<int>::allocations_performed == 1); // Deep allocation triggered
    }
}

// ============================================================================
// fam_vector: Supplemental Edge Cases
// ============================================================================

TEST_CASE("fam_vector supplemental edge cases", "[fam_vector][edge_cases]") {
    auto vec = vault::containers::fam_vector<int>{};

    SECTION("emplace_back returns a valid reference to the inserted element") {
        vec.reserve(3);
        
        int& ref1 = vec.emplace_back(10);
        REQUIRE(ref1 == 10);
        REQUIRE(&ref1 == &vec[0]);

        int& ref2 = vec.emplace_back(20);
        REQUIRE(ref2 == 20);
        REQUIRE(&ref2 == &vec[1]);
        
        // Mutate through the returned reference
        ref2 = 99;
        REQUIRE(vec.back() == 99);
    }

    SECTION("erase gracefully handles out-of-bounds iterators") {
        vec.push_back(1);
        vec.push_back(2);
        
        // Erasing end() should safely return end() without modifying the container
        auto it = vec.erase(vec.end());
        REQUIRE(it == vec.end());
        REQUIRE(vec.size() == 2);
        
        // Erasing cend() (const iterator)
        auto cit = vec.erase(vec.cend());
        REQUIRE(cit == vec.end());
        REQUIRE(vec.size() == 2);
    }
}

// ============================================================================
// fam_vector: Empty Assignments and ADL Swaps
// ============================================================================

TEST_CASE("fam_vector final edge cases", "[fam_vector][edge_cases]") {
    SECTION("assigning an empty range safely clears the container") {
        auto vec = vault::containers::fam_vector<int>{};
        vec.push_back(1);
        vec.push_back(2);
        
        auto const empty_source = std::vector<int>{};
        
        // Assign an empty range
        vec.assign(empty_source.begin(), empty_source.end());
        
        REQUIRE(vec.empty());
        REQUIRE(vec.size() == 0);
        REQUIRE(vec.capacity() >= 2); // Buffer is retained (matching std::vector::assign)
        REQUIRE(vec.data() != nullptr);
    }

    SECTION("std::swap correctly delegates to member swap via ADL / traits") {
        auto v1 = vault::containers::fam_vector<int>(2, 10);
        auto v2 = vault::containers::fam_vector<int>(3, 20);
        
        auto const* p1 = v1.data();
        auto const* p2 = v2.data();
        
        // Invoke standard swap
        std::swap(v1, v2);
        
        REQUIRE(v1.size() == 3);
        REQUIRE(v1.data() == p2);
        REQUIRE(v2.size() == 2);
        REQUIRE(v2.data() == p1);
    }
}

// ============================================================================
// fam_vector: Memory Alignment and Custom Construction Routing
// ============================================================================

struct alignas(64) over_aligned_type {
    int val;
};

TEST_CASE("fam_vector memory alignment", "[fam_vector][alignment]") {
    SECTION("Flexible array member correctly aligns over-aligned types") {
        auto vec = vault::containers::fam_vector<over_aligned_type>{};
        vec.emplace_back(42);
        vec.emplace_back(99);

        // Verify the elements physically reside on a 64-byte boundary
        auto const ptr_val0 = reinterpret_cast<std::uintptr_t>(&vec[0]);
        auto const ptr_val1 = reinterpret_cast<std::uintptr_t>(&vec[1]);

        REQUIRE(ptr_val0 % 64 == 0);
        REQUIRE(ptr_val1 % 64 == 0);
        REQUIRE(vec[0].val == 42);
        REQUIRE(vec[1].val == 99);
    }
}

template <typename T>
struct tracking_constructor_allocator {
    using value_type = T;
    
    static inline int construct_calls = 0;

    tracking_constructor_allocator() = default;
    template <typename U> tracking_constructor_allocator(tracking_constructor_allocator<U> const&) noexcept {}

    [[nodiscard]] auto allocate(std::size_t n) -> T* { return static_cast<T*>(::operator new(n * sizeof(T))); }
    auto deallocate(T* p, std::size_t) noexcept -> void { ::operator delete(p); }

    template <typename U, typename... Args>
    auto construct(U* p, Args&&... args) -> void {
        ++construct_calls;
        ::new (static_cast<void*>(p)) U(std::forward<Args>(args)...);
    }
    
    auto operator==(tracking_constructor_allocator const&) const noexcept -> bool { return true; }
    auto operator!=(tracking_constructor_allocator const&) const noexcept -> bool { return false; }
};

TEST_CASE("fam_vector construct interception", "[fam_vector][allocator][construct]") {
    tracking_constructor_allocator<int>::construct_calls = 0;
    
    SECTION("uses_allocator_construction_args correctly routes to allocator::construct") {
        auto vec = vault::containers::fam_vector<int, tracking_constructor_allocator<int>>{};
        vec.push_back(1);
        vec.emplace_back(2);
        
        // Both push_back and emplace_back must successfully route through our custom construct method
        REQUIRE(tracking_constructor_allocator<int>::construct_calls == 3);

        tracking_constructor_allocator<int>::construct_calls = 0;
        vec.reserve(10);
        REQUIRE(tracking_constructor_allocator<int>::construct_calls == 2);

        tracking_constructor_allocator<int>::construct_calls = 0;
        auto copy = vec;
        REQUIRE(tracking_constructor_allocator<int>::construct_calls == 2);
    }
}

// ============================================================================
// fam_vector: Explicit Block Ownership and Default Construction
// ============================================================================

TEST_CASE("fam_vector raw block lifecycle", "[fam_vector][lifecycle][raw_block]") {
    using vec_t = vault::containers::fam_vector<int>;

    SECTION("release_raw_block relinquishes ownership and leaves vector empty") {
        auto v1 = vec_t(3, 42);
        REQUIRE(v1.size() == 3);
        
        auto* raw_block = v1.release_raw_block();
        
        // v1 must be entirely empty and completely disowned
        REQUIRE(v1.data() == nullptr);
        REQUIRE(v1.size() == 0);
        REQUIRE(v1.capacity() == 0);
        
        // The raw block must retain the exact metadata and data
        REQUIRE(raw_block->size == 3);
        REQUIRE(raw_block->capacity >= 3);
        REQUIRE(raw_block->data[0] == 42);
        
        // Re-adopt to prevent a memory leak in the test
        auto v2 = vec_t::adopt_raw_block(raw_block);
        REQUIRE(v2.size() == 3);
        REQUIRE(v2[2] == 42);
    }
}

TEST_CASE("fam_vector size-only constructor", "[fam_vector][constructors][size]") {
    SECTION("Constructs container with default-inserted elements") {
        // Ints should be zero-initialized
        auto v = vault::containers::fam_vector<int>(5);
        
        REQUIRE(v.size() == 5);
        REQUIRE(v.capacity() >= 5);
        
        for (std::size_t i = 0; i < 5; ++i) {
            REQUIRE(v[i] == 0);
        }
    }
}

// ============================================================================
// fam_vector: Capacity Management and Clear Semantics
// ============================================================================

TEST_CASE("fam_vector capacity and clear semantics", "[fam_vector][capacity][modifiers]") {
    using vec_t = vault::containers::fam_vector<int>;

    SECTION("clear() destroys elements but retains capacity") {
        auto v = vec_t{};
        v.reserve(10);
        v.push_back(1);
        v.push_back(2);
        v.push_back(3);
        
        auto const initial_capacity = v.capacity();
        REQUIRE(initial_capacity >= 10);
        
        v.clear();
        
        // Size must drop to 0, but the block pointer and capacity must remain intact
        REQUIRE(v.size() == 0);
        REQUIRE(v.empty() == true);
        REQUIRE(v.capacity() == initial_capacity);
        REQUIRE(v.data() != nullptr);
    }

    SECTION("shrink_to_fit() correctly downsizes a populated vector") {
        auto v = vec_t{};
        v.reserve(20);
        v.push_back(99);
        v.push_back(100);
        v.push_back(101);
        
        REQUIRE(v.capacity() >= 20);
        
        v.shrink_to_fit();
        
        // Capacity should tightly bound to the current size
        REQUIRE(v.size() == 3);
        REQUIRE(v.capacity() == 3);
        REQUIRE(v[0] == 99);
        REQUIRE(v[1] == 100);
        REQUIRE(v[2] == 101);
    }
    
    SECTION("reserve() does nothing if requested capacity is smaller than current") {
        auto v = vec_t(5, 10);
        auto const cap = v.capacity();
        
        v.reserve(2); // Should be a no-op
        
        REQUIRE(v.size() == 5);
        REQUIRE(v.capacity() == cap);
    }
}

// ============================================================================
// fam_vector: Allocator-Extended Lifecycle Branches
// ============================================================================

template <typename T>
struct stateful_test_allocator {
    using value_type = T;
    using propagate_on_container_move_assignment = std::false_type;
    using is_always_equal = std::false_type;
    
    int id;
    explicit stateful_test_allocator(int i = 0) noexcept : id{i} {}
    template <typename U> stateful_test_allocator(stateful_test_allocator<U> const& o) noexcept : id{o.id} {}

    [[nodiscard]] auto allocate(std::size_t n) -> T* { return static_cast<T*>(::operator new(n * sizeof(T))); }
    auto deallocate(T* p, std::size_t) noexcept -> void { ::operator delete(p); }
    auto operator==(stateful_test_allocator const& rhs) const noexcept -> bool { return id == rhs.id; }
    auto operator!=(stateful_test_allocator const& rhs) const noexcept -> bool { return id != rhs.id; }
};

TEST_CASE("fam_vector allocator-extended copy and equal move", "[fam_vector][allocator][branches]") {
    using alloc_t = stateful_test_allocator<int>;
    using vec_t = vault::containers::fam_vector<int, alloc_t>;

    alloc_t const a1{1};
    alloc_t const a2{2};

    SECTION("Allocator-extended copy constructor uses the provided allocator") {
        auto source = vec_t(a1);
        source.push_back(42);
        
        // Copy using a different allocator
        auto dest = vec_t(source, a2);
        
        REQUIRE(dest.size() == 1);
        REQUIRE(dest[0] == 42);
        REQUIRE(dest.get_allocator() == a2);
    }

    SECTION("Allocator-extended move constructor with equal allocators executes O(1) branch") {
        auto source = vec_t(a1);
        source.push_back(99);
        auto const* original_data = source.data();
        
        // Move using an EQUAL allocator (same ID)
        alloc_t const a1_copy{1};
        auto dest = vec_t(std::move(source), a1_copy);
        
        REQUIRE(dest.size() == 1);
        REQUIRE(dest[0] == 99);
        REQUIRE(dest.get_allocator() == a1_copy);
        
        // Prove it was an O(1) pointer swap, not a deep copy
        REQUIRE(dest.data() == original_data);
    }
}

// ============================================================================
// fam_vector: Const-Correctness and Element Access
// ============================================================================

TEST_CASE("fam_vector element access", "[fam_vector][accessors][const]") {
    using vec_t = vault::containers::fam_vector<int>;
    auto mut_vec = vec_t(3, 7);
    mut_vec[1] = 8;
    mut_vec[2] = 9;

    vec_t const& const_vec = mut_vec;

    SECTION("Const accessors route correctly and prevent mutation") {
        REQUIRE(const_vec.front() == 7);
        REQUIRE(const_vec.back() == 9);
        REQUIRE(const_vec[1] == 8);
        
        // Pointer access verification
        REQUIRE(const_vec.data() == mut_vec.data());
        REQUIRE(const_vec.cbegin() == const_vec.begin());
    }
}

// ============================================================================
// fam_vector: Full std::vector Compatibility Tests
// ============================================================================

TEST_CASE("fam_vector std::vector compatibility - initializers and assignment", "[fam_vector][compat][assign]") {
    SECTION("initializer_list constructor and operator=") {
        fam_vector<int> v{1, 2, 3, 4};
        REQUIRE(v.size() == 4);
        REQUIRE(v[0] == 1);
        REQUIRE(v[3] == 4);

        v = {10, 20};
        REQUIRE(v.size() == 2);
        REQUIRE(v[0] == 10);
        REQUIRE(v[1] == 20);
    }

    SECTION("assign overloads: count+val, ilist, assign_range") {
        fam_vector<int> v;
        v.assign(3, 42);
        REQUIRE(v.size() == 3);
        REQUIRE(v[0] == 42);
        REQUIRE(v[2] == 42);

        v.assign({100, 200});
        REQUIRE(v.size() == 2);
        REQUIRE(v[0] == 100);
        REQUIRE(v[1] == 200);

        std::vector<int> src{7, 8, 9};
        v.assign_range(src);
        REQUIRE(v.size() == 3);
        REQUIRE(v[0] == 7);
        REQUIRE(v[2] == 9);
    }
}

TEST_CASE("fam_vector std::vector compatibility - bounds-checked at and reverse iterators", "[fam_vector][compat][access]") {
    SECTION("at() throws on out of range") {
        fam_vector<int> v{5, 6, 7};
        REQUIRE(v.at(0) == 5);
        REQUIRE(v.at(2) == 7);
        REQUIRE_THROWS_AS(v.at(3), std::out_of_range);

        fam_vector<int> const cv{8};
        REQUIRE(cv.at(0) == 8);
        REQUIRE_THROWS_AS(cv.at(1), std::out_of_range);
    }

    SECTION("rbegin, rend, crbegin, crend") {
        fam_vector<int> v{1, 2, 3};
        std::vector<int> backward;
        for (auto it = v.rbegin(); it != v.rend(); ++it) {
            backward.push_back(*it);
        }
        REQUIRE(backward == std::vector<int>{3, 2, 1});

        fam_vector<int> const cv{10, 20};
        REQUIRE(*cv.crbegin() == 20);
        REQUIRE(*(cv.crend() - 1) == 10);
    }
}

TEST_CASE("fam_vector std::vector compatibility - resize", "[fam_vector][compat][resize]") {
    lifecycle_tracker::reset();
    using vec_t = fam_vector<lifecycle_tracker>;

    SECTION("resize default constructed") {
        vec_t v;
        v.resize(3);
        REQUIRE(v.size() == 3);
        REQUIRE(lifecycle_tracker::active_instances == 3);

        v.resize(1);
        REQUIRE(v.size() == 1);
        REQUIRE(lifecycle_tracker::active_instances == 1);
    }

    SECTION("resize with value") {
        vec_t v;
        v.resize(2, lifecycle_tracker{99});
        REQUIRE(v.size() == 2);
        REQUIRE(v[0].id == 99);
        REQUIRE(v[1].id == 99);

        // Resize with element aliasing
        v.resize(4, v[0]);
        REQUIRE(v.size() == 4);
        REQUIRE(v[2].id == 99);
        REQUIRE(v[3].id == 99);
    }
}

TEST_CASE("fam_vector std::vector compatibility - emplace and insert", "[fam_vector][compat][insert]") {
    SECTION("emplace in middle") {
        fam_vector<int> v{1, 3};
        auto it = v.emplace(v.begin() + 1, 2);
        REQUIRE(it == v.begin() + 1);
        REQUIRE(v.size() == 3);
        REQUIRE(v[0] == 1);
        REQUIRE(v[1] == 2);
        REQUIRE(v[2] == 3);
    }

    SECTION("insert single value, rvalue, count, and ranges") {
        fam_vector<int> v{10, 40};

        v.insert(v.begin() + 1, 20);
        REQUIRE(v == fam_vector<int>{10, 20, 40});

        int val = 30;
        v.insert(v.begin() + 2, val);
        REQUIRE(v == fam_vector<int>{10, 20, 30, 40});

        v.insert(v.begin(), 2, 5);
        REQUIRE(v == fam_vector<int>{5, 5, 10, 20, 30, 40});

        std::vector<int> extra{1, 2};
        v.insert(v.begin(), extra.begin(), extra.end());
        REQUIRE(v[0] == 1);
        REQUIRE(v[1] == 2);

        v.insert(v.end(), {50, 60});
        REQUIRE(v.back() == 60);

        std::vector<int> range_src{70, 80};
        v.insert_range(v.end(), range_src);
        REQUIRE(v.back() == 80);

        std::vector<int> app_src{90, 100};
        v.append_range(app_src);
        REQUIRE(v.back() == 100);
    }
}

TEST_CASE("fam_vector std::vector compatibility - range erase", "[fam_vector][compat][erase]") {
    fam_vector<int> v{1, 2, 3, 4, 5};
    auto it = v.erase(v.begin() + 1, v.begin() + 4);
    REQUIRE(v.size() == 2);
    REQUIRE(v[0] == 1);
    REQUIRE(v[1] == 5);
    REQUIRE(it == v.begin() + 1);

    v.erase(v.begin(), v.end());
    REQUIRE(v.empty());
}

TEST_CASE("fam_vector std::vector compatibility - non-member operators and erase", "[fam_vector][compat][nonmember]") {
    fam_vector<int> a{1, 2, 3};
    fam_vector<int> b{1, 2, 3};
    fam_vector<int> c{1, 2, 4};

    REQUIRE(a == b);
    REQUIRE(a != c);
    REQUIRE(a < c);
    REQUIRE(c > a);
    REQUIRE(a <= b);
    REQUIRE((a <=> c) == std::strong_ordering::less);

    fam_vector<int> v{1, 2, 3, 2, 4, 2};
    auto removed = vault::containers::erase(v, 2);
    REQUIRE(removed == 3);
    REQUIRE(v == fam_vector<int>{1, 3, 4});

    auto removed_odd = vault::containers::erase_if(v, [](int x) -> bool { return x % 2 != 0; });
    REQUIRE(removed_odd == 2);
    REQUIRE(v == fam_vector<int>{4});
}

// ============================================================================
// fam_vector: Performance Optimization Regression Tests
// ============================================================================

TEST_CASE("fam_vector in-place buffer reuse in assign and operator=", "[fam_vector][perf][assign]") {
    fam_vector<int> v;
    v.reserve(10);
    v = {1, 2, 3, 4};
    auto const* orig_ptr = v.data();

    SECTION("assign(count, value) reuses existing buffer when capacity suffices") {
        v.assign(6, 42);
        REQUIRE(v.data() == orig_ptr);
        REQUIRE(v.size() == 6);
        REQUIRE(v[0] == 42);
        REQUIRE(v[5] == 42);

        v.assign(2, 7);
        REQUIRE(v.data() == orig_ptr);
        REQUIRE(v.size() == 2);
        REQUIRE(v[0] == 7);
        REQUIRE(v[1] == 7);
    }

    SECTION("assign(first, last) reuses existing buffer when capacity suffices") {
        std::vector<int> src{10, 20, 30, 40, 50};
        v.assign(src.begin(), src.end());
        REQUIRE(v.data() == orig_ptr);
        REQUIRE(v.size() == 5);
        REQUIRE(v[0] == 10);
        REQUIRE(v[4] == 50);
    }

    SECTION("copy operator= reuses existing buffer when capacity suffices") {
        fam_vector<int> src{9, 8, 7};
        v = src;
        REQUIRE(v.data() == orig_ptr);
        REQUIRE(v.size() == 3);
        REQUIRE(v == src);
    }
}

TEST_CASE("fam_vector move-only element support", "[fam_vector][move_only]") {
    fam_vector<std::unique_ptr<int>> v;
    v.emplace_back(std::make_unique<int>(1));
    v.emplace_back(std::make_unique<int>(2));
    v.reserve(8);
    v.emplace_back(std::make_unique<int>(4));
    v.insert(v.begin() + 2, std::make_unique<int>(3));

    REQUIRE(v.size() == 4);
    for (int i = 0; i < 4; ++i) {
        REQUIRE(*v[i] == i + 1);
    }

    v.erase(v.begin() + 1);
    REQUIRE(v.size() == 3);
    REQUIRE(*v[0] == 1);
    REQUIRE(*v[1] == 3);
    REQUIRE(*v[2] == 4);
}

TEST_CASE("fam_vector self-aliasing push_back across reallocation", "[fam_vector][aliasing]") {
    fam_vector<std::string> v;
    v.push_back("hello_fam_vector_long_string_to_avoid_sso");
    REQUIRE(v.size() == 1);
    REQUIRE(v.capacity() == 1);

    v.push_back(v[0]);
    REQUIRE(v.size() == 2);
    REQUIRE(v[0] == "hello_fam_vector_long_string_to_avoid_sso");
    REQUIRE(v[1] == "hello_fam_vector_long_string_to_avoid_sso");
}

TEST_CASE("fam_vector release_raw_block syncs inline size", "[fam_vector][raw_block][inline_size]") {
    fam_vector<int> v;
    v.push_back(11);
    v.push_back(22);
    v.push_back(33);

    auto* raw_block = v.release_raw_block();
    REQUIRE(raw_block != nullptr);
    REQUIRE(raw_block->size == 3);
    REQUIRE(raw_block->data[0] == 11);
    REQUIRE(raw_block->data[1] == 22);
    REQUIRE(raw_block->data[2] == 33);

    auto adopted = fam_vector<int>::adopt_raw_block(raw_block);
    REQUIRE(adopted.size() == 3);
    REQUIRE(adopted[0] == 11);
    REQUIRE(adopted[2] == 33);
}
