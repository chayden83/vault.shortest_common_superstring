#pragma once

#include <algorithm>
#include <cassert>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <new>
#include <ranges>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include <vault/core/attributes.hpp>
#include <vault/core/concepts.hpp>
#include <vault/core/uninitialized-copy.hpp>
#include <vault/core/uninitialized-relocate.hpp>

namespace vault::containers {

/**
 * @brief Memory block containing capacity, dynamic size, and an element storage area.
 */
template <typename T, typename SizeType = std::size_t, bool TriviallyDestructible = std::is_trivially_destructible_v<T>>
struct alignas(std::max<std::size_t>(8, alignof(T))) fam_block {
    SizeType capacity;
    SizeType size;
    alignas(T) T data[];

    [[nodiscard]] constexpr auto elements() noexcept VAULT_LIFETIMEBOUND -> T* { return data; }
    [[nodiscard]] constexpr auto elements() const noexcept VAULT_LIFETIMEBOUND -> T const* { return data; }
};

template <typename T, typename SizeType>
struct alignas(std::max<std::size_t>(8, alignof(T))) fam_block<T, SizeType, false> {
    SizeType capacity;
    SizeType size;

    [[nodiscard]] auto elements() noexcept VAULT_LIFETIMEBOUND -> T* {
        return std::launder(reinterpret_cast<T*>(this + 1));
    }
    [[nodiscard]] auto elements() const noexcept VAULT_LIFETIMEBOUND -> T const* {
        return std::launder(reinterpret_cast<T const*>(this + 1));
    }
};

/**
 * @brief Compact, allocator-aware contiguous sequence container backed by a single 8-byte
 *        tagged-pointer handle.
 *
 * ## Memory Layout & Mechanics
 * - Stores a single 8-byte `std::uintptr_t` handle (plus EBO `Allocator` via
 *   `VAULT_NO_UNIQUE_ADDRESS`) in place of `std::vector`'s 24-byte `{begin, end, cap}` triple.
 * - Bits `[47:0]` address a heap-allocated `fam_block` (`{capacity, size, elements[]}`); bits
 *   `[63:48]` cache `size()` inline for `0..65,534` (`max_inline_size`). Sizes exceeding
 *   `max_inline_size` store the `65,535` sentinel in the tag and fall back to `fam_block::size`.
 * - Empty handles are null (`0`), allowing `empty()` and inline `size()` to complete without
 *   dereferencing heap memory.
 *
 * ## When to Use `fam_vector`
 * - **High-density handle collections and jagged arrays** (`std::vector<fam_vector<T>>`,
 *   adjacency lists, inverted indices, hash-bucket handles): the 3x smaller handle footprint
 *   improves size scans (~1.3x-2.0x), sparse random reads at scale (~1.2x-2.2x), and
 *   handle-array permutations or reversals (~3.7x-5.1x).
 * - **Sparse or mostly-empty collections**: `empty()` and inline `size()` (`<= 65,534`) avoid
 *   heap cache misses.
 * - **Sequential iteration**: achieves parity (~1.0x) with `std::vector` because
 *   `begin()`/`end()` resolve directly to raw contiguous pointers.
 *
 * ## When Not to Use `fam_vector` (Prefer `std::vector`)
 * - **Tight single-vector append loops** (`push_back`/`emplace_back`, reserved or unreserved):
 *   ~2.6x-4.0x slower than `std::vector` due to per-push pointer untagging, indirect capacity
 *   checks, and inline-size bound checks.
 * - **Frequent push/pop mutations above 65,534 elements**: exceeding `max_inline_size` enters
 *   sentinel mode, routing every `emplace_back` through the out-of-line slow path (~3.9x slower
 *   than `std::vector`).
 *
 * @note Requires a 64-bit platform with 48-bit user-space virtual addresses (the upper 16 bits
 *       of every heap pointer must be zero).
 * @note Exposes `release_raw_block()` and `adopt_raw_block()` for zero-overhead ownership transfer
 *       into pointer-tagged containers such as `vault::unordered_flat_multimap`.
 *
 * @tparam T The element type.
 * @tparam Allocator The allocator type used to manage `fam_block` storage.
 * @tparam SizeType The unsigned integral type used for block capacity and overflow size storage.
 */
template <typename T, typename Allocator = std::allocator<T>, typename SizeType = std::size_t>
class VAULT_GSL_OWNER fam_vector {
public:
    using value_type = T;
    using allocator_type = Allocator;
    using size_type = SizeType;
    using difference_type = std::ptrdiff_t;
    using reference = value_type&;
    using const_reference = value_type const&;
    using pointer = value_type*;
    using const_pointer = value_type const*;
    using iterator = pointer;
    using const_iterator = const_pointer;
    using reverse_iterator = std::reverse_iterator<iterator>;
    using const_reverse_iterator = std::reverse_iterator<const_iterator>;

private:
    using block_type = fam_block<T, SizeType>;
    using alloc_traits = std::allocator_traits<Allocator>;

    struct alignas(alignof(block_type)) aligned_storage_unit {
        std::byte bytes[alignof(block_type)];
    };
    using storage_allocator_type = typename alloc_traits::template rebind_alloc<aligned_storage_unit>;
    using storage_alloc_traits = std::allocator_traits<storage_allocator_type>;

    static_assert(sizeof(std::uintptr_t) == 8, "fam_vector requires 64-bit pointers for top-16-bit tagging");

    static constexpr unsigned tag_shift = 48;
    static constexpr unsigned tag_bits = 16;
    static constexpr std::uintptr_t ptr_mask = (std::uintptr_t{1} << tag_shift) - 1;
    static constexpr std::uintptr_t tag_one = std::uintptr_t{1} << tag_shift;
    static constexpr size_type size_sentinel = (size_type{1} << tag_bits) - 1;
    static constexpr size_type max_inline_size = size_sentinel - 1;

