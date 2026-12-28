#pragma once

#define MZ_TAGGED_PTR_BITS 48
#include <mz/tagged_ptr.hpp>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <memory>
#include <type_traits>
#include <utility>

#include <vault/fam_vector/uninitialized-copy.hpp>
#include <vault/fam_vector/uninitialized-relocate.hpp>

namespace vault::containers {

/**
 * @brief Memory block containing capacity, dynamic size, and a flexible array member.
 */
template <typename T, typename SizeType = std::size_t>
struct alignas(8) fam_block {
    SizeType capacity;
    SizeType size;
    alignas(T) T data[]; 
};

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
    using byte_allocator_type = typename alloc_traits::template rebind_alloc<std::byte>;
    using byte_alloc_traits = std::allocator_traits<byte_allocator_type>;

    static constexpr size_type tag_bits = 19;
    static constexpr size_type size_sentinel = (1ULL << tag_bits) - 1;
    static constexpr size_type max_inline_size = size_sentinel - 1;

    mz::tagged_ptr<block_type, size_type> block_{nullptr};
    [[no_unique_address]] Allocator alloc_;

    // ------------------------------------------------------------------------
    // Internal Memory Management
    // ------------------------------------------------------------------------

    [[nodiscard]] auto allocate_block(size_type cap) -> block_type* {
        auto byte_alloc = byte_allocator_type{alloc_};
        auto const total_bytes = sizeof(block_type) + (cap * sizeof(T));
        auto* raw_memory = byte_alloc_traits::allocate(byte_alloc, total_bytes);
        return reinterpret_cast<block_type*>(raw_memory);
    }

    auto deallocate_block(block_type* ptr) noexcept -> void {
        if (ptr != nullptr) {
            auto byte_alloc = byte_allocator_type{alloc_};
            auto const total_bytes = sizeof(block_type) + (ptr->capacity * sizeof(T));
            byte_alloc_traits::deallocate(byte_alloc, reinterpret_cast<std::byte*>(ptr), total_bytes);
        }
    }

    auto set_size(size_type new_size) noexcept -> void {
        block_.get()->size = new_size;
        block_.set_tag(new_size > max_inline_size ? size_sentinel : new_size);
    }

public:
    // ------------------------------------------------------------------------
    // Observers & Adopters
    // ------------------------------------------------------------------------

    [[nodiscard]] constexpr auto get_allocator() const noexcept -> allocator_type {
        return alloc_;
    }

    [[nodiscard]] static auto adopt_raw_block(block_type* raw_ptr, allocator_type const& alloc) noexcept -> fam_vector {
        fam_vector vec{alloc};
        if (raw_ptr) {
            vec.block_.reset(raw_ptr);
            vec.set_size(raw_ptr->size);
        }
        return vec;
    }

    [[nodiscard]] auto release_raw_block() noexcept -> block_type* {
        auto* raw_ptr = block_.get();
        block_.reset(nullptr);
        return raw_ptr;
    }

    // ------------------------------------------------------------------------
    // Constructors & Destructors
    // ------------------------------------------------------------------------

    [[nodiscard]] fam_vector() noexcept(noexcept(Allocator())) = default;
    
    [[nodiscard]] explicit fam_vector(allocator_type const& alloc) noexcept : alloc_{alloc} {}

    template <std::input_iterator InputIt>
    requires std::is_constructible_v<T, std::iter_value_t<InputIt>>
    [[nodiscard]] fam_vector(InputIt first, InputIt last, allocator_type const& alloc = allocator_type{})
        : alloc_{alloc} {
        if constexpr (std::forward_iterator<InputIt>) {
            auto const count = static_cast<size_type>(std::distance(first, last));
            if (count == 0) return;
            auto* raw_block = allocate_block(count);
            raw_block->capacity = count;
            block_.reset(raw_block);
            try {
                auto const res = vault::algorithms::uninitialized_copy(first, last, raw_block->data, alloc_);
                set_size(res.value);
            } catch (...) {
                deallocate_block(block_.get());
                block_.reset(nullptr);
                throw;
            }
        } else {
            try {
                std::ranges::copy(first, last, std::back_inserter(*this));
            } catch (...) {
                clear();
                deallocate_block(block_.get());
                block_.reset(nullptr);
                throw;
            }
        }
    }

    template <std::ranges::input_range R>
    requires std::is_constructible_v<T, std::ranges::range_value_t<R>>
    [[nodiscard]] explicit fam_vector(std::from_range_t, R&& r, allocator_type const& alloc = allocator_type{})
        : fam_vector(std::ranges::begin(r), std::ranges::end(r), alloc) {}

    [[nodiscard]] fam_vector(fam_vector const& other)
        : fam_vector(other.begin(), other.end(), alloc_traits::select_on_container_copy_construction(other.alloc_)) {}

    [[nodiscard]] fam_vector(fam_vector const& other, allocator_type const& alloc)
        : fam_vector(other.begin(), other.end(), alloc) {}

