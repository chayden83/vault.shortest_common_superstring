#pragma once

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <memory>
#include <type_traits>
#include <utility>

#include <vault/core/concepts.hpp>
#include <vault/core/uninitialized-copy.hpp>

namespace vault::algorithms {

// Concept to cleanly gate the memcpy optimization
template <typename I, typename S, typename O, typename Alloc>
concept trivially_relocatable =
    std::contiguous_iterator<I> &&
    std::sized_sentinel_for<S, I> &&
    std::contiguous_iterator<O> &&
    std::is_same_v<std::remove_cvref_t<std::iter_reference_t<I>>, std::iter_value_t<O>> &&
    std::is_trivially_copyable_v<std::iter_value_t<O>> &&
    std::is_trivially_move_constructible_v<std::iter_value_t<O>> &&
    std::is_trivially_destructible_v<std::iter_value_t<O>> &&
    !vault::concepts::has_custom_construct<Alloc, std::iter_value_t<O>, decltype(std::move_if_noexcept(*std::declval<I&>()))> &&
    !vault::concepts::has_custom_destroy<Alloc, std::iter_value_t<O>>;

namespace detail {

template <typename I, typename S, typename O, typename Alloc>
constexpr auto relocate_loop(I first, S last, O out, Alloc& alloc) -> std::ranges::in_out_result<I, O> {
    using alloc_traits = std::allocator_traits<Alloc>;

    O current_out = out;
    I current_in = first;

    constexpr bool is_nothrow =
        noexcept(alloc_traits::construct(alloc, std::to_address(current_out), std::move_if_noexcept(*current_in))) &&
        noexcept(*current_in) &&
        noexcept(++current_in) &&
        noexcept(current_in != last);

    if constexpr (is_nothrow) {
        for (; current_in != last; ++current_in, (void)++current_out) {
            alloc_traits::construct(alloc, std::to_address(current_out), std::move_if_noexcept(*current_in));
        }
    } else {
        try {
            for (; current_in != last; ++current_in, (void)++current_out) {
                alloc_traits::construct(alloc, std::to_address(current_out), std::move_if_noexcept(*current_in));
            }
        } catch (...) {
            vault::algorithms::destroy_range(alloc, out, current_out);
            throw;
        }
    }

    vault::algorithms::destroy_range(alloc, first, last);
    return {current_in, current_out};
}

} // namespace detail

/**
 * @brief Allocator-aware algorithm to relocate elements to uninitialized memory.
 * @details Utilizes the strong exception guarantee: moves if noexcept, otherwise copies.
 *          If an exception occurs, target elements are destroyed and source is untouched.
 *          Upon success, source elements are destroyed.
 */
struct uninitialized_relocate_fn {
    template <std::forward_iterator I, std::sentinel_for<I> S, typename O, typename Alloc>
    requires std::is_constructible_v<std::iter_value_t<O>, decltype(std::move_if_noexcept(*std::declval<I&>()))>
    static constexpr auto operator()(I first, S last, O out, Alloc& alloc) -> std::ranges::in_out_result<I, O> {
        using T = std::iter_value_t<O>;

        if !consteval {
            if constexpr (std::contiguous_iterator<O>) {
                auto const address = reinterpret_cast<std::uintptr_t>(std::to_address(out));
                assert(address % alignof(T) == 0 && "vault::algorithms::uninitialized_relocate: Destination is misaligned!");
            }

            if constexpr (trivially_relocatable<I, S, O, Alloc>) {
                auto const count = static_cast<std::size_t>(last - first);
                if (count > 0) {
                    std::memcpy(std::to_address(out), std::to_address(first), count * sizeof(T));
                }
                return {first + count, out + count};
            }
        }

        return detail::relocate_loop(std::move(first), std::move(last), std::move(out), alloc);
    }

    template <std::forward_iterator I, std::sentinel_for<I> S, typename O, typename Alloc>
    requires (!std::is_lvalue_reference_v<Alloc>) &&
             std::is_constructible_v<std::iter_value_t<O>, decltype(std::move_if_noexcept(*std::declval<I&>()))>
    static constexpr auto operator()(I first, S last, O out, Alloc&& alloc) -> std::ranges::in_out_result<I, O> {
        return operator()(std::move(first), std::move(last), std::move(out), alloc);
    }

    template <std::forward_iterator I, std::sentinel_for<I> S, typename O>
    requires std::is_constructible_v<std::iter_value_t<O>, decltype(std::move_if_noexcept(*std::declval<I&>()))>
    static constexpr auto operator()(I first, S last, O out) -> std::ranges::in_out_result<I, O> {
        std::allocator<std::iter_value_t<O>> alloc{};
        return operator()(std::move(first), std::move(last), std::move(out), alloc);
    }
};

inline constexpr uninitialized_relocate_fn uninitialized_relocate{};

} // namespace vault::algorithms
