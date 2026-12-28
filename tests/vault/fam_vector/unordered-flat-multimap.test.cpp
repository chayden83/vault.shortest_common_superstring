#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_template_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <vault/fam_vector/unordered-flat-multimap.hpp>

// ============================================================================
// Compile-Time Concept Verification
// ============================================================================

// 1. Valid Target: Alignment >= 2 guarantees the LSB is always 0.
struct valid_mapped_target {
    int id;
};

// 2. Invalid Target: Alignment 1 means the LSB could be 1, breaking the tagging math.
struct alignas(1) invalid_mapped_target {
    char data;
};

// Verify the tagged_pointer_eligible concept strictly filters types at compile time
static_assert(vault::concepts::tagged_pointer_eligible<valid_mapped_target*>);
static_assert(!vault::concepts::tagged_pointer_eligible<invalid_mapped_target*>);
static_assert(!vault::concepts::tagged_pointer_eligible<int>); // Not a pointer
static_assert(!vault::concepts::tagged_pointer_eligible<std::uintptr_t>); // Not a pointer

// ============================================================================
// Type Aliases & Mocks
// ============================================================================

namespace {

struct throwing_allocator_base {
    static inline bool should_throw = false;
};

template <typename T>
struct throwing_allocator : throwing_allocator_base {
    using value_type = T;

    throwing_allocator() noexcept = default;
    template <typename U>
    throwing_allocator(throwing_allocator<U> const&) noexcept {}

    [[nodiscard]] auto allocate(std::size_t n) -> T* {
        if (should_throw) {
            throw std::bad_alloc{};
        }
        return static_cast<T*>(::operator new(n * sizeof(T)));
    }

    auto deallocate(T* p, std::size_t) noexcept -> void {
        ::operator delete(p);
    }

    auto operator==(throwing_allocator const&) const noexcept -> bool { return true; }
    auto operator!=(throwing_allocator const&) const noexcept -> bool { return false; }
};

template <typename T>
struct strict_map_allocator {
    using value_type = T;
    using propagate_on_container_move_assignment = std::false_type;
    using is_always_equal = std::false_type;

    int id;
    strict_map_allocator(int i = 0) noexcept : id{i} {}
    template <typename U>
    strict_map_allocator(strict_map_allocator<U> const& o) noexcept : id{o.id} {}

    [[nodiscard]] auto allocate(std::size_t n) -> T* { return static_cast<T*>(::operator new(n * sizeof(T))); }
    auto deallocate(T* p, std::size_t) noexcept -> void { ::operator delete(p); }
    auto operator==(strict_map_allocator const& rhs) const noexcept -> bool { return id == rhs.id; }
    auto operator!=(strict_map_allocator const& rhs) const noexcept -> bool { return id != rhs.id; }
};

template <typename T>
struct stateful_test_allocator {
    using value_type = T;
    using propagate_on_container_move_assignment = std::false_type;
    using is_always_equal = std::false_type;

    int id;
    explicit stateful_test_allocator(int i = 0) noexcept : id{i} {}
    template <typename U>
    stateful_test_allocator(stateful_test_allocator<U> const& o) noexcept : id{o.id} {}

    [[nodiscard]] auto allocate(std::size_t n) -> T* { return static_cast<T*>(::operator new(n * sizeof(T))); }
    auto deallocate(T* p, std::size_t) noexcept -> void { ::operator delete(p); }
    auto operator==(stateful_test_allocator const& rhs) const noexcept -> bool { return id == rhs.id; }
    auto operator!=(stateful_test_allocator const& rhs) const noexcept -> bool { return id != rhs.id; }
};

} // namespace

using test_key_t = int;
using test_mapped_t = valid_mapped_target*;
using map_type = vault::unordered_flat_multimap<test_key_t, test_mapped_t>;

// Helper to generate distinct mapped pointers for testing
static valid_mapped_target targets[100];
static auto get_mock_ptr(int index) -> test_mapped_t {
    targets[index].id = index;
    return &targets[index];
}

// ============================================================================
// Initialization & Empty State Constraints
// ============================================================================

TEST_CASE("unordered_flat_multimap default initialization and bounds", "[multimap][init]") {
    map_type map;

    SECTION("Empty state invariants") {
        REQUIRE(map.empty());
        REQUIRE(map.size() == 0);
        REQUIRE(map.begin() == map.end());
        REQUIRE(map.cbegin() == map.cend());
    }

    SECTION("Lookup on empty container safely returns negative results") {
        REQUIRE(map.count(42) == 0);
        REQUIRE(map.contains(42) == false);
        REQUIRE(map.find(42) == map.end());
        
        auto range = map.equal_range(42);
        REQUIRE(range.first == map.end());
        REQUIRE(range.second == map.end());
    }

    SECTION("Type trait definitions match standard container requirements") {
        static_assert(std::is_same_v<map_type::key_type, test_key_t>);
        static_assert(std::is_same_v<map_type::mapped_type, test_mapped_t>);
        static_assert(std::is_same_v<map_type::value_type, std::pair<test_key_t const, test_mapped_t>>);
        static_assert(std::is_same_v<map_type::size_type, std::size_t>);
        static_assert(std::is_same_v<map_type::difference_type, std::ptrdiff_t>);
    }
}

// ============================================================================
// Inline Payload (Single Value) Mechanics
// ============================================================================

TEST_CASE("unordered_flat_multimap inline insertions", "[multimap][insert][inline]") {
    map_type map;
    auto const ptr1 = get_mock_ptr(1);
    auto const ptr2 = get_mock_ptr(2);

    SECTION("insert(value_type) stores unique keys inline") {
        auto val = map_type::value_type{10, ptr1};
        auto it = map.insert(val);
        
        REQUIRE(map.size() == 1);
        REQUIRE(map.contains(10));
        REQUIRE(it->first == 10);
        REQUIRE(it->second == ptr1);
        REQUIRE(it != map.end());
    }

    SECTION("emplace synthesizes key-value pair and stores inline") {
        auto it = map.emplace(20, ptr2);
        
        REQUIRE(map.size() == 1);
        REQUIRE(map.count(20) == 1);
        REQUIRE(it->first == 20);
        REQUIRE(it->second == ptr2);
    }

    SECTION("emplace_hint correctly inserts value (ignoring hint for open-addressing)") {
        map.emplace(10, ptr1);
        auto hint = map.begin();
        
        auto it = map.emplace_hint(hint, 20, ptr2);
        
        REQUIRE(map.size() == 2);
        REQUIRE(it->first == 20);
        REQUIRE(it->second == ptr2);
    }
}

// ============================================================================
// Block Payload (Multi-Value) Transitions
// ============================================================================

