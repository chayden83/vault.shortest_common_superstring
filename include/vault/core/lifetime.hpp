#pragma once

#include <memory>
#include <type_traits>
#include <utility>

#include <vault/core/concepts.hpp>

namespace vault::algorithms {

namespace detail {

template <typename Alloc, typename T, typename... Args>
consteval auto is_nothrow_allocator_constructible() noexcept -> bool {
    using alloc_t     = std::remove_cvref_t<Alloc>;
    using raw_alloc_t = std::remove_reference_t<Alloc>;

    if constexpr (!std::is_same_v<typename std::allocator_traits<alloc_t>::value_type, T>) {
        using rebound_t = typename std::allocator_traits<alloc_t>::template rebind_alloc<T>;
        return noexcept(rebound_t{std::declval<Alloc&>()}) &&
               noexcept(std::allocator_traits<rebound_t>::construct(
                   std::declval<rebound_t&>(), std::declval<T*>(), std::declval<Args>()...
               ));
    } else if constexpr (!std::is_const_v<raw_alloc_t>) {
        return noexcept(std::allocator_traits<alloc_t>::construct(
            std::declval<alloc_t&>(), std::declval<T*>(), std::declval<Args>()...
        ));
    } else if constexpr (vault::concepts::has_custom_construct<raw_alloc_t, T, Args...>) {
        return noexcept(std::declval<raw_alloc_t&>().construct(std::declval<T*>(), std::declval<Args>()...));
    } else {
        return noexcept(std::construct_at(std::declval<T*>(), std::declval<Args>()...));
    }
}

template <typename Alloc, typename T, typename... Args>
inline constexpr bool is_nothrow_allocator_constructible_v =
    is_nothrow_allocator_constructible<Alloc, T, Args...>();

} // namespace detail

/**
 * @brief Allocator-aware counterpart to std::construct_at.
 * @details Defaults Alloc to std::allocator<void> and rebinds when the allocator's
 *          value_type differs from T, enabling calls like construct_at({}, p, args...).
 */
struct construct_at_fn {
    template <typename Alloc = std::allocator<void>, typename T, typename... Args>
    requires vault::concepts::allocator_constructible<Alloc, T, Args...>
    static constexpr auto operator()(Alloc&& alloc, T* p, Args&&... args)
        noexcept(detail::is_nothrow_allocator_constructible_v<Alloc, T, Args...>) -> T* {
        using alloc_t     = std::remove_cvref_t<Alloc>;
        using raw_alloc_t = std::remove_reference_t<Alloc>;

        if constexpr (!std::is_same_v<typename std::allocator_traits<alloc_t>::value_type, T>) {
            using rebound_t = typename std::allocator_traits<alloc_t>::template rebind_alloc<T>;
            auto rebound    = rebound_t{alloc};
            std::allocator_traits<rebound_t>::construct(rebound, p, std::forward<Args>(args)...);
        } else if constexpr (!std::is_const_v<raw_alloc_t>) {
            std::allocator_traits<alloc_t>::construct(alloc, p, std::forward<Args>(args)...);
        } else if constexpr (vault::concepts::has_custom_construct<raw_alloc_t, T, Args...>) {
            alloc.construct(p, std::forward<Args>(args)...);
        } else {
            std::construct_at(p, std::forward<Args>(args)...);
        }
        return p;
    }
};

inline constexpr construct_at_fn construct_at{};

/**
 * @brief Allocator-aware counterpart to std::destroy_at.
 * @details Accepts an optional trailing allocator (defaulted to std::allocator<T>)
 *          and rebinds when the allocator's value_type differs from T.
 */
struct destroy_at_fn {
    template <typename T, typename Alloc = std::allocator<T>>
    requires vault::concepts::allocator_destroyable<Alloc, T>
    static constexpr auto operator()(T* p, Alloc&& alloc = Alloc{}) noexcept -> void {
        using alloc_t     = std::remove_cvref_t<Alloc>;
        using raw_alloc_t = std::remove_reference_t<Alloc>;

        if constexpr (!std::is_same_v<typename std::allocator_traits<alloc_t>::value_type, T>) {
            using rebound_t = typename std::allocator_traits<alloc_t>::template rebind_alloc<T>;
            auto rebound    = rebound_t{alloc};
            std::allocator_traits<rebound_t>::destroy(rebound, p);
        } else if constexpr (!std::is_const_v<raw_alloc_t>) {
            std::allocator_traits<alloc_t>::destroy(alloc, p);
        } else if constexpr (vault::concepts::has_custom_destroy<raw_alloc_t, T>) {
            alloc.destroy(p);
        } else {
            std::destroy_at(p);
        }
    }
};

inline constexpr destroy_at_fn destroy_at{};

} // namespace vault::algorithms
