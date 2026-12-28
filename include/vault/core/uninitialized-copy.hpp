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

namespace vault::algorithms {

struct destroy_range_fn {
    template <typename Alloc, typename It>
    static constexpr auto operator()(Alloc& alloc, It first, It last) noexcept -> void {
        using T = std::iter_value_t<It>;
        if constexpr (!std::is_trivially_destructible_v<T> || vault::concepts::has_custom_destroy<Alloc, T>) {
            for (; first != last; ++first) {
                std::allocator_traits<Alloc>::destroy(alloc, std::to_address(first));
            }
        }
    }
};

inline constexpr destroy_range_fn destroy_range{};

namespace detail {

template <typename I, typename S, typename O, typename Alloc>
concept trivially_copyable_range =
    std::contiguous_iterator<I> &&
    std::contiguous_iterator<O> &&
    std::sized_sentinel_for<S, I> &&
    std::is_trivially_copyable_v<std::iter_value_t<O>> &&
    std::is_trivially_copy_constructible_v<std::iter_value_t<O>> &&
    std::is_same_v<std::remove_cvref_t<std::iter_reference_t<I>>, std::iter_value_t<O>> &&
    !vault::concepts::has_custom_construct<Alloc, std::iter_value_t<O>, std::iter_reference_t<I>>;

template <typename I, typename S, typename O, typename Alloc>
concept trivially_movable_range =
    vault::concepts::is_move_iterator_v<I> &&
    vault::concepts::is_move_iterator_v<S> &&
    std::contiguous_iterator<O> &&
    std::is_trivially_copyable_v<std::iter_value_t<O>> &&
    std::is_trivially_move_constructible_v<std::iter_value_t<O>> &&
    !vault::concepts::has_custom_construct<Alloc, std::iter_value_t<O>, std::iter_reference_t<I>> &&
    requires(I& first, S& last) {
        requires std::contiguous_iterator<std::remove_cvref_t<decltype(first.base())>>;
        requires std::sized_sentinel_for<std::remove_cvref_t<decltype(last.base())>,
                                         std::remove_cvref_t<decltype(first.base())>>;
        requires std::is_same_v<
            std::remove_cvref_t<std::iter_reference_t<std::remove_cvref_t<decltype(first.base())>>>,
            std::iter_value_t<O>>;
    };

template <typename I, typename S, typename O, typename Alloc>
constexpr auto copy_loop(I first, S last, O out, Alloc& alloc) -> std::ranges::out_value_result<O, std::size_t> {
    using alloc_traits = std::allocator_traits<Alloc>;

    O current_out = out;
    std::size_t constructed = 0;

    constexpr bool is_nothrow =
        noexcept(alloc_traits::construct(alloc, std::to_address(current_out), *first)) &&
        noexcept(*first) &&
        noexcept(++first) &&
        noexcept(first != last);

    if constexpr (is_nothrow) {
        for (; first != last; ++first, (void)++current_out, ++constructed) {
            alloc_traits::construct(alloc, std::to_address(current_out), *first);
        }
        return {current_out, constructed};
    } else {
        try {
            for (; first != last; ++first, (void)++current_out, ++constructed) {
                alloc_traits::construct(alloc, std::to_address(current_out), *first);
            }
            return {current_out, constructed};
        } catch (...) {
            vault::algorithms::destroy_range(alloc, out, current_out);
            throw;
        }
    }
}

} // namespace detail

/**
 * @brief Allocator-aware algorithm to copy elements into uninitialized memory.
 * @details Seamlessly acts as both a standard std::uninitialized_copy and an
 *          allocator-aware variant via the trailing allocator parameter.
 *          Returns an out_value_result tracking the number of constructed elements.
 */
struct uninitialized_copy_fn {
    template <std::input_iterator I, std::sentinel_for<I> S, typename O, typename Alloc>
    requires std::is_constructible_v<std::iter_value_t<O>, std::iter_reference_t<I>>
    static constexpr auto operator()(I first, S last, O out, Alloc& alloc) -> std::ranges::out_value_result<O, std::size_t> {
        using T = std::iter_value_t<O>;

        if !consteval {
            if constexpr (std::contiguous_iterator<O>) {
                auto const address = reinterpret_cast<std::uintptr_t>(std::to_address(out));
                assert(address % alignof(T) == 0 && "vault::algorithms::uninitialized_copy: Destination memory is misaligned!");
            }

            if constexpr (detail::trivially_copyable_range<I, S, O, Alloc>) {
                auto const count = static_cast<std::size_t>(last - first);
                if (count > 0) {
                    std::memcpy(std::to_address(out), std::to_address(first), count * sizeof(T));
                }
                return {out + count, count};
            } else if constexpr (detail::trivially_movable_range<I, S, O, Alloc>) {
                auto const count = static_cast<std::size_t>(last.base() - first.base());
                if (count > 0) {
                    std::memcpy(std::to_address(out), std::to_address(first.base()), count * sizeof(T));
                }
                return {out + count, count};
            }
        }

        return detail::copy_loop(std::move(first), std::move(last), std::move(out), alloc);
    }

    template <std::input_iterator I, std::sentinel_for<I> S, typename O, typename Alloc>
    requires (!std::is_lvalue_reference_v<Alloc>) &&
             std::is_constructible_v<std::iter_value_t<O>, std::iter_reference_t<I>>
    static constexpr auto operator()(I first, S last, O out, Alloc&& alloc) -> std::ranges::out_value_result<O, std::size_t> {
        return operator()(std::move(first), std::move(last), std::move(out), alloc);
    }

    template <std::input_iterator I, std::sentinel_for<I> S, typename O>
    requires std::is_constructible_v<std::iter_value_t<O>, std::iter_reference_t<I>>
    static constexpr auto operator()(I first, S last, O out) -> std::ranges::out_value_result<O, std::size_t> {
        std::allocator<std::iter_value_t<O>> alloc{};
        return operator()(std::move(first), std::move(last), std::move(out), alloc);
    }
};

inline constexpr uninitialized_copy_fn uninitialized_copy{};

} // namespace vault::algorithms