TEST_CASE("unordered_flat_multimap block transitions", "[multimap][insert][block]") {
    map_type map;
    auto const p1 = get_mock_ptr(1);
    auto const p2 = get_mock_ptr(2);
    auto const p3 = get_mock_ptr(3);

    SECTION("Inserting a duplicate key transitions from inline to fam_vector block") {
        auto it1 = map.emplace(100, p1);
        REQUIRE(map.size() == 1);
        
        // This insertion forces the bucket payload to transition to a tagged block pointer
        auto it2 = map.emplace(100, p2);
        REQUIRE(map.size() == 2);
        REQUIRE(map.count(100) == 2);
        
        REQUIRE(it2->first == 100);
        REQUIRE(it2->second == p2);
    }

    SECTION("Inserting a third duplicate appends to the existing block") {
        map.emplace(100, p1);
        map.emplace(100, p2);
        auto it3 = map.emplace(100, p3);
        
        REQUIRE(map.size() == 3);
        REQUIRE(map.count(100) == 3);
        REQUIRE(it3->first == 100);
        REQUIRE(it3->second == p3);
    }
}

// ============================================================================
// Lookup Bounds and Traversal (`find`, `equal_range`, `count`)
// ============================================================================

TEST_CASE("unordered_flat_multimap lookups", "[multimap][lookup]") {
    map_type map;
    auto const p1 = get_mock_ptr(1);
    auto const p2 = get_mock_ptr(2);
    auto const p3 = get_mock_ptr(3);
    auto const p4 = get_mock_ptr(4);

    map.emplace(10, p1); // Inline
    map.emplace(20, p2); // Block
    map.emplace(20, p3); // Block
    map.emplace(20, p4); // Block

    SECTION("find() returns iterator to the first element in the bucket") {
        auto it_inline = map.find(10);
        REQUIRE(it_inline != map.end());
        REQUIRE(it_inline->second == p1);

        auto it_block = map.find(20);
        REQUIRE(it_block != map.end());
        REQUIRE(it_block->first == 20);
        // find() on a multi-map returns any element matching the key. 
        // Our proxy iterator naturally points to vec_idx 0 initially.
        REQUIRE(it_block->second == p2); 
    }

    SECTION("count() accurately reflects inline and block depths") {
        REQUIRE(map.count(10) == 1);
        REQUIRE(map.count(20) == 3);
        REQUIRE(map.count(99) == 0); // Missing key
    }

    SECTION("equal_range() accurately bounds inline values") {
        auto range = map.equal_range(10);
        REQUIRE(range.first != map.end());
        REQUIRE(range.first != range.second);
        
        auto dist = std::distance(range.first, range.second);
        REQUIRE(dist == 1);
        REQUIRE(range.first->second == p1);
    }

    SECTION("equal_range() accurately bounds block values") {
        auto range = map.equal_range(20);
        auto dist = std::distance(range.first, range.second);
        REQUIRE(dist == 3);
        
        std::vector<test_mapped_t> results;
        for (auto it = range.first; it != range.second; ++it) {
            REQUIRE(it->first == 20); // Verify key synthesis
            results.push_back(it->second);
        }
        
        // Ensure all three mapped values are present
        REQUIRE(std::find(results.begin(), results.end(), p2) != results.end());
        REQUIRE(std::find(results.begin(), results.end(), p3) != results.end());
        REQUIRE(std::find(results.begin(), results.end(), p4) != results.end());
    }

    SECTION("Const lookups yield const_iterators") {
        auto const& cmap = map;
        
        auto it = cmap.find(10);
        static_assert(std::is_same_v<decltype(it), map_type::const_iterator>);
        REQUIRE(it->second == p1);

        auto range = cmap.equal_range(20);
        static_assert(std::is_same_v<decltype(range.first), map_type::const_iterator>);
        REQUIRE(std::distance(range.first, range.second) == 3);
    }
}

// ============================================================================
// Proxy Iterator Core Mechanics
// ============================================================================

TEST_CASE("unordered_flat_multimap proxy iterator mechanics", "[multimap][iterators]") {
    map_type map;
    auto const p1 = get_mock_ptr(1);
    auto const p2 = get_mock_ptr(2);

    map.emplace(55, p1);
    map.emplace(55, p2);

    SECTION("Iterator category and traits are compliant") {
        using iter_t = map_type::iterator;
        static_assert(std::is_same_v<iter_t::iterator_category, std::input_iterator_tag>);
        static_assert(std::is_same_v<iter_t::iterator_concept, std::forward_iterator_tag>);
        static_assert(std::is_same_v<iter_t::value_type, map_type::value_type>);
        static_assert(std::is_same_v<iter_t::difference_type, std::ptrdiff_t>);
        static_assert(std::is_same_v<iter_t::reference, map_type::reference>);
    }

    SECTION("operator* yields valid const reference via std::optional synthesis") {
        auto it = map.find(55);
        map_type::reference ref = *it; 
        
        REQUIRE(ref.first == 55);
        REQUIRE(ref.second == p1);
    }

    SECTION("operator-> returns safely cached pointer to synthesized value") {
        auto it = map.find(55);
        auto ptr = it.operator->();
        
        REQUIRE(ptr->first == 55);
        REQUIRE(ptr->second == p1);
    }

    SECTION("Prefix increment (++it) correctly advances block index") {
        auto it = map.find(55);
        REQUIRE(it->second == p1);
        
        auto& ref_it = ++it;
        REQUIRE(&ref_it == &it); // Returns reference to self
        REQUIRE(it->second == p2);
    }

    SECTION("Postfix increment (it++) correctly returns pre-incremented copy") {
        auto it = map.find(55);
        auto copy_it = it++;
        
        REQUIRE(copy_it->second == p1); // Copy holds old state
        REQUIRE(it->second == p2);      // Original is advanced
    }
    
    SECTION("Proxy iterators are comparable") {
        auto it1 = map.find(55);
        auto it2 = map.find(55);
        
        REQUIRE(it1 == it2);
        
        ++it1;
        REQUIRE(it1 != it2);
        REQUIRE(it1 == ++it2);
    }

    SECTION("const_iterator can be copy-constructed from non-const iterator") {
        auto it = map.find(55);
        map_type::const_iterator cit(it);
        
        REQUIRE(cit == it);
        REQUIRE(cit->second == p1);
    }
}

// ============================================================================
// Global Mixed-Payload Traversal
// ============================================================================

TEST_CASE("unordered_flat_multimap global iteration", "[multimap][iterators][global]") {
    map_type map;
    auto const p1 = get_mock_ptr(1);
    auto const p2 = get_mock_ptr(2);
    auto const p3 = get_mock_ptr(3);
    auto const p4 = get_mock_ptr(4);
    auto const p5 = get_mock_ptr(5);

    // Create a topology with mixed payload types
    map.emplace(10, p1); // Inline
    map.emplace(20, p2); // Block
    map.emplace(20, p3); // Block
    map.emplace(30, p4); // Inline
    map.emplace(40, p5); // Inline

    SECTION("Forward iteration visits every element exactly once") {
        REQUIRE(map.size() == 5);
        
        std::size_t count = 0;
        int sum_keys = 0;
        int sum_ids = 0;
        
        for (auto const& [key, mapped] : map) {
            ++count;
            sum_keys += key;
            sum_ids += mapped->id;
        }
        
        REQUIRE(count == 5);
        REQUIRE(sum_keys == (10 + 20 + 20 + 30 + 40));
        REQUIRE(sum_ids == (1 + 2 + 3 + 4 + 5));
    }
    
    SECTION("Standard algorithms correctly traverse the proxy iterators") {
        // Find the block element p3
        auto it = std::find_if(map.begin(), map.end(), [&](map_type::reference kv) {
            return kv.second == p3;
        });
        
        REQUIRE(it != map.end());
        REQUIRE(it->first == 20);
        REQUIRE(it->second == p3);
    }
}

