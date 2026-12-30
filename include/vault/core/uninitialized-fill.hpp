#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <memory>
#include <ranges>
#include <type_traits>
#include <utility>

#include <vault/core/concepts.hpp>
#include <vault/core/destroy.hpp>
#include <vault/core/lifetime.hpp>

namespace vault::algorithms {

namespace detail {

template <typename O, typename S, typename T, typename Alloc>
concept memset_fillable =
    std::contiguous_iterator<O> &&
    std::sized_sentinel_for<S, O> &&
    (sizeof(std::iter_value_t<O>) == 1) &&
    std::is_trivially_copyable_v<std::iter_value_t<O>> &&
    std::is_same_v<std::remove_cvref_t<T>, std::iter_value_t<O>> &&
    !vault::concepts::has_custom_construct<Alloc, std::iter_value_t<O>, T const&>;

template <typename O>
[[nodiscard]] constexpr auto fill_address(O const& it) noexcept -> std::iter_value_t<O>* {
    if constexpr (std::contiguous_iterator<O>) {
        return std::to_address(it);
    } else {
        return std::addressof(*it);
    }
}

template <typename O, typename S, typename T, typename Alloc>
constexpr auto fill_loop(O first, S last, T const& value, Alloc& alloc) -> std::ranges::out_value_result<O, std::size_t> {
    auto current     = first;
    auto constructed = std::size_t{0};

    constexpr bool is_nothrow =
        noexcept(vault::algorithms::construct_at(alloc, detail::fill_address(current), value)) &&
        noexcept(++current) &&
        noexcept(current != last);

    if constexpr (is_nothrow) {
        for (; current != last; ++current, ++constructed) {
            vault::algorithms::construct_at(alloc, detail::fill_address(current), value);
        }
        return {current, constructed};
    } else {
        try {
            for (; current != last; ++current, ++constructed) {
                vault::algorithms::construct_at(alloc, detail::fill_address(current), value);
            }
            return {current, constructed};
        } catch (...) {
            vault::algorithms::destroy(first, current, alloc);
            throw;
        }
    }
}

} // namespace detail

/**
 * @brief Allocator-aware algorithm to fill uninitialized memory with copies of a value.
 * @details Mirrors std::ranges::uninitialized_fill with an optional trailing allocator
 *          parameter and returns an out_value_result tracking the end iterator and
 *          number of constructed elements.
 */
struct uninitialized_fill_fn {
    template <
        std::forward_iterator O,
        std::sentinel_for<O> S,
        typename T     = std::iter_value_t<O>,
        typename Alloc = std::allocator<std::iter_value_t<O>>>
    requires vault::concepts::allocator_constructible<Alloc, std::iter_value_t<O>, T const&> &&
             vault::concepts::allocator_destroyable<Alloc, std::iter_value_t<O>>
    static constexpr auto operator()(O first, S last, T const& value, Alloc&& alloc = Alloc{})
        -> std::ranges::out_value_result<O, std::size_t> {
        using value_t = std::iter_value_t<O>;
        using alloc_t = std::remove_cvref_t<Alloc>;

        if !consteval {
            if constexpr (std::contiguous_iterator<O>) {
                auto const address = reinterpret_cast<std::uintptr_t>(std::to_address(first));
                assert(address % alignof(value_t) == 0 && "vault::algorithms::uninitialized_fill: Destination memory is misaligned!");
            }

            if constexpr (detail::memset_fillable<O, S, T, alloc_t>) {
                auto const count = static_cast<std::size_t>(last - first);
                if (count > 0) {
                    std::memset(std::to_address(first), static_cast<unsigned char>(value), count);
                }
                return {first + count, count};
            }
        }

        return detail::fill_loop(std::move(first), std::move(last), value, alloc);
    }

    template <
        std::forward_iterator O,
        typename T     = std::iter_value_t<O>,
        typename Alloc = std::allocator<std::iter_value_t<O>>>
    requires vault::concepts::allocator_constructible<Alloc, std::iter_value_t<O>, T const&> &&
             vault::concepts::allocator_destroyable<Alloc, std::iter_value_t<O>>
    static constexpr auto operator()(O first, std::size_t count, T const& value, Alloc&& alloc = Alloc{})
        -> std::ranges::out_value_result<O, std::size_t> {
        auto const diff = static_cast<std::iter_difference_t<O>>(count);
        if constexpr (std::random_access_iterator<O>) {
            return operator()(first, first + diff, value, alloc);
        } else {
            auto res = operator()(std::counted_iterator(std::move(first), diff), std::default_sentinel, value, alloc);
            return {std::move(res.out).base(), res.value};
        }
    }

    template <
        std::ranges::forward_range R,
        typename T     = std::ranges::range_value_t<R>,
        typename Alloc = std::allocator<std::ranges::range_value_t<R>>>
    requires vault::concepts::allocator_constructible<Alloc, std::ranges::range_value_t<R>, T const&> &&
             vault::concepts::allocator_destroyable<Alloc, std::ranges::range_value_t<R>>
    static constexpr auto operator()(R&& r, T const& value, Alloc&& alloc = Alloc{})
        -> std::ranges::out_value_result<std::ranges::borrowed_iterator_t<R>, std::size_t> {
        auto res = operator()(std::ranges::begin(r), std::ranges::end(r), value, alloc);
        if constexpr (std::ranges::borrowed_range<R>) {
            return res;
        } else {
            return {std::ranges::dangling{}, res.value};
        }
    }
};

inline constexpr uninitialized_fill_fn uninitialized_fill{};

} // namespace vault::algorithms