    std::uintptr_t raw_{0};
    VAULT_NO_UNIQUE_ADDRESS Allocator alloc_;

    [[nodiscard]] constexpr auto block_ptr() const noexcept -> block_type* {
        return reinterpret_cast<block_type*>(raw_ & ptr_mask);
    }

    [[nodiscard]] constexpr auto inline_tag() const noexcept -> size_type {
        return static_cast<size_type>(raw_ >> tag_shift);
    }

    [[nodiscard]] constexpr auto has_block() const noexcept -> bool {
        return (raw_ & ptr_mask) != 0;
    }

    [[nodiscard]] static auto pack(block_type* ptr, size_type tag) noexcept -> std::uintptr_t {
        assert((reinterpret_cast<std::uintptr_t>(ptr) & ~ptr_mask) == 0);
        return reinterpret_cast<std::uintptr_t>(ptr) | (static_cast<std::uintptr_t>(tag) << tag_shift);
    }

    auto set_tag(size_type tag) noexcept -> void {
        raw_ = (raw_ & ptr_mask) | (static_cast<std::uintptr_t>(tag) << tag_shift);
    }

    // ------------------------------------------------------------------------
    // Internal Memory Management & RAII Guards
    // ------------------------------------------------------------------------

    struct block_guard {
        fam_vector* owner;
        block_type* ptr;

        block_guard(fam_vector* o, block_type* p) noexcept : owner{o}, ptr{p} {}
        block_guard(block_guard const&) = delete;
        auto operator=(block_guard const&) -> block_guard& = delete;
        ~block_guard() {
            if (ptr != nullptr) {
                owner->deallocate_block(ptr);
            }
        }

        [[nodiscard]] auto release() noexcept -> block_type* {
            return std::exchange(ptr, nullptr);
        }
    };

    struct range_guard {
        fam_vector* owner;
        pointer first;
        pointer last;

        range_guard(fam_vector* o, pointer f, pointer l) noexcept : owner{o}, first{f}, last{l} {}
        range_guard(range_guard const&) = delete;
        auto operator=(range_guard const&) -> range_guard& = delete;
        ~range_guard() {
            if (first != last) {
                owner->destroy_range(first, last);
            }
        }

        auto dismiss() noexcept -> void {
            first = last;
        }
    };

    [[nodiscard]] static constexpr auto storage_units_needed(size_type cap) noexcept -> std::size_t {
        auto const total_bytes = sizeof(block_type) + (cap * sizeof(T));
        auto const unit_size = sizeof(aligned_storage_unit);
        return (total_bytes + unit_size - 1) / unit_size;
    }

    [[nodiscard]] constexpr auto next_growth_capacity(size_type min_cap) const noexcept -> size_type {
        auto const current_cap = capacity();
        return std::max(min_cap, current_cap > 0 ? current_cap * 2 : static_cast<size_type>(1));
    }

    [[nodiscard]] auto allocate_block(size_type cap) -> block_type* {
        auto storage_alloc = storage_allocator_type{alloc_};
        auto const units = storage_units_needed(cap);
        auto* raw_memory = storage_alloc_traits::allocate(storage_alloc, units);
        auto* raw_block = reinterpret_cast<block_type*>(raw_memory);
        raw_block->capacity = cap;
        return raw_block;
    }

    auto deallocate_block(block_type* ptr) noexcept -> void {
        if (ptr != nullptr) {
            auto storage_alloc = storage_allocator_type{alloc_};
            auto const units = storage_units_needed(ptr->capacity);
            storage_alloc_traits::deallocate(storage_alloc, reinterpret_cast<aligned_storage_unit*>(ptr), units);
        }
    }

    auto set_size(size_type new_size) noexcept -> void {
        if (new_size > max_inline_size) [[unlikely]] {
            block_ptr()->size = new_size;
            set_tag(size_sentinel);
        } else {
            set_tag(new_size);
        }
    }

    auto commit_block(block_type* new_block, size_type new_size) noexcept -> void {
        deallocate_block(block_ptr());
        if (new_block == nullptr) {
            raw_ = 0;
        } else if (new_size > max_inline_size) [[unlikely]] {
            new_block->size = new_size;
            raw_ = pack(new_block, size_sentinel);
        } else {
            raw_ = pack(new_block, new_size);
        }
    }

    auto replace_block(block_type* new_block, size_type new_size) noexcept -> void {
        if (auto* old_block = block_ptr(); old_block != nullptr) {
            destroy_range(old_block->elements(), old_block->elements() + size());
        }
        commit_block(new_block, new_size);
    }

    auto destroy_range(pointer first, pointer last) noexcept -> void {
        vault::algorithms::destroy_range(alloc_, first, last);
    }

    template <typename U>
    static constexpr auto assign_element(T& dst, U&& src) -> void {
        if constexpr (std::is_assignable_v<T&, U>) {
            dst = std::forward<U>(src);
        } else {
            dst = T(std::forward<U>(src));
        }
    }

    auto default_construct_range(pointer first, size_type count) -> void {
        if constexpr (!vault::concepts::has_custom_construct<Allocator, T>) {
            std::uninitialized_value_construct_n(first, count);
        } else if constexpr (noexcept(alloc_traits::construct(alloc_, first))) {
            for (size_type i = 0; i < count; ++i) {
                alloc_traits::construct(alloc_, first + i);
            }
        } else {
            range_guard guard{this, first, first};
            for (size_type i = 0; i < count; ++i) {
                alloc_traits::construct(alloc_, guard.last);
                ++guard.last;
            }
            guard.dismiss();
        }
    }

