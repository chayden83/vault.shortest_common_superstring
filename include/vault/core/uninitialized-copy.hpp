#pragma once

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <memory>
#include <ranges>
#include <type_traits>
#include <utility>

#include <vault/core/concepts.hpp>

namespace vault::algorithms {

namespace detail {

template <typename Alloc, typename T, typename... Args>
consteval auto is_nothrow_allocator_constructible() noexcept -> bool {
    if constexpr (!std::is_const_v<Alloc>) {
        return noexcept(std::allocator_traits<Alloc>::construct(
            std::declval<Alloc&>(), std::declval<T*>(), std::declval<Args>()...
        ));
    } else if constexpr (vault::concepts::has_custom_construct<Alloc, T, Args...>) {
        return noexcept(std::declval<Alloc&>().construct(std::declval<T*>(), std::declval<Args>()...));
    } else {
        return noexcept(std::construct_at(std::declval<T*>(), std::declval<Args>()...));
    }
}

template <typename Alloc, typename T, typename... Args>
inline constexpr bool is_nothrow_allocator_constructible_v =
    is_nothrow_allocator_constructible<Alloc, T, Args...>();

template <typename Alloc, typename T, typename... Args>
constexpr auto allocator_construct(Alloc& alloc, T* p, Args&&... args)
    noexcept(is_nothrow_allocator_constructible_v<Alloc, T, Args...>) -> void {
    if constexpr (!std::is_const_v<Alloc>) {
        std::allocator_traits<Alloc>::construct(alloc, p, std::forward<Args>(args)...);
    } else if constexpr (vault::concepts::has_custom_construct<Alloc, T, Args...>) {
        alloc.construct(p, std::forward<Args>(args)...);
    } else {
        std::construct_at(p, std::forward<Args>(args)...);
    }
}

template <typename Alloc, typename T>
constexpr auto allocator_destroy(Alloc& alloc, T* p) noexcept -> void {
    if constexpr (!std::is_const_v<Alloc>) {
        std::allocator_traits<Alloc>::destroy(alloc, p);
    } else if constexpr (vault::concepts::has_custom_destroy<Alloc, T>) {
        alloc.destroy(p);
    } else {
        std::destroy_at(p);
    }
}

} // namespace detail

struct destroy_range_fn {
    template <typename Alloc, typename It, std::sentinel_for<It> S>
    requires vault::concepts::allocator_destroyable<Alloc, std::iter_value_t<It>>
    static constexpr auto operator()(Alloc&& alloc, It first, S last) noexcept -> void {
        using T = std::iter_value_t<It>;
        using alloc_t = std::remove_cvref_t<Alloc>;
        if constexpr (!std::is_trivially_destructible_v<T> || vault::concepts::has_custom_destroy<alloc_t, T>) {
            for (; first != last; ++first) {
                detail::allocator_destroy(alloc, std::to_address(first));
            }
        }
    }

    template <typename Alloc, std::ranges::input_range R>
    requires vault::concepts::allocator_destroyable<Alloc, std::ranges::range_value_t<R>>
    static constexpr auto operator()(Alloc&& alloc, R&& r) noexcept -> void {
        operator()(alloc, std::ranges::begin(r), std::ranges::end(r));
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
    O current_out = out;
    std::size_t constructed = 0;

    constexpr bool is_nothrow =
        noexcept(detail::allocator_construct(alloc, std::to_address(current_out), *first)) &&
        noexcept(*first) &&
        noexcept(++first) &&
        noexcept(first != last);

    if constexpr (is_nothrow) {
        for (; first != last; ++first, (void)++current_out, ++constructed) {
            detail::allocator_construct(alloc, std::to_address(current_out), *first);
        }
        return {current_out, constructed};
    } else {
        try {
            for (; first != last; ++first, (void)++current_out, ++constructed) {
                detail::allocator_construct(alloc, std::to_address(current_out), *first);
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
    template <std::input_iterator I, std::sentinel_for<I> S, typename O, typename Alloc = std::allocator<std::iter_value_t<O>>>
    requires vault::concepts::allocator_constructible<Alloc, std::iter_value_t<O>, std::iter_reference_t<I>> &&
             vault::concepts::allocator_destroyable<Alloc, std::iter_value_t<O>>
    static constexpr auto operator()(I first, S last, O out, Alloc&& alloc = Alloc{}) -> std::ranges::out_value_result<O, std::size_t> {
        using T = std::iter_value_t<O>;
        using alloc_t = std::remove_cvref_t<Alloc>;

        if !consteval {
            if constexpr (std::contiguous_iterator<O>) {
                auto const address = reinterpret_cast<std::uintptr_t>(std::to_address(out));
                assert(address % alignof(T) == 0 && "vault::algorithms::uninitialized_copy: Destination memory is misaligned!");
            }

            if constexpr (detail::trivially_copyable_range<I, S, O, alloc_t>) {
                auto const count = static_cast<std::size_t>(last - first);
                if (count > 0) {
                    std::memcpy(std::to_address(out), std::to_address(first), count * sizeof(T));
                }
                return {out + count, count};
            } else if constexpr (detail::trivially_movable_range<I, S, O, alloc_t>) {
                auto const count = static_cast<std::size_t>(last.base() - first.base());
                if (count > 0) {
                    std::memcpy(std::to_address(out), std::to_address(first.base()), count * sizeof(T));
                }
                return {out + count, count};
            }
        }

        return detail::copy_loop(std::move(first), std::move(last), std::move(out), alloc);
    }

    template <std::ranges::input_range R, typename O, typename Alloc = std::allocator<std::iter_value_t<O>>>
    requires vault::concepts::allocator_constructible<Alloc, std::iter_value_t<O>, std::ranges::range_reference_t<R>> &&
             vault::concepts::allocator_destroyable<Alloc, std::iter_value_t<O>>
    static constexpr auto operator()(R&& r, O out, Alloc&& alloc = Alloc{}) -> std::ranges::out_value_result<O, std::size_t> {
        return operator()(std::ranges::begin(r), std::ranges::end(r), std::move(out), alloc);
    }
};

inline constexpr uninitialized_copy_fn uninitialized_copy{};

} // namespace vault::algorithms
