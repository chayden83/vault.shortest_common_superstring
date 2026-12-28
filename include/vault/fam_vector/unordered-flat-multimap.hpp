#ifndef VAULT_UNORDERED_FLAT_MULTIMAP_HPP
#define VAULT_UNORDERED_FLAT_MULTIMAP_HPP

#include <boost/unordered/unordered_flat_map.hpp>

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <span>
#include <type_traits>
#include <utility>

#include <vault/fam_vector/fam-vector.hpp>

namespace vault::concepts {

/**
 * @brief Constrains the mapped type to be a pointer with strict alignment guarantees.
 */
template <typename T>
concept tagged_pointer_eligible = std::is_pointer_v<T> && (alignof(std::remove_pointer_t<T>) >= 2);

} // namespace vault::concepts

namespace vault {

/**
 * # vault::unordered_flat_multimap
 * 
 * A generalized, high-performance, allocator-aware flat multimap. 
 * 
 * Elements are systematically stored in contiguous `fam_vector` memory handles, guaranteeing
 * extreme density (an 8-byte pointer per hash bucket) regardless of the payload type. If `Mapped` 
 * satisfies `tagged_pointer_eligible`, the map silently upgrades to zero-allocation LSB-stealing 
 * for solitary values.
 * 
 * @tparam Key The type of the keys.
 * @tparam Mapped The type of the mapped values.
 * @tparam Hash The hash function.
 * @tparam KeyEqual The equality predicate.
 * @tparam Allocator The allocator type.
 */
template <
    typename Key,
    typename Mapped,
    typename Hash = boost::hash<Key>,
    typename KeyEqual = std::equal_to<Key>,
    // Defect Fixed: Public allocator strictly models standard requirements.
    typename Allocator = std::allocator<std::pair<Key const, Mapped>>
>
class unordered_flat_multimap {
private:
    static constexpr bool is_lsb_eligible = vault::concepts::tagged_pointer_eligible<Mapped>;
    using payload_type = std::conditional_t<is_lsb_eligible, Mapped, void*>;
    
    // Defect Fixed: Internal rebinding ensures the underlying map gets the 8-byte payload format it needs.
    using internal_allocator_type = typename std::allocator_traits<Allocator>::template rebind_alloc<std::pair<Key const, payload_type>>;
    using mapped_allocator_type = typename std::allocator_traits<Allocator>::template rebind_alloc<Mapped>;
    
    using fam_vec_type = vault::containers::fam_vector<Mapped, mapped_allocator_type, std::size_t>;
    using fam_block_type = vault::containers::fam_block<Mapped, std::size_t>;
    using underlying_map_type = boost::unordered_flat_map<Key, payload_type, Hash, KeyEqual, internal_allocator_type>;
    using alloc_traits = std::allocator_traits<Allocator>;
    
    underlying_map_type map_ {};
    std::size_t size_ { 0 };

    static constexpr auto tag_bit = std::uintptr_t { 1 };
    static constexpr auto ptr_mask = ~tag_bit;

    [[nodiscard]] static constexpr auto is_block(payload_type const payload) noexcept -> bool {
        if constexpr (is_lsb_eligible) { return (reinterpret_cast<std::uintptr_t>(payload) & tag_bit) != 0; } 
        else { return true; }
    }

    [[nodiscard]] static constexpr auto get_block(payload_type const payload) noexcept -> fam_block_type* {
        if constexpr (is_lsb_eligible) { return reinterpret_cast<fam_block_type*>(reinterpret_cast<std::uintptr_t>(payload) & ptr_mask); } 
        else { return static_cast<fam_block_type*>(payload); }
    }

    [[nodiscard]] static constexpr auto get_single(payload_type const payload) noexcept -> Mapped {
        if constexpr (is_lsb_eligible) { return payload; } 
        else { std::unreachable(); }
    }

public:
    using key_type = Key;
    using mapped_type = Mapped;
    using value_type = std::pair<Key const, Mapped>;
    using size_type = std::size_t;
    using difference_type = std::ptrdiff_t;
    using hasher = Hash;
    using key_equal = KeyEqual;
    using allocator_type = Allocator;
    