    auto fill_construct_range(pointer first, size_type count, T const& value) -> void {
        if constexpr (!vault::concepts::has_custom_construct<Allocator, T, T const&>) {
            std::uninitialized_fill_n(first, count, value);
        } else if constexpr (noexcept(alloc_traits::construct(alloc_, first, value))) {
            for (size_type i = 0; i < count; ++i) {
                alloc_traits::construct(alloc_, first + i, value);
            }
        } else {
            range_guard guard{this, first, first};
            for (size_type i = 0; i < count; ++i) {
                alloc_traits::construct(alloc_, guard.last, value);
                ++guard.last;
            }
            guard.dismiss();
        }
    }

    template <typename It, typename Sentinel>
    auto construct_from_sized_range(size_type count, It first, Sentinel last) -> void {
        if (count == 0) return;
        block_guard guard{this, allocate_block(count)};
        auto const res = vault::algorithms::uninitialized_copy(
            std::move(first), std::move(last), guard.ptr->elements(), alloc_
        );
        commit_block(guard.release(), res.value);
    }

    template <typename It, typename Sentinel>
    auto construct_from_input_range(It first, Sentinel last) -> void {
        try {
            for (; first != last; ++first) {
                emplace_back(*first);
            }
        } catch (...) {
            replace_block(nullptr, 0);
            throw;
        }
    }

    [[nodiscard]] auto is_aliased(T const& value) const noexcept -> bool {
        auto const* blk = block_ptr();
        if (blk == nullptr) return false;
        auto const* addr = std::addressof(value);
        auto const* base = blk->elements();
        return std::greater_equal<void>{}(addr, base) && std::less<void>{}(addr, base + size());
    }

    auto relocate_to_split_block(block_type* old_block, size_type old_size, block_type* new_block, size_type split_idx, size_type gap_count) -> void {
        if (old_block == nullptr || old_size == 0) return;

        auto* old_elems = old_block->elements();
        auto* new_elems = new_block->elements();

        constexpr bool fast_or_nothrow =
            vault::algorithms::trivially_relocatable<pointer, pointer, pointer, Allocator> ||
            noexcept(alloc_traits::construct(alloc_, new_elems, std::move_if_noexcept(*old_elems)));

        if constexpr (fast_or_nothrow) {
            if (split_idx > 0) {
                vault::algorithms::uninitialized_relocate(old_elems, old_elems + split_idx, new_elems, alloc_);
            }
            if (split_idx < old_size) {
                vault::algorithms::uninitialized_relocate(old_elems + split_idx, old_elems + old_size, new_elems + split_idx + gap_count, alloc_);
            }
        } else {
            range_guard first_guard{this, new_elems, new_elems};
            for (size_type i = 0; i < split_idx; ++i) {
                alloc_traits::construct(alloc_, first_guard.last, std::move_if_noexcept(old_elems[i]));
                ++first_guard.last;
            }

            range_guard second_guard{this, new_elems + split_idx + gap_count, new_elems + split_idx + gap_count};
            for (size_type i = split_idx; i < old_size; ++i) {
                alloc_traits::construct(alloc_, second_guard.last, std::move_if_noexcept(old_elems[i]));
                ++second_guard.last;
            }

            second_guard.dismiss();
            first_guard.dismiss();
            destroy_range(old_elems, old_elems + old_size);
        }
    }

public:
    // ------------------------------------------------------------------------
    // Observers & Adopters
    // ------------------------------------------------------------------------

    [[nodiscard]] constexpr auto get_allocator() const noexcept -> allocator_type {
        return alloc_;
    }

    [[nodiscard]] static auto adopt_raw_block(block_type* raw_ptr, allocator_type const& alloc = allocator_type{}) noexcept -> fam_vector {
        fam_vector vec{alloc};
        if (raw_ptr != nullptr) {
            auto const sz = raw_ptr->size;
            vec.raw_ = pack(raw_ptr, sz > max_inline_size ? size_sentinel : sz);
        }
        return vec;
    }

    [[nodiscard]] auto release_raw_block() noexcept -> block_type* {
        auto* raw_ptr = block_ptr();
        if (raw_ptr != nullptr) {
            raw_ptr->size = size();
        }
        raw_ = 0;
        return raw_ptr;
    }

    // ------------------------------------------------------------------------
    // Constructors & Destructors
    // ------------------------------------------------------------------------

    [[nodiscard]] fam_vector() noexcept(noexcept(Allocator())) = default;
    
    [[nodiscard]] explicit fam_vector(allocator_type const& alloc) noexcept : alloc_{alloc} {}

    [[nodiscard]] explicit fam_vector(size_type count, allocator_type const& alloc = allocator_type{})
        : alloc_{alloc} {
        if (count == 0) return;
        block_guard guard{this, allocate_block(count)};
        default_construct_range(guard.ptr->elements(), count);
        commit_block(guard.release(), count);
    }

    [[nodiscard]] fam_vector(size_type count, T const& value, allocator_type const& alloc = allocator_type{})
        : alloc_{alloc} {
        if (count == 0) return;
        block_guard guard{this, allocate_block(count)};
        fill_construct_range(guard.ptr->elements(), count, value);
        commit_block(guard.release(), count);
    }

    template <vault::concepts::input_iterator_like InputIt>
    requires vault::concepts::allocator_constructible<Allocator, T, std::iter_reference_t<InputIt>>
    [[nodiscard]] fam_vector(InputIt first, InputIt last, allocator_type const& alloc = allocator_type{})
        : alloc_{alloc} {
        if constexpr (std::forward_iterator<InputIt>) {
            construct_from_sized_range(
                static_cast<size_type>(std::distance(first, last)),
                std::move(first),
                std::move(last)
            );
        } else {
            construct_from_input_range(std::move(first), std::move(last));
        }
    }

