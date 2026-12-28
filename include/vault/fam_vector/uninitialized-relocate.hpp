#pragma once

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <memory>
#include <type_traits>
#include <utility>

namespace vault::algorithms {

// Concept to cleanly gate the memcpy optimization
template <typename I, typename S, typename O, typename Alloc>
concept trivially_relocatable = 
    std::contiguous_iterator<I> &&
    std::sized_sentinel_for<S, I> &&
    std::contiguous_iterator<O> &&
    std::is_same_v<std::remove_cvref_t<std::iter_reference_t<I>>, std::iter_value_t<O>> &&
    std::is_trivially_move_constructible_v<std::iter_value_t<O>> &&
    std::is_trivially_destructible_v<std::iter_value_t<O>> &&
    std::allocator_traits<Alloc>::is_always_equal::value;

/**
 * @brief Allocator-aware algorithm to relocate elements to uninitialized memory.
 * @details Utilizes the strong exception guarantee: moves if noexcept, otherwise copies. 
 *          If an exception occurs, target elements are destroyed and source is untouched. 
 *          Upon success, source elements are destroyed.
 */
template <std::forward_iterator I, std::sentinel_for<I> S, typename O, typename Alloc = std::allocator<std::iter_value_t<O>>>
requires std::is_constructible_v<std::iter_value_t<O>, std::iter_reference_t<I>>
constexpr auto uninitialized_relocate(I first, S last, O out, Alloc alloc = {}) -> std::ranges::in_out_result<I, O> {
    
    using T = std::iter_value_t<O>;
    using alloc_traits = std::allocator_traits<Alloc>;

    if !consteval {
        // 1. Runtime Alignment Assertion
        if constexpr (std::contiguous_iterator<O>) {
            auto const address = reinterpret_cast<std::uintptr_t>(std::to_address(out));
            assert(address % alignof(T) == 0 && "vault::algorithms::uninitialized_relocate: Destination is misaligned!");
        }

        // 2. Runtime O(1) Optimization
        if constexpr (trivially_relocatable<I, S, O, Alloc>) {
            auto const count = static_cast<std::size_t>(std::distance(first, last));
            if (count > 0) {
                std::memcpy(std::to_address(out), std::to_address(first), count * sizeof(T));
            }
            return {first + count, out + count};
        }
    }

    // 3. Fallback: Constant Evaluation OR Complex Runtime Types
    O current_out = out;
    I current_in = first;
    
    try {
        for (; current_in != last; ++current_in, (void)++current_out) {
            alloc_traits::construct(alloc, std::to_address(current_out), std::move_if_noexcept(*current_in));
        }
    } catch (...) {
        for (O it = out; it != current_out; ++it) {
            alloc_traits::destroy(alloc, std::to_address(it));
        }
        throw;
    }

    for (I it = first; it != last; ++it) {
        alloc_traits::destroy(alloc, std::to_address(it));
    }

    return {current_in, current_out};
}

} // namespace vault::algorithms
