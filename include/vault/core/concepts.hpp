#pragma once

#include <concepts>
#include <iterator>
#include <type_traits>
#include <utility>

namespace vault::concepts {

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

template <typename Alloc, typename T, typename... Args>
concept has_custom_construct = requires(Alloc& a, T* p, Args&&... args) {
    a.construct(p, std::forward<Args>(args)...);
};

template <typename Alloc, typename T>
concept has_custom_destroy = requires(Alloc& a, T* p) {
    a.destroy(p);
};

template <typename Alloc, typename T, typename... Args>
concept allocator_constructible =
    has_custom_construct<std::remove_reference_t<Alloc>, T, Args...> ||
    (!has_custom_construct<std::remove_cvref_t<Alloc>, T, Args...> && std::is_constructible_v<T, Args...>);

template <typename Alloc, typename T>
concept allocator_destroyable =
    has_custom_destroy<std::remove_reference_t<Alloc>, T> ||
    (!has_custom_destroy<std::remove_cvref_t<Alloc>, T> && std::is_destructible_v<T>);

template <typename It>
struct is_move_iterator : std::false_type {};

template <typename Base>
struct is_move_iterator<std::move_iterator<Base>> : std::true_type {};

template <typename It>
inline constexpr bool is_move_iterator_v = is_move_iterator<std::remove_cvref_t<It>>::value;

template <typename T>
concept tagged_pointer_eligible =
    std::is_pointer_v<T> &&
    std::is_object_v<std::remove_pointer_t<T>> &&
    requires { sizeof(std::remove_pointer_t<T>); } &&
    (alignof(std::remove_pointer_t<T>) >= 2);

} // namespace vault::concepts
