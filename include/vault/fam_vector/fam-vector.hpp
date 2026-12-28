#pragma once

#define MZ_TAGGED_PTR_BITS 48
#include <mz/tagged_ptr.hpp>

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

#include <vault/fam_vector/uninitialized-copy.hpp>
#include <vault/fam_vector/uninitialized-relocate.hpp>

namespace vault::containers {

/**
 * @brief Memory block containing capacity, dynamic size, and an element storage area.
 */
template <typename T, typename SizeType = std::size_t, bool TriviallyDestructible = std::is_trivially_destructible_v<T>>
struct alignas(std::max<std::size_t>(8, alignof(T))) fam_block {
    SizeType capacity;
    SizeType size;
    alignas(T) T data[];

    [[nodiscard]] constexpr auto elements() noexcept -> T* { return data; }
    [[nodiscard]] constexpr auto elements() const noexcept -> T const* { return data; }
};

template <typename T, typename SizeType>
struct alignas(std::max<std::size_t>(8, alignof(T))) fam_block<T, SizeType, false> {
    SizeType capacity;
    SizeType size;

    [[nodiscard]] auto elements() noexcept -> T* {
        return std::launder(reinterpret_cast<T*>(this + 1));
    }
    [[nodiscard]] auto elements() const noexcept -> T const* {
        return std::launder(reinterpret_cast<T const*>(this + 1));
    }
};

namespace detail {

template <typename It>
concept input_iterator_like =
    std::input_iterator<It> ||
    (requires(It& it) {
        typename std::iterator_traits<It>::iterator_category;
        requires std::derived_from<typename std::iterator_traits<It>::iterator_category, std::input_iterator_tag>;
        *it;
        ++it;
        { it != it } -> std::convertible_to<bool>;
    });

} // namespace detail

/**
 * @brief An allocator-aware contiguous container optimized with tagged pointers.
 */
template <typename T, typename Allocator = std::allocator<T>, typename SizeType = std::size_t>
class fam_vector {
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

private:
    using block_type = fam_block<T, SizeType>;
    using alloc_traits = std::allocator_traits<Allocator>;

    struct alignas(alignof(block_type)) aligned_storage_unit {
        std::byte bytes[alignof(block_type)];
    };
    using storage_allocator_type = typename alloc_traits::template rebind_alloc<aligned_storage_unit>;
    using storage_alloc_traits = std::allocator_traits<storage_allocator_type>;

    static constexpr size_type tag_bits = 19;
    static constexpr size_type size_sentinel = (1ULL << tag_bits) - 1;
    static constexpr size_type max_inline_size = size_sentinel - 1;

    mz::tagged_ptr<block_type> block_{nullptr};
    [[no_unique_address]] Allocator alloc_;

    // ------------------------------------------------------------------------
    // Internal Memory Management
    // ------------------------------------------------------------------------

    [[nodiscard]] static constexpr auto storage_units_needed(size_type cap) noexcept -> std::size_t {
        auto const total_bytes = sizeof(block_type) + (cap * sizeof(T));
        auto const unit_size = sizeof(aligned_storage_unit);
        return (total_bytes + unit_size - 1) / unit_size;
    }

    [[nodiscard]] auto allocate_block(size_type cap) -> block_type* {
        auto storage_alloc = storage_allocator_type{alloc_};
        auto const units = storage_units_needed(cap);
        auto* raw_memory = storage_alloc_traits::allocate(storage_alloc, units);
        return reinterpret_cast<block_type*>(raw_memory);
    }

    auto deallocate_block(block_type* ptr) noexcept -> void {
        if (ptr != nullptr) {
            auto storage_alloc = storage_allocator_type{alloc_};
            auto const units = storage_units_needed(ptr->capacity);
            storage_alloc_traits::deallocate(storage_alloc, reinterpret_cast<aligned_storage_unit*>(ptr), units);
        }
    }