    [[nodiscard]] fam_vector(fam_vector&& other) noexcept
        : block_{std::exchange(other.block_, nullptr)},
          alloc_{std::move(other.alloc_)} {}

    [[nodiscard]] fam_vector(fam_vector&& other, allocator_type const& alloc)
        : alloc_{alloc} {
        if constexpr (alloc_traits::is_always_equal::value) {
            block_ = std::exchange(other.block_, nullptr);
        } else if (alloc_ == other.alloc_) {
            block_ = std::exchange(other.block_, nullptr);
        } else {
            // FIXME: Move iterator is never contiguous, so this pessimizes construction from contiguous iterator ranges.
            block_ = std::exchange
               (fam_vector{std::make_move_iterator(other.begin()), std::make_move_iterator(other.end()), alloc_}.block_, nullptr);
        }
    }

    ~fam_vector() {
        clear();
        deallocate_block(block_.get());
    }

    // ------------------------------------------------------------------------
    // Assignments
    // ------------------------------------------------------------------------

    template <std::input_iterator InputIt>
    requires std::is_constructible_v<T, std::iter_value_t<InputIt>>
    auto assign(InputIt first, InputIt last) -> void {
        this->swap(fam_vector{first, last, alloc_});
    }

    auto operator=(fam_vector const& other) -> fam_vector& {
        if (this != &other) {
            if constexpr (alloc_traits::propagate_on_container_copy_assignment::value) {
                if (alloc_ != other.alloc_) {
                    clear();
                    deallocate_block(block_.get());
                    block_.reset(nullptr);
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
            block_ = std::exchange(other.block_, nullptr);
        } else if (alloc_ == other.alloc_) {
            clear();
            deallocate_block(block_.get());
            block_ = std::exchange(other.block_, nullptr);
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
        auto byte_alloc = byte_allocator_type{alloc_};
        auto const max_bytes = byte_alloc_traits::max_size(byte_alloc);
        if (max_bytes <= sizeof(block_type)) {
            return 0;
        }
        return (max_bytes - sizeof(block_type)) / sizeof(T);
    }

    // ------------------------------------------------------------------------
    // Element Access
    // ------------------------------------------------------------------------

    [[nodiscard]] constexpr auto data() noexcept -> pointer {
        return block_ ? block_.get()->data : nullptr;
    }

    [[nodiscard]] constexpr auto data() const noexcept -> const_pointer {
        return block_ ? block_.get()->data : nullptr;
    }

    [[nodiscard]] constexpr auto begin() noexcept -> iterator { return data(); }
    [[nodiscard]] constexpr auto end() noexcept -> iterator { return data() + size(); }
    
    [[nodiscard]] constexpr auto begin() const noexcept -> const_iterator { return data(); }
    [[nodiscard]] constexpr auto end() const noexcept -> const_iterator { return data() + size(); }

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
            alloc_traits::construct(alloc_, raw_block->data + current_size, std::move(temp));
        } else {
            auto* raw_block = block_.get();
            alloc_traits::construct(alloc_, raw_block->data + current_size, std::forward<Args>(args)...);
        }
        
        set_size(current_size + 1);
        return block_.get()->data[current_size];
    }

    auto push_back(T const& value) -> void { emplace_back(value); }
    auto push_back(T&& value) -> void { emplace_back(std::move(value)); }

    auto pop_back() -> void {
        auto const current_size = size();
        if (current_size > 0) {
            auto const new_size = current_size - 1;
            alloc_traits::destroy(alloc_, block_.get()->data + new_size);
            set_size(new_size);
        }
    }

    auto clear() noexcept -> void {
        if (!block_) return; 
        
        auto* raw_block = block_.get();
        auto const current_size = size();
        for (size_type i = 0; i < current_size; ++i) {
            alloc_traits::destroy(alloc_, raw_block->data + i);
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
   auto grow(size_type min_capacity) -> void {
        auto const current_cap = capacity();
        auto const new_cap = std::max(min_capacity, current_cap > 0 ? current_cap * 2 : static_cast<size_type>(4));
        
        auto* new_raw_block = allocate_block(new_cap);
        new_raw_block->capacity = new_cap;
        
        auto const current_size = size();
        auto* old_raw_block = block_.get();
        
        try {
            if (old_raw_block != nullptr) {
                // Relocate handles move_if_noexcept, target rollback, and source destruction.
                vault::algorithms::uninitialized_relocate(
                    old_raw_block->data, 
                    old_raw_block->data + current_size, 
                    new_raw_block->data, 
                    alloc_
                );
            }
        } catch (...) {
            // If relocation fails, old_raw_block elements are still perfectly valid. 
            // We just dump the new allocation and propagate.
            deallocate_block(new_raw_block);
            throw;
        }
        // Relocation succeeded. Elements in old_raw_block were safely destroyed by the algorithm.
        deallocate_block(old_raw_block);
        block_.reset(new_raw_block);
        set_size(current_size);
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