    [[nodiscard]] fam_vector(std::initializer_list<T> init, allocator_type const& alloc = allocator_type{})
        : fam_vector(init.begin(), init.end(), alloc) {}

    template <std::ranges::input_range R>
    requires vault::concepts::allocator_constructible<Allocator, T, std::ranges::range_reference_t<R>>
    [[nodiscard]] fam_vector(std::from_range_t, R&& r, allocator_type const& alloc = allocator_type{})
        : alloc_{alloc} {
        if constexpr (std::ranges::sized_range<R> || std::ranges::forward_range<R>) {
            construct_from_sized_range(
                static_cast<size_type>(std::ranges::distance(r)),
                std::ranges::begin(r),
                std::ranges::end(r)
            );
        } else {
            construct_from_input_range(std::ranges::begin(r), std::ranges::end(r));
        }
    }

    [[nodiscard]] fam_vector(fam_vector const& other)
        : fam_vector(other.cbegin(), other.cend(), alloc_traits::select_on_container_copy_construction(other.alloc_)) {}

    [[nodiscard]] fam_vector(fam_vector const& other, allocator_type const& alloc)
        : fam_vector(other.cbegin(), other.cend(), alloc) {}

    [[nodiscard]] fam_vector(fam_vector&& other) noexcept
        : raw_{std::exchange(other.raw_, 0)},
          alloc_{std::move(other.alloc_)} {}

    [[nodiscard]] fam_vector(fam_vector&& other, allocator_type const& alloc)
        : alloc_{alloc} {
        if constexpr (alloc_traits::is_always_equal::value) {
            raw_ = std::exchange(other.raw_, 0);
        } else if (alloc_ == other.alloc_) {
            raw_ = std::exchange(other.raw_, 0);
        } else {
            construct_from_sized_range(
                other.size(),
                std::make_move_iterator(other.begin()),
                std::make_move_iterator(other.end())
            );
        }
    }

    ~fam_vector() {
        if (auto* raw_block = block_ptr(); raw_block != nullptr) {
            destroy_range(raw_block->elements(), raw_block->elements() + size());
            deallocate_block(raw_block);
        }
    }

    // ------------------------------------------------------------------------
    // Assignments
    // ------------------------------------------------------------------------

    template <vault::concepts::input_iterator_like InputIt>
    requires vault::concepts::allocator_constructible<Allocator, T, std::iter_reference_t<InputIt>>
    auto assign(InputIt first, InputIt last) -> void {
        if constexpr (std::forward_iterator<InputIt>) {
            assign_sized_range(
                static_cast<size_type>(std::distance(first, last)),
                std::move(first),
                std::move(last)
            );
        } else {
            assign_input_range(std::move(first), std::move(last));
        }
    }

    auto assign(size_type count, T const& value) -> void {
        if (count > capacity()) {
            auto temp = fam_vector(count, value, alloc_);
            this->swap(temp);
            return;
        }
        if (is_aliased(value)) {
            T val_copy(value);
            assign_fill_in_place(count, val_copy);
            return;
        }
        assign_fill_in_place(count, value);
    }

    auto assign(std::initializer_list<T> ilist) -> void {
        assign(ilist.begin(), ilist.end());
    }

    template <std::ranges::input_range R>
    requires vault::concepts::allocator_constructible<Allocator, T, std::ranges::range_reference_t<R>>
    auto assign_range(R&& rg) -> void {
        if constexpr (std::ranges::sized_range<R> || std::ranges::forward_range<R>) {
            assign_sized_range(
                static_cast<size_type>(std::ranges::distance(rg)),
                std::ranges::begin(rg),
                std::ranges::end(rg)
            );
        } else {
            assign_input_range(std::ranges::begin(rg), std::ranges::end(rg));
        }
    }

    auto operator=(std::initializer_list<T> ilist) -> fam_vector& {
        assign(ilist);
        return *this;
    }

    auto operator=(fam_vector const& other) -> fam_vector& {
        if (this != &other) {
            if constexpr (alloc_traits::propagate_on_container_copy_assignment::value) {
                if (alloc_ != other.alloc_) {
                    replace_block(nullptr, 0);
                }
                alloc_ = other.alloc_;
            }
            assign(other.cbegin(), other.cend());
        }
        return *this;
    }

    auto operator=(fam_vector&& other) noexcept(alloc_traits::propagate_on_container_move_assignment::value ||
                                                alloc_traits::is_always_equal::value) -> fam_vector& {
        if (this == &other) return *this;

        if constexpr (alloc_traits::propagate_on_container_move_assignment::value) {
            replace_block(nullptr, 0);
            alloc_ = std::move(other.alloc_);
            raw_ = std::exchange(other.raw_, 0);
        } else if (alloc_ == other.alloc_) {
            replace_block(nullptr, 0);
            raw_ = std::exchange(other.raw_, 0);
        } else {
            // POCMA is false and allocators are unequal. Must reallocate and move via assign.
            assign(std::make_move_iterator(other.begin()), std::make_move_iterator(other.end()));
            other.clear();
        }
        return *this;
    }

    // ------------------------------------------------------------------------
    // Capacity & Size
    // ------------------------------------------------------------------------

    [[nodiscard]] constexpr auto size() const noexcept -> size_type {
        auto const t = inline_tag();
        if (t == size_sentinel) [[unlikely]] {
            return block_ptr()->size;
        }
        return t;
    }

    [[nodiscard]] constexpr auto capacity() const noexcept -> size_type {
        auto const* blk = block_ptr();
        return blk != nullptr ? blk->capacity : 0;
    }