    auto set_size(size_type new_size) noexcept -> void {
        block_.get()->size = new_size;
        block_.tag(new_size > max_inline_size ? size_sentinel : new_size);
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
        if (raw_ptr) {
            vec.block_.reset(raw_ptr);
            vec.set_size(raw_ptr->size);
        }
        return vec;
    }

    [[nodiscard]] auto release_raw_block() noexcept -> block_type* {
        auto* raw_ptr = block_.get();
        block_.reset();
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
        auto* raw_block = allocate_block(count);
        raw_block->capacity = count;
        block_.reset(raw_block);
        size_type constructed = 0;
        try {
            for (; constructed < count; ++constructed) {
                alloc_traits::construct(alloc_, raw_block->elements() + constructed);
            }
            set_size(count);
        } catch (...) {
            for (size_type i = 0; i < constructed; ++i) {
                alloc_traits::destroy(alloc_, raw_block->elements() + i);
            }
            deallocate_block(raw_block);
            block_.reset();
            throw;
        }
    }

    [[nodiscard]] fam_vector(size_type count, T const& value, allocator_type const& alloc = allocator_type{})
        : alloc_{alloc} {
        if (count == 0) return;
        auto* raw_block = allocate_block(count);
        raw_block->capacity = count;
        block_.reset(raw_block);
        size_type constructed = 0;
        try {
            for (; constructed < count; ++constructed) {
                alloc_traits::construct(alloc_, raw_block->elements() + constructed, value);
            }
            set_size(count);
        } catch (...) {
            for (size_type i = 0; i < constructed; ++i) {
                alloc_traits::destroy(alloc_, raw_block->elements() + i);
            }
            deallocate_block(raw_block);
            block_.reset();
            throw;
        }
    }

    template <detail::input_iterator_like InputIt>
    requires std::is_constructible_v<T, std::iter_reference_t<InputIt>>
    [[nodiscard]] fam_vector(InputIt first, InputIt last, allocator_type const& alloc = allocator_type{})
        : alloc_{alloc} {
        if constexpr (std::forward_iterator<InputIt>) {
            auto const count = static_cast<size_type>(std::distance(first, last));
            if (count == 0) return;
            auto* raw_block = allocate_block(count);
            raw_block->capacity = count;
            block_.reset(raw_block);
            try {
                auto const res = vault::algorithms::uninitialized_copy(first, last, raw_block->elements(), alloc_);
                set_size(res.value);
            } catch (...) {
                deallocate_block(block_.get());
                block_.reset();
                throw;
            }
        } else {
            try {
                for (; first != last; ++first) {
                    emplace_back(*first);
                }
            } catch (...) {
                clear();
                deallocate_block(block_.get());
                block_.reset();
                throw;
            }
        }
    }

    template <std::ranges::input_range R>
    requires std::is_constructible_v<T, std::ranges::range_value_t<R>>
    [[nodiscard]] explicit fam_vector(std::from_range_t, R&& r, allocator_type const& alloc = allocator_type{})
        : fam_vector(std::ranges::begin(r), std::ranges::end(r), alloc) {}

    [[nodiscard]] fam_vector(fam_vector const& other)
        : fam_vector(other.cbegin(), other.cend(), alloc_traits::select_on_container_copy_construction(other.alloc_)) {}

    [[nodiscard]] fam_vector(fam_vector const& other, allocator_type const& alloc)
        : fam_vector(other.cbegin(), other.cend(), alloc) {}

    [[nodiscard]] fam_vector(fam_vector&& other) noexcept
        : block_{std::exchange(other.block_, {})},
          alloc_{std::move(other.alloc_)} {}

