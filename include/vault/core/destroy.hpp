#pragma once

#include <cstddef>
#include <iterator>
#include <memory>
#include <ranges>
#include <type_traits>
#include <utility>

#include <vault/core/concepts.hpp>
#include <vault/core/lifetime.hpp>

namespace vault::algorithms {

/**
 * @brief Allocator-aware counterpart to std::ranges::destroy.
 * @details Destroys elements in a range using the optional trailing allocator.
 *          Elides iteration completely when T is trivially destructible and the
 *          allocator has no custom destroy().
 */
struct destroy_fn {
    template <std::input_iterator It, std::sentinel_for<It> S, typename Alloc = std::allocator<std::iter_value_t<It>>>
    requires vault::concepts::allocator_destroyable<Alloc, std::iter_value_t<It>>
    static constexpr auto operator()(It first, S last, Alloc&& alloc = Alloc{}) noexcept -> void {
        using T       = std::iter_value_t<It>;
        using alloc_t = std::remove_cvref_t<Alloc>;
        if constexpr (!std::is_trivially_destructible_v<T> || vault::concepts::has_custom_destroy<alloc_t, T>) {
            for (; first != last; ++first) {
                vault::algorithms::destroy_at(std::addressof(*first), alloc);
            }
        }
    }

    template <std::input_iterator It, typename Alloc = std::allocator<std::iter_value_t<It>>>
    requires vault::concepts::allocator_destroyable<Alloc, std::iter_value_t<It>>
    static constexpr auto operator()(It first, std::size_t count, Alloc&& alloc = Alloc{}) noexcept -> void {
        using T       = std::iter_value_t<It>;
        using alloc_t = std::remove_cvref_t<Alloc>;
        if constexpr (!std::is_trivially_destructible_v<T> || vault::concepts::has_custom_destroy<alloc_t, T>) {
            auto const diff = static_cast<std::iter_difference_t<It>>(count);
            if constexpr (std::random_access_iterator<It>) {
                operator()(first, first + diff, alloc);
            } else {
                operator()(std::counted_iterator(std::move(first), diff), std::default_sentinel, alloc);
            }
        }
    }

    template <std::ranges::input_range R, typename Alloc = std::allocator<std::ranges::range_value_t<R>>>
    requires vault::concepts::allocator_destroyable<Alloc, std::ranges::range_value_t<R>>
    static constexpr auto operator()(R&& r, Alloc&& alloc = Alloc{}) noexcept -> void {
        operator()(std::ranges::begin(r), std::ranges::end(r), alloc);
    }
};

inline constexpr destroy_fn destroy{};

} // namespace vault::algorithms