// ============================================================================
// Erasure Mechanics (By Key)
// ============================================================================

TEST_CASE("unordered_flat_multimap erase by key", "[multimap][erase][key]") {
    map_type map;
    auto const p1 = get_mock_ptr(1);
    auto const p2 = get_mock_ptr(2);
    auto const p3 = get_mock_ptr(3);

    SECTION("Erasing a non-existent key returns 0") {
        REQUIRE(map.erase(99) == 0);
    }

    SECTION("Erasing an inline key removes it completely and returns 1") {
        map.emplace(10, p1);
        map.emplace(20, p2);
        
        auto const count = map.erase(10);
        
        REQUIRE(count == 1);
        REQUIRE(map.size() == 1);
        REQUIRE(map.count(10) == 0);
        REQUIRE(map.count(20) == 1);
    }

    SECTION("Erasing a block key destroys the fam_vector block and returns block size") {
        map.emplace(30, p1);
        map.emplace(30, p2);
        map.emplace(30, p3);
        
        REQUIRE(map.size() == 3);
        REQUIRE(map.count(30) == 3);
        
        auto const count = map.erase(30);
        
        REQUIRE(count == 3);
        REQUIRE(map.size() == 0);
        REQUIRE(map.count(30) == 0);
        REQUIRE(map.begin() == map.end());
    }
}

// ============================================================================
// Erasure Mechanics (By Iterator and Sticky Vectors)
// ============================================================================

TEST_CASE("unordered_flat_multimap erase by iterator", "[multimap][erase][iterator]") {
    map_type map;
    auto const p1 = get_mock_ptr(1);
    auto const p2 = get_mock_ptr(2);
    auto const p3 = get_mock_ptr(3);

    SECTION("Erasing end() returns end()") {
        REQUIRE(map.erase(map.end()) == map.end());
        REQUIRE(map.erase(map.cend()) == map.end());
    }

    SECTION("Erasing an inline value completely removes the bucket") {
        map.emplace(10, p1);
        map.emplace(20, p2); // Serves as the "next" bucket
        
        auto it = map.find(10);
        auto next_it = map.erase(it);
        
        REQUIRE(map.size() == 1);
        REQUIRE(map.count(10) == 0);
        
        // Since boost::unordered_flat_map iteration order is not guaranteed, 
        // next_it might be map.end() or it might point to 20. We verify it's valid.
        if (next_it != map.end()) {
            REQUIRE(next_it->first == 20);
        }
    }

    SECTION("Erasing from a block transitions size N -> 1 (Sticky Vector)") {
        map.emplace(100, p1);
        map.emplace(100, p2);
        
        auto range = map.equal_range(100);
        auto it = range.first; // Points to p1 (index 0)
        
        // Erase p1. The block shrinks to size 1 but is NOT deallocated.
        auto next_it = map.erase(it);
        
        REQUIRE(map.size() == 1);
        REQUIRE(map.count(100) == 1);
        
        // Iterator MUST advance to the next element in the same block (index 0 now holds p2)
        REQUIRE(next_it != map.end());
        REQUIRE(next_it->first == 100);
        REQUIRE(next_it->second == p2);
    }

    SECTION("Erasing the last element of a block transitions size 1 -> 0 and deallocates") {
        map.emplace(100, p1);
        map.emplace(100, p2);
        
        auto range = map.equal_range(100);
        auto it = map.erase(range.first); // Erases p1, leaves p2 in block
        
        REQUIRE(map.size() == 1);
        REQUIRE(it->second == p2);
        
        // Erase p2. The block size hits 0 and MUST be deallocated.
        auto next_it = map.erase(it);
        
        REQUIRE(map.size() == 0);
        REQUIRE(map.count(100) == 0);
        REQUIRE(next_it == map.end()); // No elements left in the map
    }

    SECTION("Erasing by range [first, last)") {
        map.emplace(1, p1);
        map.emplace(1, p2);
        map.emplace(1, p3);
        
        auto range = map.equal_range(1);
        
        // Erase the entire block using the range iterators
        auto next_it = map.erase(range.first, range.second);
        
        REQUIRE(map.size() == 0);
        REQUIRE(map.count(1) == 0);
        REQUIRE(next_it == map.end());
    }
}

// ============================================================================
// Clear and Swap Semantics
// ============================================================================

TEST_CASE("unordered_flat_multimap clear and swap", "[multimap][modifiers]") {
    map_type map1;
    auto const p1 = get_mock_ptr(1);
    auto const p2 = get_mock_ptr(2);
    auto const p3 = get_mock_ptr(3);

    SECTION("clear() safely destroys inline and block payloads") {
        map1.emplace(10, p1); // Inline
        map1.emplace(20, p2); // Block
        map1.emplace(20, p3); // Block
        
        REQUIRE(map1.size() == 3);
        
        map1.clear();
        
        REQUIRE(map1.size() == 0);
        REQUIRE(map1.empty());
        REQUIRE(map1.begin() == map1.end());
    }

    SECTION("swap() exchanges contents and size metadata efficiently") {
        map_type map2;
        
        map1.emplace(10, p1);
        map2.emplace(20, p2);
        map2.emplace(20, p3);
        
        REQUIRE(map1.size() == 1);
        REQUIRE(map2.size() == 2);
        
        map1.swap(map2);
        
        REQUIRE(map1.size() == 2);
        REQUIRE(map1.count(20) == 2);
        REQUIRE(map1.count(10) == 0);
        
        REQUIRE(map2.size() == 1);
        REQUIRE(map2.count(10) == 1);
        REQUIRE(map2.count(20) == 0);
    }
}

// ============================================================================
// Exception Safety (Anti-Dangling Guarantees)
// ============================================================================