    [[nodiscard]] fam_vector(fam_vector&& other, allocator_type const& alloc)
        : alloc_{alloc} {
        if constexpr (alloc_traits::is_always_equal::value) {
            block_ = std::exchange(other.block_, {});
        } else if (alloc_ == other.alloc_) {
            block_ = std::exchange(other.block_, {});
        } else {
            // FIXME: Move iterator is never contiguous, so this pessimizes construction from contiguous iterator ranges.
            auto temp = fam_vector{std::make_move_iterator(other.begin()), std::make_move_iterator(other.end()), alloc_};
            block_ = std::exchange(temp.block_, {});
        }
    }

    ~fam_vector() {
        clear();
        deallocate_block(block_.get());
    }

    // ------------------------------------------------------------------------
    // Assignments
    // ------------------------------------------------------------------------

    template <detail::input_iterator_like InputIt>
    requires std::is_constructible_v<T, std::iter_reference_t<InputIt>>
    auto assign(InputIt first, InputIt last) -> void {
        auto temp = fam_vector{std::move(first), std::move(last), alloc_};
        this->swap(temp);
    }

    auto operator=(fam_vector const& other) -> fam_vector& {
        if (this != &other) {
            if constexpr (alloc_traits::propagate_on_container_copy_assignment::value) {
                if (alloc_ != other.alloc_) {
                    clear();
                    deallocate_block(block_.get());
                    block_.reset();
                }
                alloc_ = other.alloc_;
            }
            auto temp = fam_vector{other, alloc_};
            this->swap(temp);
        }
        return *this;
    }

    auto operator=(fam_vector&& other) noexcept(alloc_traits::propagate_on_container_move_assignment::value || 
                                                alloc_traits::is_always_equal::value) -> fam_vector& {
        if (this == &other) return *this;

        if constexpr (alloc_traits::propagate_on_container_move_assignment::value) {
            clear();
            deallocate_block(block_.get());
            alloc_ = std::move(other.alloc_);
            block_ = std::exchange(other.block_, {});
        } else if (alloc_ == other.alloc_) {
            clear();
            deallocate_block(block_.get());
            block_ = std::exchange(other.block_, {});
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
        if (!block_) return 0; 
        auto const t = block_.tag();
        return (t == size_sentinel) ? block_.get()->size : t;
    }

    [[nodiscard]] constexpr auto capacity() const noexcept -> size_type {
        return block_ ? block_.get()->capacity : 0;
    }

    [[nodiscard]] constexpr auto empty() const noexcept -> bool {
        return size() == 0;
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
            deallocate_block(block_.get());
            block_.reset();
            return;
        }
        reallocate(current_sz);
    }

    // ------------------------------------------------------------------------
    // Element Access
    // ------------------------------------------------------------------------

    [[nodiscard]] constexpr auto data() noexcept -> pointer {
        return block_ ? block_.get()->elements() : nullptr;
    }

    [[nodiscard]] constexpr auto data() const noexcept -> const_pointer {
        return block_ ? block_.get()->elements() : nullptr;
    }

    [[nodiscard]] constexpr auto operator[](size_type pos) noexcept -> reference {
        return data()[pos];
    }

    [[nodiscard]] constexpr auto operator[](size_type pos) const noexcept -> const_reference {
        return data()[pos];
    }

    [[nodiscard]] constexpr auto front() noexcept -> reference {
        return data()[0];
    }

    [[nodiscard]] constexpr auto front() const noexcept -> const_reference {
        return data()[0];
    }

    [[nodiscard]] constexpr auto back() noexcept -> reference {
        return data()[size() - 1];
    }

    [[nodiscard]] constexpr auto back() const noexcept -> const_reference {
        return data()[size() - 1];
    }

    [[nodiscard]] constexpr auto begin() noexcept -> iterator { return data(); }
    [[nodiscard]] constexpr auto end() noexcept -> iterator { return data() + size(); }
    
    [[nodiscard]] constexpr auto begin() const noexcept -> const_iterator { return data(); }
    [[nodiscard]] constexpr auto end() const noexcept -> const_iterator { return data() + size(); }