    [[nodiscard]] constexpr auto empty() const noexcept -> bool {
        return inline_tag() == 0;
    }

    [[nodiscard]] constexpr auto max_size() const noexcept -> size_type {
        auto storage_alloc = storage_allocator_type{alloc_};
        auto const max_units = storage_alloc_traits::max_size(storage_alloc);
        auto const max_bytes = max_units * sizeof(aligned_storage_unit);
        if (max_bytes <= sizeof(block_type)) {
            return 0;
        }
        return (max_bytes - sizeof(block_type)) / sizeof(T);
    }

    auto reserve(size_type new_cap) -> void {
        if (new_cap > capacity()) {
            reallocate(new_cap);
        }
    }

    auto shrink_to_fit() -> void {
        auto const current_sz = size();
        if (current_sz == capacity()) {
            return;
        }
        if (current_sz == 0) {
            commit_block(nullptr, 0);
            return;
        }
        reallocate(current_sz);
    }

    auto resize(size_type count) -> void {
        auto const current_size = size();
        if (count < current_size) {
            auto* ptr = block_ptr()->elements();
            destroy_range(ptr + count, ptr + current_size);
            set_size(count);
            return;
        }
        if (count == current_size) return;
        if (count > capacity()) {
            grow(count);
        }
        default_construct_range(block_ptr()->elements() + current_size, count - current_size);
        set_size(count);
    }

    auto resize(size_type count, T const& value) -> void {
        auto const current_size = size();
        if (count < current_size) {
            auto* ptr = block_ptr()->elements();
            destroy_range(ptr + count, ptr + current_size);
            set_size(count);
            return;
        }
        if (count == current_size) return;
        if (count > capacity()) {
            grow_and_fill_tail(current_size, count, value);
        } else {
            fill_construct_range(block_ptr()->elements() + current_size, count - current_size, value);
        }
        set_size(count);
    }

    // ------------------------------------------------------------------------
    // Element Access
    // ------------------------------------------------------------------------

    [[nodiscard]] constexpr auto data() noexcept VAULT_LIFETIMEBOUND -> pointer {
        auto* blk = block_ptr();
        return blk != nullptr ? blk->elements() : nullptr;
    }

    [[nodiscard]] constexpr auto data() const noexcept VAULT_LIFETIMEBOUND -> const_pointer {
        auto const* blk = block_ptr();
        return blk != nullptr ? blk->elements() : nullptr;
    }

    [[nodiscard]] constexpr auto operator[](size_type pos) noexcept VAULT_LIFETIMEBOUND -> reference {
        return data()[pos];
    }

    [[nodiscard]] constexpr auto operator[](size_type pos) const noexcept VAULT_LIFETIMEBOUND -> const_reference {
        return data()[pos];
    }

    [[nodiscard]] constexpr auto at(size_type pos) VAULT_LIFETIMEBOUND -> reference {
        if (pos >= size()) {
            throw std::out_of_range("fam_vector::at: index out of range");
        }
        return data()[pos];
    }

    [[nodiscard]] constexpr auto at(size_type pos) const VAULT_LIFETIMEBOUND -> const_reference {
        if (pos >= size()) {
            throw std::out_of_range("fam_vector::at: index out of range");
        }
        return data()[pos];
    }

    [[nodiscard]] constexpr auto front() noexcept VAULT_LIFETIMEBOUND -> reference {
        return data()[0];
    }

    [[nodiscard]] constexpr auto front() const noexcept VAULT_LIFETIMEBOUND -> const_reference {
        return data()[0];
    }

    [[nodiscard]] constexpr auto back() noexcept VAULT_LIFETIMEBOUND -> reference {
        return data()[size() - 1];
    }

    [[nodiscard]] constexpr auto back() const noexcept VAULT_LIFETIMEBOUND -> const_reference {
        return data()[size() - 1];
    }

    [[nodiscard]] constexpr auto begin() noexcept VAULT_LIFETIMEBOUND -> iterator { return data(); }
    [[nodiscard]] constexpr auto end() noexcept VAULT_LIFETIMEBOUND -> iterator {
        auto* ptr = block_ptr();
        return ptr != nullptr ? ptr->elements() + size() : nullptr;
    }

    [[nodiscard]] constexpr auto begin() const noexcept VAULT_LIFETIMEBOUND -> const_iterator { return data(); }
    [[nodiscard]] constexpr auto end() const noexcept VAULT_LIFETIMEBOUND -> const_iterator {
        auto const* ptr = block_ptr();
        return ptr != nullptr ? ptr->elements() + size() : nullptr;
    }

    [[nodiscard]] constexpr auto cbegin() const noexcept VAULT_LIFETIMEBOUND -> const_iterator { return begin(); }
    [[nodiscard]] constexpr auto cend() const noexcept VAULT_LIFETIMEBOUND -> const_iterator { return end(); }

    [[nodiscard]] constexpr auto rbegin() noexcept VAULT_LIFETIMEBOUND -> reverse_iterator { return reverse_iterator(end()); }
    [[nodiscard]] constexpr auto rend() noexcept VAULT_LIFETIMEBOUND -> reverse_iterator { return reverse_iterator(begin()); }

    [[nodiscard]] constexpr auto rbegin() const noexcept VAULT_LIFETIMEBOUND -> const_reverse_iterator { return const_reverse_iterator(end()); }
    [[nodiscard]] constexpr auto rend() const noexcept VAULT_LIFETIMEBOUND -> const_reverse_iterator { return const_reverse_iterator(begin()); }

    [[nodiscard]] constexpr auto crbegin() const noexcept VAULT_LIFETIMEBOUND -> const_reverse_iterator { return rbegin(); }
    [[nodiscard]] constexpr auto crend() const noexcept VAULT_LIFETIMEBOUND -> const_reverse_iterator { return rend(); }

