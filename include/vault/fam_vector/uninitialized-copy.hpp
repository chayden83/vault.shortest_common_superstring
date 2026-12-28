#pragma once

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <memory>
#include <type_traits>

namespace vault::algorithms {

/**
 * @brief Allocator-aware algorithm to copy elements into uninitialized memory.
 * @details Seamlessly acts as both a standard std::uninitialized_copy and an 
 *          allocator-aware variant via the defaulted trailing allocator parameter.
 *          Returns an out_value_result tracking the number of constructed elements.
 */
template <std::input_iterator I, std::sentinel_for<I> S, typename O, typename Alloc = std::allocator<std::iter_value_t<O>>>
requires std::is_constructible_v<std::iter_value_t<O>, std::iter_reference_t<I>>
constexpr auto uninitialized_copy(I first, S last, O out, Alloc alloc = {}) -> std::ranges::out_value_result<O, std::size_t> {
    
    using T = std::iter_value_t<O>;
    using alloc_traits = std::allocator_traits<Alloc>;

    if !consteval {
        // 1. Runtime Alignment Assertion
        if constexpr (std::contiguous_iterator<O>) {
            auto const address = reinterpret_cast<std::uintptr_t>(std::to_address(out));
            assert(address % alignof(T) == 0 && "vault::algorithms::uninitialized_copy: Destination memory is misaligned!");
        }

        // 2. Runtime O(1) Optimization
        if constexpr (std::contiguous_iterator<I> && 
                      std::contiguous_iterator<O> &&
                      std::sized_sentinel_for<S, I> &&
                      std::is_trivially_copy_constructible_v<T> &&
                      std::is_same_v<std::remove_cvref_t<std::iter_reference_t<I>>, T> &&
                      alloc_traits::is_always_equal::value) {
            
            auto const count = static_cast<std::size_t>(std::distance(first, last));
            if (count > 0) {
                std::memcpy(std::to_address(out), std::to_address(first), count * sizeof(T));
            }
            return {out + count, count};
        }
    }

    // 3. Fallback: Constant Evaluation OR Complex Runtime Types
    O current_out = out;
    std::size_t constructed = 0;
    
    try {
        for (; first != last; ++first, (void)++current_out, ++constructed) {
            alloc_traits::construct(alloc, std::to_address(current_out), *first);
        }
        return {current_out, constructed};
    } catch (...) {
        for (O it = out; it != current_out; ++it) {
            alloc_traits::destroy(alloc, std::to_address(it));
        }
        throw;
    }
}

} // namespace vault::algorithms