    // Defect Fixed: Safe value categories. Heavy types get lvalue references; LSB pointers get prvalues.
    using reference = std::conditional_t<is_lsb_eligible, std::pair<Key const&, Mapped>, std::pair<Key const&, Mapped&>>;
    using const_reference = std::conditional_t<is_lsb_eligible, std::pair<Key const&, Mapped>, std::pair<Key const&, Mapped const&>>;
    using pointer = void; 
    using const_pointer = void;

private:
    template <bool IsConst>
    class proxy_iterator {
    private:
        friend class unordered_flat_multimap;
        template <bool> friend class proxy_iterator;
        using underlying_iter_t = std::conditional_t<IsConst, typename underlying_map_type::const_iterator, typename underlying_map_type::iterator>;
        using iter_reference = std::conditional_t<IsConst, const_reference, reference>;

        underlying_iter_t map_it_ {};
        size_type vec_idx_ { 0 };

        constexpr explicit proxy_iterator(underlying_iter_t map_it, size_type vec_idx)
            : map_it_{map_it}, vec_idx_{vec_idx} {}

        struct arrow_proxy {
            iter_reference val_;
            [[nodiscard]] constexpr auto operator->() const -> iter_reference const* { return &val_; }
        };

    public:
        using iterator_category = std::input_iterator_tag;
        using iterator_concept  = std::forward_iterator_tag;
        using value_type = std::pair<Key const, Mapped>;
        using difference_type = std::ptrdiff_t;
        using pointer = arrow_proxy;
        using reference = iter_reference;

        [[nodiscard]] constexpr proxy_iterator() = default;

        template <bool OtherConst>
        requires (IsConst && !OtherConst)
        [[nodiscard]] constexpr proxy_iterator(proxy_iterator<OtherConst> const& other)
            : map_it_{other.map_it_}, vec_idx_{other.vec_idx_} {}

        [[nodiscard]] constexpr auto operator*() const -> reference {
            auto const payload = map_it_->second;
            if constexpr (is_lsb_eligible) {
                if (is_block(payload)) {
                    return reference{map_it_->first, get_block(payload)->elements()[vec_idx_]};
                } else {
                    return reference{map_it_->first, get_single(payload)};
                }
            } else {
                return reference{map_it_->first, get_block(payload)->elements()[vec_idx_]};
            }
        }

        [[nodiscard]] constexpr auto operator->() const -> pointer { return arrow_proxy{ operator*() }; }

        constexpr auto operator++() -> proxy_iterator& {
            auto const payload = map_it_->second;
            
            // Compile-time guard: skip block checking entirely for generalized types
            if constexpr (is_lsb_eligible) {
                if (!is_block(payload)) {
                    ++map_it_;
                    vec_idx_ = 0;
                    return *this;
                }
            }
            
            auto const* blk = get_block(payload);
            ++vec_idx_;
            if (vec_idx_ < blk->size) { 
                return *this; 
            }
            
            ++map_it_;
            vec_idx_ = 0;
            return *this;
        }

        constexpr auto operator++(int) -> proxy_iterator {
            auto tmp = proxy_iterator { *this };
            ++(*this);
            return tmp;
        }

        template <bool OtherConst>
        [[nodiscard]] constexpr auto operator==(proxy_iterator<OtherConst> const& other) const -> bool {
            return map_it_ == other.map_it_ && vec_idx_ == other.vec_idx_;
        }
    };

public:
    using iterator = proxy_iterator<false>;
    using const_iterator = proxy_iterator<true>;

    [[nodiscard]] unordered_flat_multimap() = default;
    
    [[nodiscard]] explicit constexpr unordered_flat_multimap(allocator_type const& alloc) : map_{internal_allocator_type(alloc)} {}