    // ------------------------------------------------------------------------
    // Modifiers
    // ------------------------------------------------------------------------

    template <typename... Args>
    auto emplace_back(Args&&... args) VAULT_LIFETIMEBOUND -> reference {
        auto* raw_block = block_ptr();
        auto const tag = inline_tag();
        if (raw_block != nullptr && tag < std::min(raw_block->capacity, max_inline_size)) [[likely]] {
            auto* slot = raw_block->elements() + tag;
            alloc_traits::construct(alloc_, slot, std::forward<Args>(args)...);
            raw_ += tag_one;
            return *slot;
        }
        return emplace_back_slow(std::forward<Args>(args)...);
    }

    template <typename... Args>
    auto emplace(const_iterator pos, Args&&... args) VAULT_LIFETIMEBOUND -> iterator {
        auto const current_size = size();
        auto const index = has_block() ? static_cast<size_type>(pos - cbegin()) : 0;
        if (index >= current_size) {
            emplace_back(std::forward<Args>(args)...);
            return data() + index;
        }

        if (current_size == capacity()) {
            return insert_with_reallocation(index, 1, [&](pointer slot) -> void {
                alloc_traits::construct(alloc_, slot, std::forward<Args>(args)...);
            });
        }

        T temp(std::forward<Args>(args)...);
        auto* ptr = block_ptr()->elements();
        alloc_traits::construct(alloc_, ptr + current_size, std::move(ptr[current_size - 1]));
        std::move_backward(ptr + index, ptr + current_size - 1, ptr + current_size);
        ptr[index] = std::move(temp);
        set_size(current_size + 1);
        return ptr + index;
    }

    auto insert(const_iterator pos, T const& value) VAULT_LIFETIMEBOUND -> iterator {
        return emplace(pos, value);
    }

    auto insert(const_iterator pos, T&& value) VAULT_LIFETIMEBOUND -> iterator {
        return emplace(pos, std::move(value));
    }

    auto insert(const_iterator pos, size_type count, T const& value) VAULT_LIFETIMEBOUND -> iterator {
        auto const index = has_block() ? static_cast<size_type>(pos - cbegin()) : 0;
        if (count == 0) return data() + index;
        if (is_aliased(value)) {
            T val_copy(value);
            return insert_fill_impl(index, count, val_copy);
        }
        return insert_fill_impl(index, count, value);
    }

    template <vault::concepts::input_iterator_like InputIt>
    requires vault::concepts::allocator_constructible<Allocator, T, std::iter_reference_t<InputIt>>
    auto insert(const_iterator pos, InputIt first, InputIt last) VAULT_LIFETIMEBOUND -> iterator {
        auto const index = has_block() ? static_cast<size_type>(pos - cbegin()) : 0;
        if constexpr (std::forward_iterator<InputIt>) {
            auto const count = static_cast<size_type>(std::distance(first, last));
            return insert_range_impl(index, count, std::move(first), std::move(last));
        } else {
            return insert_input_range(index, std::move(first), std::move(last));
        }
    }

    auto insert(const_iterator pos, std::initializer_list<T> ilist) VAULT_LIFETIMEBOUND -> iterator {
        return insert(pos, ilist.begin(), ilist.end());
    }

    template <std::ranges::input_range R>
    requires vault::concepts::allocator_constructible<Allocator, T, std::ranges::range_reference_t<R>>
    auto insert_range(const_iterator pos, R&& rg) VAULT_LIFETIMEBOUND -> iterator {
        auto const index = has_block() ? static_cast<size_type>(pos - cbegin()) : 0;
        if constexpr (std::ranges::sized_range<R> || std::ranges::forward_range<R>) {
            auto const count = static_cast<size_type>(std::ranges::distance(rg));
            return insert_range_impl(index, count, std::ranges::begin(rg), std::ranges::end(rg));
        } else {
            return insert_input_range(index, std::ranges::begin(rg), std::ranges::end(rg));
        }
    }

    template <std::ranges::input_range R>
    requires vault::concepts::allocator_constructible<Allocator, T, std::ranges::range_reference_t<R>>
    auto append_range(R&& rg) -> void {
        if constexpr (std::ranges::sized_range<R>) {
            reserve(size() + static_cast<size_type>(std::ranges::size(rg)));
        }
        for (auto&& elem : rg) {
            emplace_back(std::forward<decltype(elem)>(elem));
        }
    }

    auto push_back(T const& value) -> void { emplace_back(value); }
    auto push_back(T&& value) -> void { emplace_back(std::move(value)); }

    auto pop_back() -> void {
        auto const current_size = size();
        if (current_size > 0) {
            auto const new_size = current_size - 1;
            alloc_traits::destroy(alloc_, block_ptr()->elements() + new_size);
            set_size(new_size);
        }
    }

    auto erase(const_iterator pos) VAULT_LIFETIMEBOUND -> iterator {
        if (!has_block() || pos < cbegin() || pos >= cend()) {
            return end();
        }
        auto const index = static_cast<size_type>(pos - cbegin());
        auto const current_size = size();
        auto* data_ptr = block_ptr()->elements();

        std::move(data_ptr + index + 1, data_ptr + current_size, data_ptr + index);
        destroy_range(data_ptr + current_size - 1, data_ptr + current_size);
        set_size(current_size - 1);
        return data_ptr + index;
    }