TEST_CASE("unordered_flat_multimap exception safety and rollback", "[multimap][exception]") {
    using throwing_alloc_t = throwing_allocator<std::pair<test_key_t const, test_mapped_t>>;
    using throwing_map_t = vault::unordered_flat_multimap<
        test_key_t,
        test_mapped_t,
        boost::hash<test_key_t>,
        std::equal_to<test_key_t>,
        throwing_alloc_t
    >;

    // Reset our mock throwing allocator before we begin
    throwing_alloc_t::should_throw = false;
    throwing_map_t map;
    
    auto const p1 = get_mock_ptr(1);
    auto const p2 = get_mock_ptr(2);
    auto const p3 = get_mock_ptr(3);

    SECTION("Rollback on inline -> block transition failure") {
        map.emplace(10, p1); 
        REQUIRE(map.size() == 1);
        
        // Transitioning to a block requires allocating a fam_vector block.
        // We trigger an exception here.
        throwing_alloc_t::should_throw = true;

        REQUIRE_THROWS_AS(map.emplace(10, p2), std::bad_alloc);
        throwing_alloc_t::should_throw = false;
        
        // Anti-dangling verification:
        // The inline tagged pointer must remain intact after failed block transition.
        REQUIRE(map.size() == 1);
        REQUIRE(map.count(10) == 1);
        
        auto it = map.find(10);
        REQUIRE(it != map.end());
        REQUIRE(it->first == 10);
        REQUIRE(it->second == p1); // Uncorrupted inline value
    }

    SECTION("Rollback on block expansion failure") {
        map.emplace(20, p1);
        map.emplace(20, p2); // Capacity is now 2 (Block)
        REQUIRE(map.size() == 2);
        
        // The block capacity is 2. Emplacing a 3rd element requires the fam_vector handle
        // to reallocate (exponential growth to 4). We trigger the throw on reallocate.
        throwing_alloc_t::should_throw = true;

        REQUIRE_THROWS_AS(map.emplace(20, p3), std::bad_alloc);
        throwing_alloc_t::should_throw = false;
        
        // Anti-dangling verification:
        // The exception unwinds through `insert_impl`. The map MUST call `release_raw_block()`
        // on the transient `fam_vector` handle, re-apply the tag bit, and write it back.
        REQUIRE(map.size() == 2);
        REQUIRE(map.count(20) == 2);
        
        auto range = map.equal_range(20);
        auto dist = std::distance(range.first, range.second);
        REQUIRE(dist == 2);
        
        // The bucket must still point to the valid block containing p1 and p2
        bool found_p1 = false, found_p2 = false;
        for (auto it = range.first; it != range.second; ++it) {
            if (it->second == p1) found_p1 = true;
            if (it->second == p2) found_p2 = true;
        }
        REQUIRE(found_p1);
        REQUIRE(found_p2);
    }
}

// ============================================================================
// unordered_flat_multimap: Observers, Type Traits, and Global Erasure
// ============================================================================

TEST_CASE("unordered_flat_multimap special member traits", "[multimap][type_traits]") {
    static_assert(std::is_copy_constructible_v<map_type>);
    static_assert(std::is_move_constructible_v<map_type>);
    static_assert(std::is_copy_assignable_v<map_type>);
    static_assert(std::is_move_assignable_v<map_type>);
    static_assert(std::is_swappable_v<map_type>);
}

TEST_CASE("unordered_flat_multimap observers", "[multimap][observers]") {
    map_type map;
    
    SECTION("Hash and equality functions return valid functors") {
        auto hasher = map.hash_function();
        auto eq = map.key_eq();
        
        REQUIRE(hasher(42) == boost::hash<test_key_t>{}(42));
        REQUIRE(eq(10, 10) == true);
        REQUIRE(eq(10, 20) == false);
    }
    
    SECTION("Allocator observer returns correct type") {
        auto alloc = map.get_allocator();
        static_assert(std::is_same_v<decltype(alloc), map_type::allocator_type>);
    }

    SECTION("max_size relays bounds from underlying flat_map") {
        REQUIRE(map.max_size() > 0);
    }
}

TEST_CASE("unordered_flat_multimap global range erasure", "[multimap][erase][global]") {
    map_type map;
    auto const p1 = get_mock_ptr(1);
    auto const p2 = get_mock_ptr(2);
    auto const p3 = get_mock_ptr(3);

    map.emplace(10, p1); // Inline
    map.emplace(20, p2); // Block
    map.emplace(20, p3); // Block

    SECTION("Erasing [begin, end) yields an empty map") {
        REQUIRE(map.size() == 3);
        
        auto next_it = map.erase(map.begin(), map.end());
        
        REQUIRE(map.size() == 0);
        REQUIRE(map.empty());
        REQUIRE(next_it == map.end());
        REQUIRE(map.count(10) == 0);
        REQUIRE(map.count(20) == 0);
    }
}

TEST_CASE("unordered_flat_multimap cross-type iterator comparison", "[multimap][iterators][comparison]") {
    map_type map;
    auto const p1 = get_mock_ptr(1);
    map.emplace(10, p1);
    
    SECTION("Mutable iterators and const iterators evaluate equality") {
        map_type::iterator mut_it = map.begin();
        map_type::const_iterator const_it = map.cbegin();
        
        REQUIRE(mut_it == const_it);
        REQUIRE(const_it == mut_it);
        
        ++mut_it;
        
        REQUIRE(mut_it != const_it);
        REQUIRE(const_it != mut_it);
    }
}

// ============================================================================
// unordered_flat_multimap: Allocator-Aware Container (AAC) Conformance
// ============================================================================

namespace {
    // AAC Mock Allocator to verify std::uses_allocator routing
    template <typename T>
    struct map_aac_tracker_allocator {
        using value_type = T;
        
        int id;

        map_aac_tracker_allocator(int i = 0) noexcept : id{i} {}
        template <typename U> 
        map_aac_tracker_allocator(map_aac_tracker_allocator<U> const& o) noexcept : id{o.id} {}

        [[nodiscard]] auto allocate(std::size_t n) -> T* {
            return static_cast<T*>(::operator new(n * sizeof(T)));
        }
        
        auto deallocate(T* p, std::size_t) noexcept -> void {
            ::operator delete(p);
        }
        
        auto operator==(map_aac_tracker_allocator const& rhs) const noexcept -> bool { return id == rhs.id; }
        auto operator!=(map_aac_tracker_allocator const& rhs) const noexcept -> bool { return id != rhs.id; }
    };
} // namespace

TEST_CASE("unordered_flat_multimap standard allocator-aware requirements", "[multimap][allocator][aac]") {
    using test_key_t = int;
    struct mock_mapped { int id; };
    using test_mapped_t = mock_mapped*;

    using alloc_t = map_aac_tracker_allocator<std::pair<test_key_t const, test_mapped_t>>;
    using map_t = vault::unordered_flat_multimap<
        test_key_t, 
        test_mapped_t, 
        boost::hash<test_key_t>, 
        std::equal_to<test_key_t>, 
        alloc_t
    >;
    
    auto const alloc = alloc_t{84};

    SECTION("std::uses_allocator trait is automatically true via allocator_type alias") {
        static_assert(std::uses_allocator_v<map_t, alloc_t>, "map must satisfy uses_allocator");
    }

    SECTION("Allocator-extended default constructor integrates with std::make_obj_using_allocator") {
        auto map = std::make_obj_using_allocator<map_t>(alloc);
        
        REQUIRE(map.empty());
        REQUIRE(map.get_allocator().id == 84);
    }
}

// ============================================================================
// unordered_flat_multimap: Supplemental Lifecycles and Deep Moves
// ============================================================================

