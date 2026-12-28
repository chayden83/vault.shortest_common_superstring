#pragma once

#define MZ_TAGGED_PTR_BITS 48
#include <mz/tagged_ptr.hpp>

#include <algorithm>
#include <compare>
#include <concepts>
#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <new>
#include <stdexcept>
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

    [[nodiscard]] fam_vector(std::initializer_list<T> init, allocator_type const& alloc = allocator_type{})
        : fam_vector(init.begin(), init.end(), alloc) {}

    template <std::ranges::input_range R>
    requires std::is_constructible_v<T, std::ranges::range_reference_t<R>>
    [[nodiscard]] fam_vector(std::from_range_t, R&& r, allocator_type const& alloc = allocator_type{})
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

    auto assign(size_type count, T const& value) -> void {
        auto temp = fam_vector(count, value, alloc_);
        this->swap(temp);
    }

    auto assign(std::initializer_list<T> ilist) -> void {
        assign(ilist.begin(), ilist.end());
    }

    template <std::ranges::input_range R>
    requires std::is_constructible_v<T, std::ranges::range_reference_t<R>>
    auto assign_range(R&& rg) -> void {
        auto temp = fam_vector(std::from_range, std::forward<R>(rg), alloc_);
        this->swap(temp);
    }

    auto operator=(std::initializer_list<T> ilist) -> fam_vector& {
        assign(ilist);
        return *this;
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

    auto resize(size_type count) -> void {
        auto const current_size = size();
        if (count < current_size) {
            for (size_type i = count; i < current_size; ++i) {
                alloc_traits::destroy(alloc_, block_.get()->elements() + i);
            }
            set_size(count);
        } else if (count > current_size) {
            if (count > capacity()) {
                grow(count);
            }
            auto* raw_block = block_.get();
            size_type constructed = current_size;
            try {
                for (; constructed < count; ++constructed) {
                    alloc_traits::construct(alloc_, raw_block->elements() + constructed);
                }
                set_size(count);
            } catch (...) {
                for (size_type i = current_size; i < constructed; ++i) {
                    alloc_traits::destroy(alloc_, raw_block->elements() + i);
                }
                set_size(current_size);
                throw;
            }
        }
    }

    auto resize(size_type count, T const& value) -> void {
        auto const current_size = size();
        if (count < current_size) {
            for (size_type i = count; i < current_size; ++i) {
                alloc_traits::destroy(alloc_, block_.get()->elements() + i);
            }
            set_size(count);
        } else if (count > current_size) {
            T val_copy(value);
            if (count > capacity()) {
                grow(count);
            }
            auto* raw_block = block_.get();
            size_type constructed = current_size;
            try {
                for (; constructed < count; ++constructed) {
                    alloc_traits::construct(alloc_, raw_block->elements() + constructed, val_copy);
                }
                set_size(count);
            } catch (...) {
                for (size_type i = current_size; i < constructed; ++i) {
                    alloc_traits::destroy(alloc_, raw_block->elements() + i);
                }
                set_size(current_size);
                throw;
            }
        }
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

    [[nodiscard]] constexpr auto at(size_type pos) -> reference {
        if (pos >= size()) {
            throw std::out_of_range("fam_vector::at: index out of range");
        }
        return data()[pos];
    }

    [[nodiscard]] constexpr auto at(size_type pos) const -> const_reference {
        if (pos >= size()) {
            throw std::out_of_range("fam_vector::at: index out of range");
        }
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

    [[nodiscard]] constexpr auto rbegin() noexcept -> reverse_iterator { return reverse_iterator(end()); }
    [[nodiscard]] constexpr auto rend() noexcept -> reverse_iterator { return reverse_iterator(begin()); }

    [[nodiscard]] constexpr auto rbegin() const noexcept -> const_reverse_iterator { return const_reverse_iterator(end()); }
    [[nodiscard]] constexpr auto rend() const noexcept -> const_reverse_iterator { return const_reverse_iterator(begin()); }

    [[nodiscard]] constexpr auto crbegin() const noexcept -> const_reverse_iterator { return rbegin(); }
    [[nodiscard]] constexpr auto crend() const noexcept -> const_reverse_iterator { return rend(); }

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

    template <typename... Args>
    auto emplace(const_iterator pos, Args&&... args) -> iterator {
        auto const current_size = size();
        auto const index = block_ ? static_cast<size_type>(pos - cbegin()) : 0;
        if (index >= current_size) {
            emplace_back(std::forward<Args>(args)...);
            return data() + index;
        }

        T temp(std::forward<Args>(args)...);
        if (current_size == capacity()) {
            grow(current_size + 1);
        }
        auto* ptr = block_.get()->elements();
        alloc_traits::construct(alloc_, ptr + current_size, std::move(ptr[current_size - 1]));
        set_size(current_size + 1);

        for (size_type i = current_size - 1; i > index; --i) {
            ptr[i] = std::move(ptr[i - 1]);
        }
        ptr[index] = std::move(temp);
        return ptr + index;
    }

    auto insert(const_iterator pos, T const& value) -> iterator {
        return emplace(pos, value);
    }

    auto insert(const_iterator pos, T&& value) -> iterator {
        return emplace(pos, std::move(value));
    }

    auto insert(const_iterator pos, size_type count, T const& value) -> iterator {
        auto const index = block_ ? static_cast<size_type>(pos - cbegin()) : 0;
        if (count == 0) return data() + index;
        T val_copy(value);
        return insert_n_elements(index, count, [&](size_type) -> T const& { return val_copy; });
    }

    template <detail::input_iterator_like InputIt>
    requires std::is_constructible_v<T, std::iter_reference_t<InputIt>>
    auto insert(const_iterator pos, InputIt first, InputIt last) -> iterator {
        auto const index = block_ ? static_cast<size_type>(pos - cbegin()) : 0;
        fam_vector temp(std::move(first), std::move(last), alloc_);
        return insert_moved_block(index, temp);
    }

    auto insert(const_iterator pos, std::initializer_list<T> ilist) -> iterator {
        return insert(pos, ilist.begin(), ilist.end());
    }

    template <std::ranges::input_range R>
    requires std::is_constructible_v<T, std::ranges::range_reference_t<R>>
    auto insert_range(const_iterator pos, R&& rg) -> iterator {
        auto const index = block_ ? static_cast<size_type>(pos - cbegin()) : 0;
        fam_vector temp(std::from_range, std::forward<R>(rg), alloc_);
        return insert_moved_block(index, temp);
    }

    template <std::ranges::input_range R>
    requires std::is_constructible_v<T, std::ranges::range_reference_t<R>>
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

    auto erase(const_iterator first, const_iterator last) -> iterator {
        if (!block_ || first >= last || first >= cend()) {
            return const_cast<iterator>(first);
        }
        auto const current_size = size();
        auto const start_idx = static_cast<size_type>(first - cbegin());
        auto const end_idx = last > cend() ? current_size : static_cast<size_type>(last - cbegin());
        auto const count = end_idx - start_idx;
        auto* data_ptr = block_.get()->elements();

        for (size_type i = end_idx; i < current_size; ++i) {
            data_ptr[i - count] = std::move(data_ptr[i]);
        }
        for (size_type i = current_size - count; i < current_size; ++i) {
            alloc_traits::destroy(alloc_, data_ptr + i);
        }
        set_size(current_size - count);
        return data_ptr + start_idx;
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

    template <typename ElementProducer>
    auto insert_n_elements(size_type index, size_type count, ElementProducer&& get_elem) -> iterator {
        if (count == 0) return data() + index;
        auto const current_size = size();
        if (current_size + count > capacity()) {
            grow(current_size + count);
        }
        auto* ptr = block_.get()->elements();

        for (size_type i = current_size; i > index; --i) {
            auto const dest_idx = i - 1 + count;
            auto const src_idx = i - 1;
            if (dest_idx >= current_size) {
                alloc_traits::construct(alloc_, ptr + dest_idx, std::move(ptr[src_idx]));
            } else {
                ptr[dest_idx] = std::move(ptr[src_idx]);
            }
        }

        for (size_type k = 0; k < count; ++k) {
            auto const dest_idx = index + k;
            if (dest_idx >= current_size) {
                alloc_traits::construct(alloc_, ptr + dest_idx, get_elem(k));
            } else {
                ptr[dest_idx] = get_elem(k);
            }
        }
        set_size(current_size + count);
        return ptr + index;
    }

    auto insert_moved_block(size_type index, fam_vector& temp) -> iterator {
        auto const count = temp.size();
        return insert_n_elements(index, count, [&](size_type k) -> T&& {
            return std::move(temp[k]);
        });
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
                               fam_vector<T, Allocator, SizeType> const& rhs) {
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