    auto erase(const_iterator first, const_iterator last) VAULT_LIFETIMEBOUND -> iterator {
        if (!has_block() || first >= last || first >= cend()) {
            return const_cast<iterator>(first);
        }
        auto const current_size = size();
        auto const start_idx = static_cast<size_type>(first - cbegin());
        auto const end_idx = last > cend() ? current_size : static_cast<size_type>(last - cbegin());
        auto const count = end_idx - start_idx;
        auto* data_ptr = block_ptr()->elements();

        std::move(data_ptr + end_idx, data_ptr + current_size, data_ptr + start_idx);
        destroy_range(data_ptr + current_size - count, data_ptr + current_size);
        set_size(current_size - count);
        return data_ptr + start_idx;
    }

    auto clear() noexcept -> void {
        auto* raw_block = block_ptr();
        if (raw_block == nullptr) return;

        auto const current_size = size();
        destroy_range(raw_block->elements(), raw_block->elements() + current_size);
        set_size(0);
    }

    auto swap(fam_vector& other) noexcept(alloc_traits::propagate_on_container_swap::value || 
                                          alloc_traits::is_always_equal::value) -> void {
        std::swap(raw_, other.raw_);
        
        if constexpr (alloc_traits::propagate_on_container_swap::value) {
            std::swap(alloc_, other.alloc_);
        }
    }

private:
    template <typename It, typename Sentinel>
    auto assign_sized_range(size_type count, It first, Sentinel last) -> void {
        if (count > capacity()) {
            fam_vector temp{alloc_};
            temp.construct_from_sized_range(count, std::move(first), std::move(last));
            this->swap(temp);
            return;
        }
        auto const current_size = size();
        auto* ptr = data();
        auto const overwrite_count = std::min(current_size, count);
        for (size_type i = 0; i < overwrite_count; ++i, (void)++first) {
            assign_element(ptr[i], *first);
        }
        if (count > current_size) {
            vault::algorithms::uninitialized_copy(std::move(first), std::move(last), ptr + current_size, alloc_);
        } else if (count < current_size) {
            destroy_range(ptr + count, ptr + current_size);
        }
        if (ptr != nullptr) {
            set_size(count);
        }
    }

    template <typename It, typename Sentinel>
    auto assign_input_range(It first, Sentinel last) -> void {
        auto const current_size = size();
        auto* ptr = data();
        auto* cur = ptr;
        auto* end_ptr = ptr + current_size;
        for (; cur != end_ptr && first != last; ++cur, (void)++first) {
            assign_element(*cur, *first);
        }
        if (first == last) {
            if (cur != end_ptr) {
                destroy_range(cur, end_ptr);
                set_size(static_cast<size_type>(cur - ptr));
            }
            return;
        }
        for (; first != last; ++first) {
            emplace_back(*first);
        }
    }

    auto assign_fill_in_place(size_type count, T const& value) -> void {
        auto const current_size = size();
        auto* ptr = data();
        auto const overwrite_count = std::min(current_size, count);
        std::fill_n(ptr, overwrite_count, value);
        if (count > current_size) {
            fill_construct_range(ptr + current_size, count - current_size, value);
        } else if (count < current_size) {
            destroy_range(ptr + count, ptr + current_size);
        }
        if (ptr != nullptr) {
            set_size(count);
        }
    }

    auto grow_and_fill_tail(size_type current_size, size_type count, T const& value) -> void {
        if (is_aliased(value)) {
            T val_copy(value);
            grow(count);
            fill_construct_range(block_ptr()->elements() + current_size, count - current_size, val_copy);
            return;
        }
        grow(count);
        fill_construct_range(block_ptr()->elements() + current_size, count - current_size, value);
    }

    auto reallocate(size_type new_cap) -> void {
        block_guard bguard{this, allocate_block(new_cap)};
        auto const current_size = size();
        auto* old_raw_block = block_ptr();

        if (old_raw_block != nullptr && current_size > 0) {
            vault::algorithms::uninitialized_relocate(
                old_raw_block->elements(),
                old_raw_block->elements() + current_size,
                bguard.ptr->elements(),
                alloc_
            );
        }

        commit_block(bguard.release(), current_size);
    }

    auto grow(size_type min_capacity) -> void {
        reallocate(next_growth_capacity(min_capacity));
    }

    template <typename... Args>
    VAULT_NOINLINE
    auto emplace_back_slow(Args&&... args) VAULT_LIFETIMEBOUND -> reference {
        auto const current_size = size();
        auto* old_raw_block = block_ptr();
        if (old_raw_block != nullptr && current_size < old_raw_block->capacity) {
            auto* slot = old_raw_block->elements() + current_size;
            alloc_traits::construct(alloc_, slot, std::forward<Args>(args)...);
            set_size(current_size + 1);
            return *slot;
        }

        block_guard bguard{this, allocate_block(next_growth_capacity(current_size + 1))};
        auto* new_elems = bguard.ptr->elements();
        auto* new_slot = new_elems + current_size;

        alloc_traits::construct(alloc_, new_slot, std::forward<Args>(args)...);
        range_guard rguard{this, new_slot, new_slot + 1};

        if (old_raw_block != nullptr && current_size > 0) {
            vault::algorithms::uninitialized_relocate(
                old_raw_block->elements(),
                old_raw_block->elements() + current_size,
                new_elems,
                alloc_
            );
        }

        rguard.dismiss();
        commit_block(bguard.release(), current_size + 1);
        return *new_slot;
    }

    template <typename ConstructGapFn>
    auto insert_with_reallocation(size_type index, size_type count, ConstructGapFn&& construct_gap) -> iterator {
        auto const current_size = size();
        auto* old_raw_block = block_ptr();
        block_guard bguard{this, allocate_block(next_growth_capacity(current_size + count))};
        auto* new_elems = bguard.ptr->elements();

        construct_gap(new_elems + index);
        range_guard rguard{this, new_elems + index, new_elems + index + count};

        relocate_to_split_block(old_raw_block, current_size, bguard.ptr, index, count);

        rguard.dismiss();
        commit_block(bguard.release(), current_size + count);
        return new_elems + index;
    }