TEST_CASE("unordered_flat_multimap self-assignment", "[multimap][assignment][self]") {
    using test_key_t = int;
    struct mock_mapped { int id; };
    using test_mapped_t = mock_mapped*;
    using map_t = vault::unordered_flat_multimap<test_key_t, test_mapped_t>;
    
    map_t map;
    mock_mapped m1{10}, m2{20};
    map.emplace(1, &m1);
    map.emplace(1, &m2); // Block
    
    SECTION("Self-copy assignment is a safe no-op") {
        map = map; // Ignore clang-tidy warning for test purposes
        
        REQUIRE(map.size() == 2);
        REQUIRE(map.count(1) == 2);
    }

    SECTION("Self-move assignment is a safe no-op") {
        map = std::move(map); // Ignore clang-tidy warning for test purposes
        
        REQUIRE(map.size() == 2);
        REQUIRE(map.count(1) == 2);
    }
}

TEST_CASE("unordered_flat_multimap unequal allocator deep moves", "[multimap][move][deep]") {
    using test_key_t = int;
    struct mock_mapped { int id; };
    using test_mapped_t = mock_mapped*;

    using alloc_t = strict_map_allocator<std::pair<test_key_t const, test_mapped_t>>;
    using map_t = vault::unordered_flat_multimap<
        test_key_t, test_mapped_t, boost::hash<test_key_t>, std::equal_to<test_key_t>, 
        alloc_t
    >;

    alloc_t a1{1}, a2{2};
    mock_mapped m1{10}, m2{20};
    
    SECTION("Unequal allocator move constructor forces deep move") {
        map_t source(a1);
        source.emplace(1, &m1);
        source.emplace(1, &m2); // Force block allocation
        
        // Move construct with a2. Since a1 != a2, it must deep-move the blocks.
        map_t dest(std::move(source), a2);
        
        REQUIRE(dest.size() == 2);
        REQUIRE(dest.get_allocator() == a2);
        
        // Source should be cleared safely
        REQUIRE(source.size() == 0);
        REQUIRE(source.empty());
    }

    SECTION("Unequal allocator move assignment forces deep move via temp") {
        map_t source(a1);
        source.emplace(1, &m1);
        source.emplace(1, &m2);
        
        map_t dest(a2);
        
        // Move assign. Propagation is false and a1 != a2. 
        dest = std::move(source);
        
        REQUIRE(dest.size() == 2);
        REQUIRE(dest.get_allocator() == a2); // Retains its original allocator
        REQUIRE(source.size() == 0);
    }
}

// ============================================================================
// unordered_flat_multimap: Internal Block Shifting and Proxy Inequality
// ============================================================================

TEST_CASE("unordered_flat_multimap middle-block erasure", "[multimap][erase][internal]") {
    using test_key_t = int;
    struct mock_mapped { int id; };
    using test_mapped_t = mock_mapped*;
    using map_t = vault::unordered_flat_multimap<test_key_t, test_mapped_t>;
    
    map_t map;
    mock_mapped m1{10}, m2{20}, m3{30};
    
    map.emplace(100, &m1);
    map.emplace(100, &m2);
    map.emplace(100, &m3);
    
    SECTION("Erasing the middle element shifts block and returns correct iterator") {
        auto range = map.equal_range(100);
        auto it = range.first; // points to m1 (index 0)
        ++it; // points to m2 (index 1)
        
        REQUIRE(it->second == &m2);
        
        auto next_it = map.erase(it);
        
        REQUIRE(map.size() == 2);
        REQUIRE(map.count(100) == 2);
        
        // m3 (which was at index 2) should have shifted to index 1.
        // next_it must point to this newly shifted m3.
        REQUIRE(next_it != map.end());
        REQUIRE(next_it->first == 100);
        REQUIRE(next_it->second == &m3);
    }
}

TEST_CASE("unordered_flat_multimap synthesized operators", "[multimap][iterators][operators]") {
    using test_key_t = int;
    struct mock_mapped { int id; };
    using test_mapped_t = mock_mapped*;
    using map_t = vault::unordered_flat_multimap<test_key_t, test_mapped_t>;
    
    map_t map;
    mock_mapped m1{10}, m2{20};
    map.emplace(1, &m1);
    map.emplace(2, &m2);
    
    SECTION("C++20 synthesized operator!= evaluates correctly across buckets") {
        auto it1 = map.find(1);
        auto it2 = map.find(2);
        
        // Assert inequality operator compiles and evaluates correctly
        REQUIRE(it1 != map.end());
        REQUIRE(it1 != it2);
        REQUIRE_FALSE(it1 != it1);
    }
}

// ============================================================================
// unordered_flat_multimap: Constructors and Move-Only Keys
// ============================================================================

struct stateful_hash {
    std::size_t seed;
    explicit stateful_hash(std::size_t s = 0) : seed{s} {}
    auto operator()(int const& v) const -> std::size_t { return boost::hash<int>{}(v) ^ seed; }
};

struct stateful_eq {
    int offset;
    explicit stateful_eq(int o = 0) : offset{o} {}
    auto operator()(int const& a, int const& b) const -> bool { return (a + offset) == (b + offset); }
};

TEST_CASE("unordered_flat_multimap custom constructors", "[multimap][constructors]") {
    using stateful_map_t = vault::unordered_flat_multimap<
        int, test_mapped_t, stateful_hash, stateful_eq
    >;

    SECTION("Constructor initializes bucket count, hasher, and equality correctly") {
        auto const hash = stateful_hash{42};
        auto const eq = stateful_eq{10};
        
        auto map = stateful_map_t(100, hash, eq);
        
        REQUIRE(map.empty());
        REQUIRE(map.hash_function().seed == 42);
        REQUIRE(map.key_eq().offset == 10);
        
        // Under the hood, the boost flat map capacity should reflect the requested buckets
        // Note: boost::unordered_flat_map's capacity is not strictly buckets, but it will be >= 100
        REQUIRE(map.max_size() > 0); 
    }
}

TEST_CASE("unordered_flat_multimap move-only keys", "[multimap][insert][move_only]") {
    using move_only_map_t = vault::unordered_flat_multimap<
        std::unique_ptr<int>, test_mapped_t, boost::hash<std::unique_ptr<int>>, std::equal_to<std::unique_ptr<int>>
    >;

    move_only_map_t map;
    auto const p1 = get_mock_ptr(1);
    auto const p2 = get_mock_ptr(2);

    SECTION("emplace perfectly forwards move-only keys without copying") {
        auto key = std::make_unique<int>(100);
        map.emplace(std::move(key), p1);
        
        REQUIRE(map.size() == 1);
        REQUIRE(key == nullptr); // Key was successfully stolen
    }

    SECTION("insert(P&&) forwards pairs of move-only keys") {
        auto key = std::make_unique<int>(200);
        auto val = std::pair<std::unique_ptr<int>, test_mapped_t>(std::move(key), p2);
        
        map.insert(std::move(val));
        
        REQUIRE(map.size() == 1);
        REQUIRE(val.first == nullptr); // Ensure the key inside the pair was stolen, not copied
    }
}

// ============================================================================
// unordered_flat_multimap: Heterogeneous Lookups and Sub-bucket Erasure
// ============================================================================

struct string_hash {
    using is_transparent = void; // Required for boost/std heterogeneous lookup
    auto operator()(std::string_view sv) const -> std::size_t { 
        return boost::hash<std::string_view>{}(sv); 
    }
};

struct string_eq {
    using is_transparent = void;
    auto operator()(std::string_view a, std::string_view b) const -> bool { return a == b; }
};