    [[nodiscard]] explicit unordered_flat_multimap(
        size_type bucket_count, 
        Hash const& hash = Hash(), 
        KeyEqual const& equal = KeyEqual(), 
        Allocator const& alloc = Allocator()
    ) : map_{bucket_count, hash, equal, internal_allocator_type(alloc)} {}

    [[nodiscard]] unordered_flat_multimap(size_type bucket_count, Allocator const& alloc) 
        : map_{bucket_count, Hash(), KeyEqual(), internal_allocator_type(alloc)} {}

    [[nodiscard]] unordered_flat_multimap(size_type bucket_count, Hash const& hash, Allocator const& alloc) 
        : map_{bucket_count, hash, KeyEqual(), internal_allocator_type(alloc)} {}

    [[nodiscard]] explicit unordered_flat_multimap(
        Hash const& hash, 
        KeyEqual const& equal = KeyEqual(), 
        Allocator const& alloc = Allocator()
    ) : map_{0, hash, equal, internal_allocator_type(alloc)} {}

    ~unordered_flat_multimap() { clear(); }

    [[nodiscard]] unordered_flat_multimap(unordered_flat_multimap const& other) 
        : map_{0, other.hash_function(), other.key_eq(), internal_allocator_type(alloc_traits::select_on_container_copy_construction(other.get_allocator()))} { copy_elements_from(other); }

    [[nodiscard]] unordered_flat_multimap(unordered_flat_multimap const& other, allocator_type const& alloc) 
        : map_{0, other.hash_function(), other.key_eq(), internal_allocator_type(alloc)} { copy_elements_from(other); }

    [[nodiscard]] unordered_flat_multimap(unordered_flat_multimap&& other) noexcept 
        : map_{std::move(other.map_)}, size_{std::exchange(other.size_, 0)} {}

    [[nodiscard]] unordered_flat_multimap(unordered_flat_multimap&& other, allocator_type const& alloc) 
        : map_{0, other.hash_function(), other.key_eq(), internal_allocator_type(alloc)} {
        if (map_.get_allocator() == other.map_.get_allocator()) {
            map_ = std::move(other.map_);
            size_ = std::exchange(other.size_, 0);
        } else {
            try {
                map_.max_load_factor(other.max_load_factor());
                map_.reserve(other.map_.size());
                for (auto& [key, payload] : other.map_) {
                    auto const range = other.get_contiguous_range(payload);
                    auto const count = static_cast<size_type>(range.size());
                    
                    if constexpr (is_lsb_eligible) {
                        if (count == 1) {
                            // Extract by moving the underlying value
                            map_.emplace(key, std::move(range.front()));
                            continue;
                        }
                    }
                    
                    // AUDIT FIX: Force rvalue binding for the fallback move
                    auto new_handle = fam_vec_type { 
                        std::make_move_iterator(range.begin()), 
                        std::make_move_iterator(range.end()), 
                        mapped_allocator_type(alloc) 
                    };
                    
                    auto result = map_.emplace(key, payload_type{});
                    result.first->second = release_as_payload(new_handle);
                }
            } catch (...) { 
                clear(); 
                throw; 
            }
            size_ = std::exchange(other.size_, 0);
            other.clear(); 
        }
    }

    auto operator=(unordered_flat_multimap const& other) -> unordered_flat_multimap& {
        if (this == &other) { return *this; }
        auto const new_alloc = alloc_traits::propagate_on_container_copy_assignment::value ? other.get_allocator() : get_allocator();
        auto temp = unordered_flat_multimap { other, new_alloc };
        clear();
        if constexpr (alloc_traits::propagate_on_container_copy_assignment::value) {
            if (map_.get_allocator() != temp.map_.get_allocator()) {
                map_ = temp.map_;
            } else {
                map_ = std::move(temp.map_);
            }
        } else {
            map_ = std::move(temp.map_);
        }
        temp.map_.clear();
        size_ = std::exchange(temp.size_, 0);
        return *this;
    }