    template <typename It, typename Sentinel>
    auto insert_input_range(size_type index, It first, Sentinel last) -> iterator {
        auto const old_size = size();
        for (; first != last; ++first) {
            emplace_back(*first);
        }
        auto* ptr = data();
        if (ptr != nullptr && index < old_size && size() > old_size) {
            std::rotate(ptr + index, ptr + old_size, ptr + size());
        }
        return ptr + index;
    }

    auto insert_fill_impl(size_type index, size_type count, T const& value) -> iterator {
        auto const current_size = size();
        if (current_size + count > capacity()) {
            return insert_with_reallocation(index, count, [&](pointer slot) -> void {
                fill_construct_range(slot, count, value);
            });
        }

        auto* ptr = block_ptr()->elements();
        auto const elems_after = current_size - index;
        if (elems_after == 0) {
            fill_construct_range(ptr + index, count, value);
        } else if (elems_after > count) {
            vault::algorithms::uninitialized_copy(
                std::make_move_iterator(ptr + current_size - count),
                std::make_move_iterator(ptr + current_size),
                ptr + current_size,
                alloc_
            );
            std::move_backward(ptr + index, ptr + current_size - count, ptr + current_size);
            std::fill_n(ptr + index, count, value);
        } else {
            fill_construct_range(ptr + current_size, count - elems_after, value);
            vault::algorithms::uninitialized_copy(
                std::make_move_iterator(ptr + index),
                std::make_move_iterator(ptr + current_size),
                ptr + index + count,
                alloc_
            );
            std::fill_n(ptr + index, elems_after, value);
        }
        set_size(current_size + count);
        return ptr + index;
    }

    template <typename ForwardIt, typename Sentinel>
    auto insert_range_impl(size_type index, size_type count, ForwardIt first, Sentinel last) -> iterator {
        auto const current_size = size();
        if (count == 0) return data() + index;
        if (current_size + count > capacity()) {
            return insert_with_reallocation(index, count, [&](pointer slot) -> void {
                vault::algorithms::uninitialized_copy(first, last, slot, alloc_);
            });
        }

        if constexpr (!std::forward_iterator<ForwardIt>) {
            return insert_input_range(index, std::move(first), std::move(last));
        } else {
            auto* ptr = block_ptr()->elements();
            auto const elems_after = current_size - index;
            if (elems_after == 0) {
                vault::algorithms::uninitialized_copy(first, last, ptr + index, alloc_);
            } else if (elems_after > count) {
                vault::algorithms::uninitialized_copy(
                    std::make_move_iterator(ptr + current_size - count),
                    std::make_move_iterator(ptr + current_size),
                    ptr + current_size,
                    alloc_
                );
                std::move_backward(ptr + index, ptr + current_size - count, ptr + current_size);
                for (size_type k = 0; k < count; ++k, (void)++first) {
                    assign_element(ptr[index + k], *first);
                }
            } else {
                auto mid = first;
                for (size_type k = 0; k < elems_after; ++k) {
                    ++mid;
                }
                vault::algorithms::uninitialized_copy(mid, last, ptr + current_size, alloc_);
                vault::algorithms::uninitialized_copy(
                    std::make_move_iterator(ptr + index),
                    std::make_move_iterator(ptr + current_size),
                    ptr + index + count,
                    alloc_
                );
                for (size_type k = 0; k < elems_after; ++k, (void)++first) {
                    assign_element(ptr[index + k], *first);
                }
            }
            set_size(current_size + count);
            return ptr + index;
        }
    }
};

// ------------------------------------------------------------------------
// Non-Member Operators & Functions
// ------------------------------------------------------------------------

template <typename T, typename Allocator, typename SizeType>
[[nodiscard]] auto operator==(fam_vector<T, Allocator, SizeType> const& lhs,
                              fam_vector<T, Allocator, SizeType> const& rhs) -> bool {
    return lhs.size() == rhs.size() && std::equal(lhs.begin(), lhs.end(), rhs.begin());
}

template <typename T, typename Allocator, typename SizeType>
requires requires(T const& a, T const& b) { std::compare_three_way{}(a, b); }
[[nodiscard]] auto operator<=>(fam_vector<T, Allocator, SizeType> const& lhs,
                               fam_vector<T, Allocator, SizeType> const& rhs)
    -> decltype(std::lexicographical_compare_three_way(
        lhs.begin(), lhs.end(), rhs.begin(), rhs.end(), std::compare_three_way{}
    )) {
    return std::lexicographical_compare_three_way(
        lhs.begin(), lhs.end(), rhs.begin(), rhs.end(), std::compare_three_way{}
    );
}

template <typename T, typename Allocator, typename SizeType, typename U = T>
auto erase(fam_vector<T, Allocator, SizeType>& c, U const& value) -> SizeType {
    auto it = std::remove(c.begin(), c.end(), value);
    auto const r = static_cast<SizeType>(c.end() - it);
    c.erase(it, c.end());
    return r;
}

template <typename T, typename Allocator, typename SizeType, typename Pred>
auto erase_if(fam_vector<T, Allocator, SizeType>& c, Pred pred) -> SizeType {
    auto it = std::remove_if(c.begin(), c.end(), pred);
    auto const r = static_cast<SizeType>(c.end() - it);
    c.erase(it, c.end());
    return r;
}

template <typename T, typename Allocator, typename SizeType>
auto swap(fam_vector<T, Allocator, SizeType>& lhs, 
          fam_vector<T, Allocator, SizeType>& rhs)
    noexcept(noexcept(lhs.swap(rhs))) -> void {
    lhs.swap(rhs);
}

} // namespace vault::containers