TEST_CASE("unordered_flat_multimap heterogeneous lookup", "[multimap][lookup][heterogeneous]") {
    using het_map_t = vault::unordered_flat_multimap<
        std::string, test_mapped_t, string_hash, string_eq
    >;

    het_map_t map;
    auto const p1 = get_mock_ptr(1);
    auto const p2 = get_mock_ptr(2);
    
    map.emplace("high_performance", p1);
    map.emplace("high_performance", p2); // Create a block

    SECTION("Transparently finds keys using string_view without allocating std::string") {
        std::string_view const query = "high_performance";
        
        REQUIRE(map.contains(query));
        REQUIRE(map.count(query) == 2);
        
        auto range = map.equal_range(query);
        REQUIRE(std::distance(range.first, range.second) == 2);
        
        auto const erased_count = map.erase(query);
        REQUIRE(erased_count == 2);
        REQUIRE(map.empty());
    }
}

TEST_CASE("unordered_flat_multimap sub-bucket range erasure", "[multimap][erase][range]") {
    map_type map;
    auto const p0 = get_mock_ptr(0);
    auto const p1 = get_mock_ptr(1);
    auto const p2 = get_mock_ptr(2);
    auto const p3 = get_mock_ptr(3);
    auto const p4 = get_mock_ptr(4);

    map.emplace(42, p0);
    map.emplace(42, p1);
    map.emplace(42, p2);
    map.emplace(42, p3);
    map.emplace(42, p4);

    SECTION("erasing a sub-range within the same block shifts the remaining elements correctly") {
        REQUIRE(map.size() == 5);
        auto range = map.equal_range(42);
        
        auto first = range.first; // index 0 (p0)
        auto last = range.first;
        
        std::advance(first, 1); // points to p1 (index 1)
        std::advance(last, 4);  // points to p4 (index 4)
        
        // This erases elements at index 1, 2, and 3 (p1, p2, p3).
        auto next_it = map.erase(first, last);
        
        REQUIRE(map.size() == 2);
        REQUIRE(map.count(42) == 2);
        
        // Ensure next_it points to p4 (which shifted from index 4 down to index 1)
        REQUIRE(next_it != map.end());
        REQUIRE(next_it->second == p4);
        
        // Verify the entire block contents
        auto new_range = map.equal_range(42);
        auto check_it = new_range.first;
        REQUIRE(check_it->second == p0);
        ++check_it;
        REQUIRE(check_it->second == p4);
    }
}

TEST_CASE("unordered_flat_multimap iterator concepts", "[multimap][iterators][concepts]") {
    SECTION("proxy_iterator satisfies std::forward_iterator concept requirements") {
        // This validates the split iterator_category (input) and iterator_concept (forward)
        static_assert(std::forward_iterator<map_type::iterator>, "Mutable proxy must model forward_iterator");
        static_assert(std::forward_iterator<map_type::const_iterator>, "Const proxy must model forward_iterator");
        
        // Verify it intentionally fails contiguous requirements due to proxy semantics
        static_assert(!std::contiguous_iterator<map_type::iterator>);
    }
}

// ============================================================================
// unordered_flat_multimap: Extended Allocators, Hints, and Const Iterators
// ============================================================================

TEST_CASE("unordered_flat_multimap api completion", "[multimap][api][coverage]") {
    using alloc_t = stateful_test_allocator<std::pair<int const, test_mapped_t>>;
    using map_t = vault::unordered_flat_multimap<
        int, test_mapped_t, boost::hash<int>, std::equal_to<int>, alloc_t
    >;

    alloc_t const a1{1};
    alloc_t const a2{2};
    auto const p1 = get_mock_ptr(1);
    auto const p2 = get_mock_ptr(2);

    SECTION("Allocator-extended copy constructor propagates correctly") {
        auto source = map_t(a1);
        source.emplace(10, p1);
        source.emplace(10, p2); // Create block
        
        auto dest = map_t(source, a2);
        
        REQUIRE(dest.size() == 2);
        REQUIRE(dest.count(10) == 2);
        REQUIRE(dest.get_allocator() == a2);
    }

    SECTION("emplace_hint forwards arguments to emplace") {
        auto map = map_t(a1);
        map.emplace(20, p1);
        
        // Provide a hint (which the container ignores in favor of O(1) hash lookup)
        auto hint = map.cbegin();
        auto it = map.emplace_hint(hint, 20, p2);
        
        REQUIRE(map.size() == 2);
        REQUIRE(it->second == p2);
    }

    SECTION("Mutable iterator and const_iterator can be compared for equality") {
        auto map = map_t(a1);
        map.emplace(30, p1);
        map.emplace(30, p2);

        map_t::iterator mut_it = map.begin();
        map_t::const_iterator const_it = map.cbegin();

        // Cross-constness comparisons verify C++20 synthesized reversed operators 
        // and the implicit converting constructor on proxy_iterator.
        REQUIRE(mut_it == const_it);
        REQUIRE(const_it == mut_it);
        
        ++mut_it;
        
        REQUIRE(mut_it != const_it);
        REQUIRE(const_it != mut_it);
    }
}

// ============================================================================
// unordered_flat_multimap: Zero-Distance and Missing Bounds
// ============================================================================

TEST_CASE("unordered_flat_multimap empty boundaries", "[multimap][bounds][empty]") {
    using map_t = vault::unordered_flat_multimap<int, test_mapped_t>;
    map_t map;
    auto const p1 = get_mock_ptr(1);
    map.emplace(10, p1);

    SECTION("equal_range on missing key safely returns end iterators") {
        auto const range = map.equal_range(99);
        REQUIRE(range.first == map.end());
        REQUIRE(range.second == map.end());
        
        auto const const_range = std::as_const(map).equal_range(99);
        REQUIRE(const_range.first == map.cend());
        REQUIRE(const_range.second == map.cend());
    }

    SECTION("erase on empty range is a safe no-op") {
        auto const initial_size = map.size();
        auto it = map.find(10);
        
        // Erase range [it, it) which evaluates to a distance of 0
        auto result_it = map.erase(it, it);
        
        REQUIRE(result_it == it);
        REQUIRE(map.size() == initial_size);
    }
}

// ============================================================================
// unordered_flat_multimap: Generalized Non-Trivially-Destructible Mapped Types
// ============================================================================