    auto operator=(unordered_flat_multimap&& other) noexcept(alloc_traits::propagate_on_container_move_assignment::value || alloc_traits::is_always_equal::value) -> unordered_flat_multimap& {
        if (this == &other) { return *this; }
        if constexpr (alloc_traits::propagate_on_container_move_assignment::value) {
            clear();
            map_ = std::move(other.map_);
            other.map_.clear();
            size_ = std::exchange(other.size_, 0);
        } else if (map_.get_allocator() == other.map_.get_allocator()) {
            clear();
            map_ = std::move(other.map_);
            other.map_.clear();
            size_ = std::exchange(other.size_, 0);
        } else {
            auto temp = unordered_flat_multimap { std::move(other), get_allocator() };
            clear();
            map_ = std::move(temp.map_);
            temp.map_.clear();
            size_ = std::exchange(temp.size_, 0);
        }
        return *this;
    }

    auto erase(const_iterator pos) -> iterator {
        if (pos == cend()) { return end(); }
        
        auto mut_it = map_.find(pos.map_it_->first);
        auto const payload = mut_it->second;
        
        if constexpr (is_lsb_eligible) {
            if (!is_block(payload)) {
                --size_;
                auto next_map_it = map_.erase(mut_it);
                return iterator { next_map_it, 0 };
            }
        }
        
        auto handle = fam_vec_type::adopt_raw_block(get_block(payload), mapped_allocator_type(get_allocator()));
        try { 
            handle.erase(handle.begin() + pos.vec_idx_); 
        } catch (...) {
            mut_it->second = release_as_payload(handle);
            throw;
        }
        
        --size_;
        if (handle.empty()) { 
            auto next_map_it = map_.erase(mut_it); 
            return iterator { next_map_it, 0 }; 
        } 
        
        auto const remaining_size = handle.size();
        mut_it->second = release_as_payload(handle);
        
        if (pos.vec_idx_ < remaining_size) { 
            return iterator { mut_it, pos.vec_idx_ }; 
        } else { 
            ++mut_it; 
            return iterator { mut_it, 0 }; 
        }
    }

private:
    /**
     * @brief Mutable contiguous range accessor.
     */
    [[nodiscard]] constexpr auto get_contiguous_range(payload_type& payload) noexcept -> std::span<Mapped> {
        if constexpr (is_lsb_eligible) {
            if (!is_block(payload)) {
                return {&payload, 1};
            }
        }
        auto* blk = get_block(payload);
        return {blk->elements(), blk->size};
    }

    /**
     * @brief Const contiguous range accessor.
     */
    [[nodiscard]] constexpr auto get_contiguous_range(payload_type const& payload) const noexcept -> std::span<Mapped const> {
        if constexpr (is_lsb_eligible) {
            if (!is_block(payload)) {
                return {&payload, 1};
            }
        }
        auto const* blk = get_block(payload);
        return {blk->elements(), blk->size};
    }

    /**
     * @brief Safely applies the LSB tag (if eligible) and releases the fam_vector handle.
     * @details Centralizes the bit-twiddling to prevent it from polluting insertion/erasure logic.
     */
    [[nodiscard]] auto release_as_payload(fam_vec_type& handle) noexcept -> payload_type {
        if constexpr (is_lsb_eligible) {
            return reinterpret_cast<Mapped>(reinterpret_cast<std::uintptr_t>(handle.release_raw_block()) | tag_bit);
        } else {
            return handle.release_raw_block();
        }
    }

    /**
     * @brief Safely drops a payload, utilizing fam_vector's RAII to deallocate if it's a block.
     */
    auto destroy_payload(payload_type const payload) -> void {
        if constexpr (is_lsb_eligible) {
            if (!is_block(payload)) { return; }
        }
        auto handle = fam_vec_type::adopt_raw_block(get_block(payload), mapped_allocator_type(get_allocator()));
    }