    [[nodiscard]] constexpr auto cbegin() const noexcept -> const_iterator { return begin(); }
    [[nodiscard]] constexpr auto cend() const noexcept -> const_iterator { return end(); }

    // ------------------------------------------------------------------------
    // Modifiers
    // ------------------------------------------------------------------------

    template <typename... Args>
    auto emplace_back(Args&&... args) -> reference {
        auto const current_size = size();
        if (current_size == capacity()) {
            T temp(std::forward<Args>(args)...);
            grow(current_size + 1);
            auto* raw_block = block_.get();
            alloc_traits::construct(alloc_, raw_block->elements() + current_size, std::move(temp));
        } else {
            auto* raw_block = block_.get();
            alloc_traits::construct(alloc_, raw_block->elements() + current_size, std::forward<Args>(args)...);
        }
        
        set_size(current_size + 1);
        return block_.get()->elements()[current_size];
    }

    auto push_back(T const& value) -> void { emplace_back(value); }
    auto push_back(T&& value) -> void { emplace_back(std::move(value)); }

    auto pop_back() -> void {
        auto const current_size = size();
        if (current_size > 0) {
            auto const new_size = current_size - 1;
            alloc_traits::destroy(alloc_, block_.get()->elements() + new_size);
            set_size(new_size);
        }
    }

    auto erase(const_iterator pos) -> iterator {
        if (!block_ || pos < cbegin() || pos >= cend()) {
            return end();
        }
        auto const index = static_cast<size_type>(pos - cbegin());
        auto const current_size = size();
        auto* data_ptr = block_.get()->elements();

        for (size_type i = index; i + 1 < current_size; ++i) {
            data_ptr[i] = std::move(data_ptr[i + 1]);
        }
        alloc_traits::destroy(alloc_, data_ptr + current_size - 1);
        set_size(current_size - 1);
        return data_ptr + index;
    }

    auto clear() noexcept -> void {
        if (!block_) return; 
        
        auto* raw_block = block_.get();
        auto const current_size = size();
        for (size_type i = 0; i < current_size; ++i) {
            alloc_traits::destroy(alloc_, raw_block->elements() + i);
        }
        set_size(0);
    }

    auto swap(fam_vector& other) noexcept(alloc_traits::propagate_on_container_swap::value || 
                                          alloc_traits::is_always_equal::value) -> void {
        auto temp_block = block_;
        block_ = other.block_;
        other.block_ = temp_block;
        
        if constexpr (alloc_traits::propagate_on_container_swap::value) {
            std::swap(alloc_, other.alloc_);
        }
    }

private:
    auto reallocate(size_type new_cap) -> void {
        auto* new_raw_block = allocate_block(new_cap);
        new_raw_block->capacity = new_cap;

        auto const current_size = size();
        auto* old_raw_block = block_.get();

        try {
            if (old_raw_block != nullptr && current_size > 0) {
                vault::algorithms::uninitialized_relocate(
                    old_raw_block->elements(),
                    old_raw_block->elements() + current_size,
                    new_raw_block->elements(),
                    alloc_
                );
            }
        } catch (...) {
            deallocate_block(new_raw_block);
            throw;
        }

        deallocate_block(old_raw_block);
        block_.reset(new_raw_block);
        set_size(current_size);
    }

    auto grow(size_type min_capacity) -> void {
        auto const current_cap = capacity();
        auto const new_cap = std::max(min_capacity, current_cap > 0 ? current_cap * 2 : static_cast<size_type>(1));
        reallocate(new_cap);
    }
};

// ------------------------------------------------------------------------
// Non-Member ADL Swap
// ------------------------------------------------------------------------

template <typename T, typename Allocator, typename SizeType>
auto swap(fam_vector<T, Allocator, SizeType>& lhs, 
          fam_vector<T, Allocator, SizeType>& rhs)
    noexcept(noexcept(lhs.swap(rhs))) -> void {
    lhs.swap(rhs);
}

} // namespace vault::containers