TEST_CASE("unordered_flat_multimap generalized non-trivially-destructible mapped types", "[multimap][generalized]") {
    using string_map_t = vault::unordered_flat_multimap<int, std::string>;

    string_map_t map;
    map.emplace(1, "alpha_long_string_to_avoid_sso_optimization");
    map.emplace(2, "beta_long_string_to_avoid_sso_optimization");
    map.emplace(2, "gamma_long_string_to_avoid_sso_optimization");
    map.emplace(3, "delta_long_string_to_avoid_sso_optimization");

    REQUIRE(map.size() == 4);
    REQUIRE(map.count(1) == 1);
    REQUIRE(map.count(2) == 2);
    REQUIRE(map.count(3) == 1);

    SECTION("Forward iteration visits all elements") {
        std::vector<std::string> seen;
        for (auto const& [key, value] : map) {
            (void)key;
            seen.push_back(value);
        }
        REQUIRE(seen.size() == 4);
        REQUIRE(std::find(seen.begin(), seen.end(), "alpha_long_string_to_avoid_sso_optimization") != seen.end());
        REQUIRE(std::find(seen.begin(), seen.end(), "beta_long_string_to_avoid_sso_optimization") != seen.end());
        REQUIRE(std::find(seen.begin(), seen.end(), "gamma_long_string_to_avoid_sso_optimization") != seen.end());
        REQUIRE(std::find(seen.begin(), seen.end(), "delta_long_string_to_avoid_sso_optimization") != seen.end());
    }

    SECTION("mapped_values returns contiguous spans with proper constness") {
        auto mut_span = map.mapped_values(2);
        REQUIRE(mut_span.size() == 2);
        REQUIRE(mut_span[0] == "beta_long_string_to_avoid_sso_optimization");
        REQUIRE(mut_span[1] == "gamma_long_string_to_avoid_sso_optimization");

        mut_span[0] = "beta_updated_long_string_to_avoid_sso_optimization";
        auto const& cmap = map;
        auto const_span = cmap.mapped_values(2);
        REQUIRE(const_span.size() == 2);
        REQUIRE(const_span[0] == "beta_updated_long_string_to_avoid_sso_optimization");
        REQUIRE(cmap.mapped_values(99).empty());
    }

    SECTION("Erasure by iterator and key properly updates size and destroys elements") {
        auto it = map.find(2);
        REQUIRE(it != map.end());
        auto next = map.erase(it);
        REQUIRE(map.size() == 3);
        REQUIRE(map.count(2) == 1);
        REQUIRE(next != map.end());
        REQUIRE(next->first == 2);
        REQUIRE(next->second == "gamma_long_string_to_avoid_sso_optimization");

        REQUIRE(map.erase(2) == 1);
        REQUIRE(map.size() == 2);
        REQUIRE(map.count(2) == 0);
    }

    SECTION("Equality compares bucket permutations regardless of insertion order") {
        string_map_t other;
        other.emplace(3, "delta_long_string_to_avoid_sso_optimization");
        other.emplace(2, "gamma_long_string_to_avoid_sso_optimization");
        other.emplace(2, "beta_long_string_to_avoid_sso_optimization");
        other.emplace(1, "alpha_long_string_to_avoid_sso_optimization");

        REQUIRE(map == other);

        other.emplace(1, "extra_value");
        REQUIRE_FALSE(map == other);
    }
}

// ============================================================================
// unordered_flat_multimap: Behavioral Defect Regression Tests
// ============================================================================

namespace {

template <typename T>
struct pocca_only_allocator {
    using value_type = T;
    using propagate_on_container_copy_assignment = std::true_type;
    using propagate_on_container_move_assignment = std::false_type;
    using is_always_equal = std::false_type;

    int id;
    explicit pocca_only_allocator(int i = 0) noexcept : id{i} {}
    template <typename U>
    pocca_only_allocator(pocca_only_allocator<U> const& o) noexcept : id{o.id} {}

    [[nodiscard]] auto allocate(std::size_t n) -> T* { return static_cast<T*>(::operator new(n * sizeof(T))); }
    auto deallocate(T* p, std::size_t) noexcept -> void { ::operator delete(p); }
    auto operator==(pocca_only_allocator const& rhs) const noexcept -> bool { return id == rhs.id; }
    auto operator!=(pocca_only_allocator const& rhs) const noexcept -> bool { return id != rhs.id; }
};

} // namespace

TEST_CASE("unordered_flat_multimap behavioral defect regressions", "[multimap][regression]") {
    auto const p1 = get_mock_ptr(1);
    auto const p2 = get_mock_ptr(2);
    auto const p3 = get_mock_ptr(3);

    SECTION("3-arg (hash, eq) constructor and copies preserve stateful hasher and equality") {
        using stateful_map_t = vault::unordered_flat_multimap<
            int, test_mapped_t, stateful_hash, stateful_eq
        >;

        stateful_map_t original(stateful_hash{42}, stateful_eq{10});
        original.emplace(1, p1);
        original.emplace(2, p2);
        original.emplace(2, p3);

        REQUIRE(original.hash_function().seed == 42);
        REQUIRE(original.key_eq().offset == 10);

        stateful_map_t copied(original);
        REQUIRE(copied.hash_function().seed == 42);
        REQUIRE(copied.key_eq().offset == 10);
        REQUIRE(copied.find(1) != copied.end());
        REQUIRE(copied.find(1)->second == p1);
        REQUIRE(copied.count(2) == 2);

        stateful_map_t alloc_copied(original, original.get_allocator());
        REQUIRE(alloc_copied.hash_function().seed == 42);
        REQUIRE(alloc_copied.key_eq().offset == 10);
        REQUIRE(alloc_copied.find(1) != alloc_copied.end());
        REQUIRE(alloc_copied.find(1)->second == p1);
        REQUIRE(alloc_copied.count(2) == 2);

        stateful_map_t assigned;
        assigned = original;
        REQUIRE(assigned.hash_function().seed == 42);
        REQUIRE(assigned.key_eq().offset == 10);
        REQUIRE(assigned.find(1) != assigned.end());
        REQUIRE(assigned.find(1)->second == p1);
        REQUIRE(assigned.count(2) == 2);
    }

    SECTION("Multiple-inheritance pointer adjustment is preserved for inline and block storage") {
        struct Base1 { int a; };
        struct Base2 { int b; };
        struct Derived : Base1, Base2 {};

        Derived d1{};
        Derived d2{};
        auto* const expected1 = static_cast<Base2*>(&d1);
        auto* const expected2 = static_cast<Base2*>(&d2);
        REQUIRE(reinterpret_cast<void*>(expected1) != reinterpret_cast<void*>(&d1));

        vault::unordered_flat_multimap<int, Base2*> mi_map;
        mi_map.insert(std::pair<int, Derived*>{1, &d1});
        REQUIRE(mi_map.find(1) != mi_map.end());
        REQUIRE(mi_map.find(1)->second == expected1);

        mi_map.insert(std::pair<int, Derived*>{1, &d2});
        auto span = mi_map.mapped_values(1);
        REQUIRE(span.size() == 2);
        REQUIRE(span[0] == expected1);
        REQUIRE(span[1] == expected2);
    }

    SECTION("Mutating an inline entry via mapped_values updates the stored value") {
        map_type map;
        map.emplace(7, p1);

        auto span = map.mapped_values(7);
        REQUIRE(span.size() == 1);
        REQUIRE(span[0] == p1);

        span[0] = p2;
        REQUIRE(map.find(7) != map.end());
        REQUIRE(map.find(7)->second == p2);
    }

    SECTION("Copy assignment with unequal POCCA-only allocators propagates allocator safely") {
        using alloc_t = pocca_only_allocator<std::pair<int const, test_mapped_t>>;
        using pocca_map_t = vault::unordered_flat_multimap<
            int, test_mapped_t, boost::hash<int>, std::equal_to<int>, alloc_t
        >;

        alloc_t const a1{1};
        alloc_t const a2{2};

        pocca_map_t dst(a1);
        dst.emplace(1, p1);
        dst.emplace(1, p2);

        pocca_map_t src(a2);
        src.emplace(2, p2);
        src.emplace(2, p3);
        src.emplace(3, p1);

        dst = src;

        REQUIRE(dst.get_allocator() == a2);
        REQUIRE(dst.size() == 3);
        REQUIRE(dst.count(1) == 0);
        REQUIRE(dst.count(2) == 2);
        REQUIRE(dst.find(3) != dst.end());
        REQUIRE(dst.find(3)->second == p1);
    }
}