    auto copy_elements_from(unordered_flat_multimap const& other) -> void {
        try {
            map_.max_load_factor(other.max_load_factor());
            map_.reserve(other.map_.size());
            for (auto const& [key, payload] : other.map_) {
                auto const range = other.get_contiguous_range(payload);
                auto const count = static_cast<size_type>(range.size());
                
                if constexpr (is_lsb_eligible) {
                    if (count == 1) {
                        map_.emplace(key, range.front());
                        continue;
                    }
                }
                
                // Directly triggers the AAC-compliant range constructor using span iterators
                auto handle = fam_vec_type { range.begin(), range.end(), mapped_allocator_type(get_allocator()) };
                
                auto result = map_.emplace(key, payload_type{});
                result.first->second = release_as_payload(handle);
            }
        } catch (...) { 
            clear(); 
            throw; 
        }
        size_ = other.size_;
    }

    template <typename K, typename V>
    auto insert_impl(K&& key, V&& mapped) -> iterator {
        auto result = map_.try_emplace(std::forward<K>(key), payload_type{});
        auto it = result.first;
        auto& payload = it->second;
        
        // Brand new key inserted
        if (result.second) {
            try {
                if constexpr (is_lsb_eligible) {
                    payload = static_cast<Mapped>(std::forward<V>(mapped));
                } else {
                    auto handle = fam_vec_type { mapped_allocator_type(get_allocator()) };
                    handle.push_back(std::forward<V>(mapped));
                    payload = release_as_payload(handle);
                }
                ++size_;
                return iterator { it, 0 };
            } catch (...) { 
                map_.erase(it); 
                throw; 
            }
        }
        
        // Key exists, converting inline to block
        if constexpr (is_lsb_eligible) {
            if (!is_block(payload)) {
                auto handle = fam_vec_type { mapped_allocator_type(get_allocator()) };
                handle.reserve(2);
                handle.push_back(get_single(payload));
                handle.push_back(std::forward<V>(mapped));
                
                payload = release_as_payload(handle);
                ++size_;
                return iterator { it, 1 }; 
            }
        }
        
        // Key exists, appending to existing block
        auto handle = fam_vec_type::adopt_raw_block(get_block(payload), mapped_allocator_type(get_allocator()));
        try {
            handle.push_back(std::forward<V>(mapped));
            auto const new_idx = handle.size() - 1;
            payload = release_as_payload(handle);
            ++size_;
            return iterator { it, new_idx };
        } catch (...) {
            payload = release_as_payload(handle);
            throw;
        }
    }

public:
    [[nodiscard]] constexpr auto get_allocator() const -> allocator_type { return allocator_type(map_.get_allocator()); }
    [[nodiscard]] constexpr auto begin() -> iterator { return iterator { map_.begin(), 0 }; }
    [[nodiscard]] constexpr auto begin() const -> const_iterator { return const_iterator { map_.begin(), 0 }; }
    [[nodiscard]] constexpr auto end() -> iterator { return iterator { map_.end(), 0 }; }
    [[nodiscard]] constexpr auto end() const -> const_iterator { return const_iterator { map_.end(), 0 }; }
    [[nodiscard]] constexpr auto cbegin() const -> const_iterator { return const_iterator { map_.begin(), 0 }; }
    [[nodiscard]] constexpr auto cend() const -> const_iterator { return const_iterator { map_.end(), 0 }; }

    [[nodiscard]] constexpr auto size() const noexcept -> size_type { return size_; }
    [[nodiscard]] constexpr auto empty() const noexcept -> bool { return size_ == 0; }
    [[nodiscard]] constexpr auto max_size() const noexcept -> size_type { return map_.max_size(); }
    [[nodiscard]] constexpr auto hash_function() const -> hasher { return map_.hash_function(); }
    [[nodiscard]] constexpr auto key_eq() const -> key_equal { return map_.key_eq(); }

    // ------------------------------------------------------------------------
    // Capacity and Hash Policy
    // ------------------------------------------------------------------------

    /**
     * @brief Returns the average number of elements per bucket.
     */
    [[nodiscard]] constexpr auto load_factor() const noexcept -> float { 
        return map_.load_factor(); 
    }

    /**
     * @brief Returns the maximum load factor of the container.
     */
    [[nodiscard]] constexpr auto max_load_factor() const noexcept -> float { 
        return map_.max_load_factor(); 
    }