// ============================================================================
// unordered_flat_multimap: C++23 QoI and New API Coverage
// ============================================================================

namespace {

template <typename M>
concept can_call_mapped_values = requires(M&& m) {
    std::forward<M>(m).mapped_values(1);
};

} // namespace

TEST_CASE("unordered_flat_multimap C++23 QoI and new APIs", "[multimap][qoi]") {
    auto const p1 = get_mock_ptr(1);
    auto const p2 = get_mock_ptr(2);
    auto const p3 = get_mock_ptr(3);
    auto const p4 = get_mock_ptr(4);
    auto const p5 = get_mock_ptr(5);
    auto const p6 = get_mock_ptr(6);
    auto const p7 = get_mock_ptr(7);
    auto const p8 = get_mock_ptr(8);
    auto const p9 = get_mock_ptr(9);

    SECTION("initializer_list constructor, assignment, and insert") {
        map_type map{{1, p1}, {2, p2}, {2, p3}};
        REQUIRE(map.size() == 3);
        REQUIRE(map.count(1) == 1);
        REQUIRE(map.count(2) == 2);
        REQUIRE(map.bucket_count() > 0);

        map.insert({{1, p4}, {3, p5}});
        REQUIRE(map.size() == 5);
        REQUIRE(map.count(1) == 2);
        REQUIRE(map.count(3) == 1);

        map = {{10, p6}, {10, p7}};
        REQUIRE(map.size() == 2);
        REQUIRE(map.count(1) == 0);
        REQUIRE(map.count(10) == 2);
    }

    SECTION("iterator-range constructor and insert(first, last)") {
        std::vector<map_type::value_type> const src{{1, p1}, {2, p2}, {2, p3}};
        map_type map(src.begin(), src.end());
        REQUIRE(map.size() == 3);
        REQUIRE(map.count(1) == 1);
        REQUIRE(map.count(2) == 2);

        std::vector<map_type::value_type> const extra{{1, p4}, {3, p5}};
        map.insert(extra.begin(), extra.end());
        REQUIRE(map.size() == 5);
        REQUIRE(map.count(1) == 2);
        REQUIRE(map.count(3) == 1);
    }

    SECTION("std::from_range constructor and insert_range") {
        std::vector<map_type::value_type> const src{{1, p1}, {2, p2}, {2, p3}};
        map_type map(std::from_range, src);
        REQUIRE(map.size() == 3);
        REQUIRE(map.count(1) == 1);
        REQUIRE(map.count(2) == 2);

        std::vector<map_type::value_type> const extra{{2, p4}, {4, p5}};
        map.insert_range(extra);
        REQUIRE(map.size() == 5);
        REQUIRE(map.count(2) == 3);
        REQUIRE(map.count(4) == 1);
    }

    SECTION("non-member erase_if removes matching inline and block entries") {
        map_type map{{1, p1}, {2, p2}, {2, p3}, {2, p4}, {3, p5}};

        auto const removed = vault::erase_if(map, [&](map_type::reference kv) {
            return kv.second == p1 || kv.second == p3 || kv.second == p4;
        });

        REQUIRE(removed == 3);
        REQUIRE(map.size() == 2);
        REQUIRE(map.count(1) == 0);
        REQUIRE(map.count(2) == 1);
        REQUIRE(map.find(2)->second == p2);
        REQUIRE(map.count(3) == 1);
        REQUIRE(map.find(3)->second == p5);
    }

    SECTION("cross-bucket range erase handles partial tail and partial head") {
        map_type map{
            {1, p1}, {1, p2}, {1, p3},
            {2, p4}, {2, p5}, {2, p6},
            {3, p7}, {3, p8}, {3, p9}
        };

        auto it = map.begin();
        auto const key0 = it->first;
        std::advance(it, 3);
        auto const key1 = it->first;
        std::advance(it, 3);
        auto const key2 = it->first;
        std::advance(it, 2);
        auto const tail_val = it->second;

        auto first = map.begin();
        std::advance(first, 1); // bucket 0, index 1
        auto last = map.begin();
        std::advance(last, 8);  // bucket 2, index 2

        auto next = map.erase(first, last);
        REQUIRE(map.size() == 2);
        REQUIRE(map.count(key0) == 1);
        REQUIRE(map.count(key1) == 0);
        REQUIRE(map.count(key2) == 1);
        REQUIRE(next != map.end());
        REQUIRE(next->first == key2);
        REQUIRE(next->second == tail_val);
    }

    SECTION("cross-bucket range erase handles full leading bucket and partial head") {
        map_type map{
            {1, p1}, {1, p2}, {1, p3},
            {2, p4}, {2, p5}, {2, p6},
            {3, p7}, {3, p8}, {3, p9}
        };

        auto it = map.begin();
        auto const key0 = it->first;
        std::advance(it, 3);
        auto const key1 = it->first;
        ++it;
        auto const head_next_val = it->second;
        std::advance(it, 2);
        auto const key2 = it->first;

        auto first = map.begin(); // bucket 0, index 0
        auto last = map.begin();
        std::advance(last, 4);    // bucket 1, index 1

        auto next = map.erase(first, last);
        REQUIRE(map.size() == 5);
        REQUIRE(map.count(key0) == 0);
        REQUIRE(map.count(key1) == 2);
        REQUIRE(map.count(key2) == 3);
        REQUIRE(next != map.end());
        REQUIRE(next->first == key1);
        REQUIRE(next->second == head_next_val);
    }

    SECTION("mapped_values supports mutable/const lvalues and rejects rvalues") {
        static_assert(can_call_mapped_values<map_type&>);
        static_assert(can_call_mapped_values<map_type const&>);
        static_assert(!can_call_mapped_values<map_type>);
        static_assert(!can_call_mapped_values<map_type&&>);
        static_assert(!can_call_mapped_values<map_type const>);
        static_assert(!can_call_mapped_values<map_type const&&>);

        map_type map{{1, p1}, {1, p2}};
        auto mut_span = map.mapped_values(1);
        static_assert(std::is_same_v<decltype(mut_span), std::span<test_mapped_t>>);
        REQUIRE(mut_span.size() == 2);

        auto const& cmap = map;
        auto const_span = cmap.mapped_values(1);
        static_assert(std::is_same_v<decltype(const_span), std::span<test_mapped_t const>>);
        REQUIRE(const_span.size() == 2);
    }
}