    /**
     * @brief Sets the maximum load factor of the container.
     */
    constexpr auto max_load_factor(float ml) -> void { 
        map_.max_load_factor(ml); 
    }

    /**
     * @brief Sets the number of buckets to the specified count and rehashes.
     * @complexity Average case linear in size, worst case quadratic.
     */
    constexpr auto rehash(size_type count) -> void { 
        map_.rehash(count); 
    }

    /**
     * @brief Sets space for at least the specified number of elements.
     * @complexity Average case linear in size.
     */
    constexpr auto reserve(size_type count) -> void { 
        map_.reserve(count); 
    }

    auto clear() -> void {
        for (auto const& [key, payload] : map_) {
            destroy_payload(payload);
        }
        map_.clear();
        size_ = 0;
    }

    auto insert(value_type const& value) -> iterator { 
        return insert_impl(value.first, value.second); 
    }

    template <typename P>
    auto insert(P&& value) -> iterator { 
        return insert_impl(std::forward<P>(value).first, std::forward<P>(value).second); 
    }

    template <typename... Args>
    auto emplace(Args&&... args) -> iterator {
        auto val = std::pair<Key, Mapped>(std::forward<Args>(args)...);
        return insert_impl(std::move(val.first), std::move(val.second));
    }

    template <typename... Args>
    auto emplace_hint(const_iterator /*hint*/, Args&&... args) -> iterator { 
        return emplace(std::forward<Args>(args)...); 
    }

    auto erase(const_iterator first, const_iterator last) -> iterator {
        if (first == last) {
            return first == cend() ? end() : iterator { map_.find(first.map_it_->first), first.vec_idx_ };
        }
        iterator next = end();
        while (first != last) {
            if (first.map_it_ == last.map_it_) {
                auto const distance = last.vec_idx_ - first.vec_idx_;
                for (size_type i = 0; i < distance; ++i) {
                    next = erase(first);
                    first = next;
                }
                return next;
            } else { 
                next = erase(first);
                first = next;
            }
        }
        return next;
    }

    template <typename K>
    requires requires(underlying_map_type const& m, K const& k) { m.find(k); }
    auto erase(K const& key) -> size_type {
        auto it = map_.find(key);
        if (it == map_.end()) { return 0; }
        
        auto const payload = it->second;
        auto const count = static_cast<size_type>(get_contiguous_range(payload).size());
        
        destroy_payload(payload);
        map_.erase(it);
        size_ -= count;
        
        return count;
    }

    auto swap(unordered_flat_multimap& other) noexcept(noexcept(map_.swap(other.map_))) -> void {
        map_.swap(other.map_);
        std::swap(size_, other.size_);
    }

    template <typename K>
    requires requires(underlying_map_type const& m, K const& k) { m.find(k); }
    [[nodiscard]] auto count(K const& key) const -> size_type {
        auto it = map_.find(key);
        if (it == map_.end()) { return 0; }
        
        auto const span_size = get_contiguous_range(it->second).size();
        assert(span_size <= std::numeric_limits<size_type>::max() && "Size type overflow");
        
        return static_cast<size_type>(span_size);
    }

    template <typename K>
    requires requires(underlying_map_type const& m, K const& k) { m.find(k); }
    [[nodiscard]] auto find(K const& key) -> iterator {
        auto it = map_.find(key);
        return it == map_.end() ? end() : iterator { it, 0 };
    }

    template <typename K>
    requires requires(underlying_map_type const& m, K const& k) { m.find(k); }
    [[nodiscard]] auto find(K const& key) const -> const_iterator {
        auto it = map_.find(key);
        return it == map_.end() ? cend() : const_iterator { it, 0 };
    }

    template <typename K>
    requires requires(underlying_map_type const& m, K const& k) { m.find(k); }
    [[nodiscard]] constexpr auto contains(K const& key) const -> bool { 
        return map_.contains(key); 
    }

    template <typename K>
    requires requires(underlying_map_type const& m, K const& k) { m.find(k); }
    [[nodiscard]] auto equal_range(K const& key) -> std::pair<iterator, iterator> {
        auto it = map_.find(key);
        if (it == map_.end()) { return { end(), end() }; }
        auto next_it = it; ++next_it;
        return { iterator { it, 0 }, iterator { next_it, 0 } };
    }

    template <typename K>
    requires requires(underlying_map_type const& m, K const& k) { m.find(k); }
    [[nodiscard]] auto equal_range(K const& key) const -> std::pair<const_iterator, const_iterator> {
        auto it = map_.find(key);
        if (it == map_.end()) { return { cend(), cend() }; }
        auto next_it = it; ++next_it;
        return { const_iterator { it, 0 }, const_iterator { next_it, 0 } };
    }

    // ------------------------------------------------------------------------
    // SIMD-Friendly Contiguous Accessors (Non-Standard Extensions)
    // ------------------------------------------------------------------------

    /**
     * @brief Returns a contiguous span of mapped values for a given key.
     * @details Uses C++23 'deducing this' and forward_like_t to deduce constness,
     *          while strictly rejecting rvalues to prevent dangling spans.
     */
    template <typename Self, typename K>
    requires std::is_lvalue_reference_v<Self&&> && 
             requires(underlying_map_type const& m, K const& k) { m.find(k); }
    [[nodiscard]] auto mapped_values(this Self&& self, K const& key) 
        -> std::span<std::conditional_t<std::is_const_v<std::remove_reference_t<Self>>, Mapped const, Mapped>> {
        
        if (auto it = self.map_.find(key); it == self.map_.end()) {
            return {}; 
        } else {
            return self.get_contiguous_range(it->second);
        }
    }

    // ------------------------------------------------------------------------
    // Non-Member Operators (Equality)
    // ------------------------------------------------------------------------

    /**
     * @brief Compares two unordered_flat_multimaps for equality.
     * @details Delegates to the internal `get_contiguous_range` to provide std::span 
     *          to std::is_permutation, unlocking optimal auto-vectorization.
     * @complexity O(N^2) in the worst case for buckets with identical keys, O(N) on average.
     */
    [[nodiscard]] friend auto operator==(unordered_flat_multimap const& lhs, unordered_flat_multimap const& rhs) -> bool {
        if (lhs.size() != rhs.size()) { 
            return false; 
        }
        
        for (auto lhs_it = lhs.map_.begin(); lhs_it != lhs.map_.end(); ++lhs_it) {
            auto rhs_it = rhs.map_.find(lhs_it->first);
   
            if (rhs_it == rhs.map_.end()) {
                return false;
            }
            
            auto const lhs_range = lhs.get_contiguous_range(lhs_it->second);
            auto const rhs_range = rhs.get_contiguous_range(rhs_it->second);
            
            if (lhs_range.size() != rhs_range.size()) {
                return false;
            }
            
            // Span iterators are contiguous. This cleanly delegates to 
            // highly-optimized standard library permutation logic.
            if (!std::is_permutation(lhs_range.begin(), lhs_range.end(), rhs_range.begin(), rhs_range.end())) {
                return false;
            }
        }
  
        return true;
    }
};

// ------------------------------------------------------------------------
// Non-Member ADL Swap (unordered_flat_multimap)
// ------------------------------------------------------------------------

/**
 * @brief Exchanges the contents of two unordered_flat_multimaps.
 */
template <
    typename Key, 
    typename Mapped, 
    typename Hash, 
    typename KeyEqual, 
    typename Allocator
>
auto swap(unordered_flat_multimap<Key, Mapped, Hash, KeyEqual, Allocator>& lhs, 
          unordered_flat_multimap<Key, Mapped, Hash, KeyEqual, Allocator>& rhs)
    noexcept(noexcept(lhs.swap(rhs))) -> void {
    lhs.swap(rhs);
}

} // namespace vault

#endif // VAULT_UNORDERED_FLAT_MULTIMAP_HPP
