#pragma once

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <memory>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>

#include <boost/unordered/unordered_flat_map.hpp>

#include <vault/core/attributes.hpp>
#include <vault/core/concepts.hpp>

#include <vault/fam_vector/fam-vector.hpp>

namespace vault {

  namespace detail {

    /**
     * @brief Checks whether `T` can be stored inline in an 8-byte bucket slot using LSB pointer tagging.
     *
     * Each condition is required to make the tag-bit scheme well-formed and unambiguous:
     *
     * - `std::is_pointer_v<T>`: LSB tagging steals bit 0 of a raw pointer stored directly in the
     *   8-byte bucket slot (`0` = inline `Mapped`, `1` = `fam_block*`).
     * - `std::is_object_v<std::remove_pointer_t<T>>`: excludes `void*` and function pointers, for
     *   which `alignof` is ill-formed in standard C++ (and function pointers carry no object
     *   alignment guarantee).
     * - `requires { sizeof(std::remove_pointer_t<T>); }`: excludes pointers to incomplete object
     *   types so `alignof` is only evaluated on complete types, allowing incomplete pointers to
     *   cleanly evaluate to `false` instead of causing a hard compile error.
     * - `alignof(std::remove_pointer_t<T>) >= 2`: guarantees every validly aligned `T*` address is
     *   even (bit 0 is always `0`), preventing inline values from colliding with the `LSB == 1`
     *   `fam_block*` discriminator tag (1-byte-aligned pointees such as `char*` can have odd
     *   addresses).
     */
    template <typename T>
    concept tagged_pointer_eligible = std::is_pointer_v<T> && std::is_object_v<std::remove_pointer_t<T>> && requires {
      sizeof(std::remove_pointer_t<T>);
    } && (alignof(std::remove_pointer_t<T>) >= 2);

  } // namespace detail

  /**
   * @brief Cache-dense, allocator-aware open-addressing flat multimap backed by
   *        `boost::unordered_flat_map` and `fam_vector`.
   *
   * ## Memory Layout & Inline Storage
   *
   * - Each unique key occupies a single `{Key, 8-byte payload}` slot in
   *   `boost::unordered_flat_map` (16 bytes for 8-byte keys vs. 32 bytes for
   *   `boost::unordered_flat_map<Key, std::vector<Mapped>>`).
   * - Solitary values are stored inline with zero per-key heap allocation when `Mapped` either:
   *   - satisfies `vault::detail::tagged_pointer_eligible` (pointer to a complete object type with
   *     `alignof(T) >= 2`; LSB `0` = inline pointer, `1` = `fam_block*`), or
   *   - is a trivially-copyable, default-constructible non-pointer type with `sizeof(Mapped) <= 4`
   *     and `alignof(Mapped) <= 4` on 64-bit little- or big-endian platforms.
   * - Multi-element buckets and non-inline-eligible `Mapped` types store a contiguous `fam_block`
   *   handle.
   *
   * ## When to Use `unordered_flat_multimap`
   *
   * - **Singleton-heavy or Zipfian workloads with inline-eligible `Mapped` types** (aligned
   *   pointers, `int32_t`, `float`, small enums/structs): eliminates per-key heap allocations and
   *   halves hash-table footprint, delivering up to ~2.4x-2.7x faster builds at large scale
   *   (256K keys).
   * - **Lookup-heavy workloads (hits and misses)**: 2x denser hash slots accelerate miss-heavy
   *   lookups (~1.05x-1.3x) and hit-value lookups (~1.2x-1.4x at scale, avoiding pointer chasing
   *   for inline singletons).
   * - **Large non-inline tables exceeding L2/L3 cache** (e.g., `int64_t` values at 64K-128K
   *   unique keys): 16-byte vs. 32-byte slots still outperform
   *   `boost::unordered_flat_map<Key, std::vector<Mapped>>` (~8%-10%) despite allocating a block
   *   per key.
   * - **Frequent single-element erasures from large buckets**: `erase(iterator)` uses O(1)
   *   swap-and-pop (~2.2x faster than `std::vector::erase`).
   *
   * ## When Not to Use `unordered_flat_multimap` (Prefer `unordered_flat_map<Key, std::vector<Mapped>>`)
   *
   * - **Full-table scans over high-multiplicity buckets**: flat `proxy_iterator` traversal executes
   *   per-element tag checks and branches that prevent SIMD auto-vectorization (~5.5x slower than
   *   a nested bucket/vector scan). For hot per-key loops, use `mapped_values(key)` to obtain a
   *   contiguous `std::span`.
   * - **1 <-> 2 multiplicity churn**: eager 2 -> 1 inline demotion frees the `fam_block` on erase
   *   and reallocates on re-insertion (~5.4x slower than a `std::vector` that retains capacity
   *   across `pop_back`/`push_back`).
   * - **Order-preserving single-element erasure or reference stability across 2 -> 1 demotion**:
   *   `erase(iterator)` reorders via swap-and-pop, and demotion invalidates references to the
   *   surviving element.
   *
   * @note `proxy_iterator` models C++20 `std::forward_iterator` while exposing C++17
   *       `std::input_iterator_tag` due to proxy reference semantics. Prefer `mapped_values(key)`
   *       and `std::ranges` algorithms for hot paths.
   * @note `erase(iterator)` runs in O(1) without rehashing; `erase(const_iterator)` must invoke
   *       `Hash`/`KeyEqual` on multi-element blocks to obtain a mutable slot, so prefer
   *       `erase(iterator)` when available. Both use swap-and-pop (invalidating iterators and
   *       references to the bucket's last element) and eagerly demote 2 -> 1 inline-eligible blocks
   *       (invalidating references to the surviving element). Range `erase(first, last)` preserves
   *       intra-bucket order within partial buckets.
   *
   * @tparam Key The key type.
   * @tparam Mapped The mapped value type.
   * @tparam Hash The hash function object type.
   * @tparam KeyEqual The key equality predicate type.
   * @tparam Allocator The allocator type.
   */
  template <
    typename Key,
    typename Mapped,
    typename Hash      = boost::hash<Key>,
    typename KeyEqual  = std::equal_to<Key>,
    typename Allocator = std::allocator<std::pair<Key const, Mapped>>>
  class VAULT_GSL_OWNER unordered_flat_multimap {
  private:
    static constexpr bool is_lsb_eligible = vault::detail::tagged_pointer_eligible<Mapped>;
    static constexpr bool is_inline_value_eligible =
      (sizeof(std::uintptr_t) == 8) &&
      (std::endian::native == std::endian::little || std::endian::native == std::endian::big) && !is_lsb_eligible &&
      std::is_trivially_copyable_v<Mapped> && std::is_default_constructible_v<Mapped> && (sizeof(Mapped) <= 4) &&
      (alignof(Mapped) <= 4);
    static constexpr bool has_inline_storage = is_lsb_eligible || is_inline_value_eligible;

    template <typename T, bool LittleEndian = (std::endian::native == std::endian::little)>
    struct small_inline_storage {
      std::uint32_t tag;
      T             value;
    };

    template <typename T>
    struct small_inline_storage<T, false> {
      T             value;
      std::uint32_t tag;
    };

    template <typename T>
    union small_value_payload {
      std::uintptr_t          bits;
      small_inline_storage<T> inl;
    };

    using payload_type = std::conditional_t<
      is_lsb_eligible,
      Mapped,
      std::conditional_t<is_inline_value_eligible, small_value_payload<Mapped>, void*>>;

    static_assert(sizeof(payload_type) == sizeof(void*));
    static_assert(alignof(payload_type) == alignof(void*));

    using internal_allocator_type =
      typename std::allocator_traits<Allocator>::template rebind_alloc<std::pair<Key const, payload_type>>;
    using mapped_allocator_type = typename std::allocator_traits<Allocator>::template rebind_alloc<Mapped>;

    using fam_vec_type        = vault::containers::fam_vector<Mapped, mapped_allocator_type, std::size_t>;
    using fam_block_type      = vault::containers::fam_block<Mapped, std::size_t>;
    using underlying_map_type = boost::unordered_flat_map<Key, payload_type, Hash, KeyEqual, internal_allocator_type>;
    using alloc_traits        = std::allocator_traits<Allocator>;

    template <typename K>
    static constexpr bool is_lookup_key = requires(underlying_map_type const& m, K const& k) { m.find(k); };

    underlying_map_type map_{};
    std::size_t         size_{0};

    static constexpr auto tag_bit  = std::uintptr_t{1};
    static constexpr auto ptr_mask = ~tag_bit;

    [[nodiscard]] static constexpr auto is_block(payload_type const& payload) noexcept -> bool {
      if constexpr (is_lsb_eligible) {
        return (reinterpret_cast<std::uintptr_t>(payload) & tag_bit) != 0;
      } else if constexpr (is_inline_value_eligible) {
        std::uint32_t         tag_word = 0;
        constexpr std::size_t tag_offset =
          (std::endian::native == std::endian::little) ? 0 : (sizeof(payload_type) - sizeof(std::uint32_t));
        std::memcpy(&tag_word, reinterpret_cast<char const*>(&payload) + tag_offset, sizeof(std::uint32_t));
        return (tag_word & 1U) != 0U;
      } else {
        return true;
      }
    }

    [[nodiscard]] static constexpr auto get_block(payload_type const& payload) noexcept -> fam_block_type* {
      if constexpr (is_lsb_eligible) {
        return reinterpret_cast<fam_block_type*>(reinterpret_cast<std::uintptr_t>(payload) & ptr_mask);
      } else if constexpr (is_inline_value_eligible) {
        return reinterpret_cast<fam_block_type*>(payload.bits & ptr_mask);
      } else {
        return static_cast<fam_block_type*>(payload);
      }
    }

    [[nodiscard]] static constexpr auto get_single(payload_type& payload) noexcept
      -> std::conditional_t<is_lsb_eligible, Mapped, Mapped&> {
      if constexpr (is_lsb_eligible) {
        return payload;
      } else if constexpr (is_inline_value_eligible) {
        return payload.inl.value;
      } else {
        std::unreachable();
      }
    }

    [[nodiscard]] static constexpr auto get_single(payload_type const& payload) noexcept
      -> std::conditional_t<is_lsb_eligible, Mapped, Mapped const&> {
      if constexpr (is_lsb_eligible) {
        return payload;
      } else if constexpr (is_inline_value_eligible) {
        return payload.inl.value;
      } else {
        std::unreachable();
      }
    }

    static constexpr auto assert_aligned_pointer([[maybe_unused]] Mapped const ptr) noexcept -> void {
      if constexpr (is_lsb_eligible) {
        assert(
          (reinterpret_cast<std::uintptr_t>(ptr) & tag_bit) == 0 &&
          "vault::unordered_flat_multimap: LSB-eligible pointer must have alignment >= 2"
        );
      }
    }

    [[nodiscard]] static constexpr auto make_inline_payload(Mapped const& value) noexcept -> payload_type {
      if constexpr (is_lsb_eligible) {
        assert_aligned_pointer(value);
        return value;
      } else if constexpr (is_inline_value_eligible) {
        payload_type p{};
        p.inl.tag   = 0;
        p.inl.value = value;
        return p;
      } else {
        std::unreachable();
      }
    }

  public:
    using key_type        = Key;
    using mapped_type     = Mapped;
    using value_type      = std::pair<Key const, Mapped>;
    using size_type       = std::size_t;
    using difference_type = std::ptrdiff_t;
    using hasher          = Hash;
    using key_equal       = KeyEqual;
    using allocator_type  = Allocator;

    using reference =
      std::conditional_t<is_lsb_eligible, std::pair<Key const&, Mapped>, std::pair<Key const&, Mapped&>>;
    using const_reference =
      std::conditional_t<is_lsb_eligible, std::pair<Key const&, Mapped>, std::pair<Key const&, Mapped const&>>;
    using pointer       = void;
    using const_pointer = void;

  private:
    template <bool IsConst>
    class proxy_iterator {
    private:
      friend class unordered_flat_multimap;
      template <bool>
      friend class proxy_iterator;
      using underlying_iter_t = std::
        conditional_t<IsConst, typename underlying_map_type::const_iterator, typename underlying_map_type::iterator>;
      using iter_reference = std::conditional_t<IsConst, const_reference, reference>;

      underlying_iter_t map_it_{};
      size_type         vec_idx_{0};

      constexpr explicit proxy_iterator(underlying_iter_t map_it, size_type vec_idx) noexcept
        : map_it_{map_it}
        , vec_idx_{vec_idx} {}

      struct arrow_proxy {
        iter_reference val_;

        [[nodiscard]] constexpr auto operator->() const noexcept VAULT_LIFETIMEBOUND->iter_reference const* {
          return &val_;
        }
      };

    public:
      using iterator_category = std::input_iterator_tag;
      using iterator_concept  = std::forward_iterator_tag;
      using value_type        = std::pair<Key const, Mapped>;
      using difference_type   = std::ptrdiff_t;
      using pointer           = arrow_proxy;
      using reference         = iter_reference;

      [[nodiscard]] constexpr proxy_iterator() noexcept = default;

      template <bool OtherConst>
        requires(IsConst && !OtherConst)
      [[nodiscard]] constexpr proxy_iterator(proxy_iterator<OtherConst> const& other) noexcept
        : map_it_{other.map_it_}
        , vec_idx_{other.vec_idx_} {}

      [[nodiscard]] constexpr auto operator*() const noexcept -> reference {
        auto& payload = map_it_->second;
        if constexpr (has_inline_storage) {
          if (is_block(payload)) {
            return reference{map_it_->first, get_block(payload)->elements()[vec_idx_]};
          } else {
            return reference{map_it_->first, get_single(payload)};
          }
        } else {
          return reference{map_it_->first, get_block(payload)->elements()[vec_idx_]};
        }
      }

      [[nodiscard]] constexpr auto operator->() const noexcept -> pointer {
        return arrow_proxy{operator*()};
      }

      constexpr auto operator++() noexcept -> proxy_iterator& {
        auto const& payload = map_it_->second;
        if constexpr (has_inline_storage) {
          if (!is_block(payload)) {
            ++map_it_;
            vec_idx_ = 0;
            return *this;
          }
        }

        ++vec_idx_;
        if (vec_idx_ < get_block(payload)->size) {
          return *this;
        }

        ++map_it_;
        vec_idx_ = 0;
        return *this;
      }

      constexpr auto operator++(int) noexcept -> proxy_iterator {
        auto tmp = proxy_iterator{*this};
        ++(*this);
        return tmp;
      }

      template <bool OtherConst>
      [[nodiscard]] constexpr auto operator==(proxy_iterator<OtherConst> const& other) const noexcept -> bool {
        return map_it_ == other.map_it_ && vec_idx_ == other.vec_idx_;
      }
    };

  public:
    using iterator       = proxy_iterator<false>;
    using const_iterator = proxy_iterator<true>;

    // ------------------------------------------------------------------------
    // Constructors, Destructor, and Assignment
    // ------------------------------------------------------------------------

    [[nodiscard]] unordered_flat_multimap() noexcept(noexcept(underlying_map_type())) = default;

    [[nodiscard]] explicit unordered_flat_multimap(allocator_type const& alloc) noexcept(
      noexcept(underlying_map_type(internal_allocator_type(alloc)))
    )
      : map_{internal_allocator_type(alloc)} {}

    [[nodiscard]] explicit unordered_flat_multimap(
      size_type        bucket_count,
      Hash const&      hash  = Hash(),
      KeyEqual const&  equal = KeyEqual(),
      Allocator const& alloc = Allocator()
    )
      : map_{bucket_count, hash, equal, internal_allocator_type(alloc)} {}

    [[nodiscard]] unordered_flat_multimap(size_type bucket_count, Allocator const& alloc)
      : map_{bucket_count, Hash(), KeyEqual(), internal_allocator_type(alloc)} {}

    [[nodiscard]] unordered_flat_multimap(size_type bucket_count, Hash const& hash, Allocator const& alloc)
      : map_{bucket_count, hash, KeyEqual(), internal_allocator_type(alloc)} {}

    [[nodiscard]] explicit unordered_flat_multimap(
      Hash const&      hash,
      KeyEqual const&  equal = KeyEqual(),
      Allocator const& alloc = Allocator()
    )
      : map_{0, hash, equal, internal_allocator_type(alloc)} {}

    template <vault::concepts::input_iterator_like InputIt>
    [[nodiscard]] unordered_flat_multimap(
      InputIt          first,
      InputIt          last,
      size_type        bucket_count = 0,
      Hash const&      hash         = Hash(),
      KeyEqual const&  equal        = KeyEqual(),
      Allocator const& alloc        = Allocator()
    )
      : map_{bucket_count, hash, equal, internal_allocator_type(alloc)} {
      try {
        insert(std::move(first), std::move(last));
      } catch (...) {
        clear();
        throw;
      }
    }

    [[nodiscard]] unordered_flat_multimap(
      std::initializer_list<value_type> init,
      size_type                         bucket_count = 0,
      Hash const&                       hash         = Hash(),
      KeyEqual const&                   equal        = KeyEqual(),
      Allocator const&                  alloc        = Allocator()
    )
      : unordered_flat_multimap(init.begin(), init.end(), bucket_count, hash, equal, alloc) {}

    template <std::ranges::input_range R>
      requires vault::concepts::allocator_constructible<Allocator, value_type, std::ranges::range_reference_t<R>>
    [[nodiscard]] unordered_flat_multimap(
      std::from_range_t,
      R&&              rg,
      size_type        bucket_count = 0,
      Hash const&      hash         = Hash(),
      KeyEqual const&  equal        = KeyEqual(),
      Allocator const& alloc        = Allocator()
    )
      : map_{bucket_count, hash, equal, internal_allocator_type(alloc)} {
      try {
        insert_range(std::forward<R>(rg));
      } catch (...) {
        clear();
        throw;
      }
    }

    ~unordered_flat_multimap() {
      clear();
    }

    [[nodiscard]] unordered_flat_multimap(unordered_flat_multimap const& other)
      : map_{
          0,
          other.hash_function(),
          other.key_eq(),
          internal_allocator_type(alloc_traits::select_on_container_copy_construction(other.get_allocator()))
        } {
      transfer_elements_from<false>(other);
    }

    [[nodiscard]] unordered_flat_multimap(unordered_flat_multimap const& other, allocator_type const& alloc)
      : map_{0, other.hash_function(), other.key_eq(), internal_allocator_type(alloc)} {
      transfer_elements_from<false>(other);
    }

    [[nodiscard]] unordered_flat_multimap(unordered_flat_multimap&& other) noexcept
      : map_{std::move(other.map_)}
      , size_{std::exchange(other.size_, 0)} {}

    [[nodiscard]] unordered_flat_multimap(unordered_flat_multimap&& other, allocator_type const& alloc)
      : map_{0, other.hash_function(), other.key_eq(), internal_allocator_type(alloc)} {
      if (map_.get_allocator() == other.map_.get_allocator()) {
        map_  = std::move(other.map_);
        size_ = std::exchange(other.size_, 0);
      } else {
        transfer_elements_from<true>(other);
      }
    }

    auto operator=(unordered_flat_multimap const& other) -> unordered_flat_multimap& {
      if (this == &other) {
        return *this;
      }
      auto const new_alloc =
        alloc_traits::propagate_on_container_copy_assignment::value ? other.get_allocator() : get_allocator();
      auto temp = unordered_flat_multimap{other, new_alloc};
      if constexpr (alloc_traits::propagate_on_container_copy_assignment::value) {
        if (map_.get_allocator() != temp.map_.get_allocator()) {
          auto old_map = std::move(map_);
          try {
            map_ = temp.map_;
          } catch (...) {
            map_ = std::move(old_map);
            throw;
          }
          auto const old_alloc = mapped_allocator_type(old_map.get_allocator());
          for (auto const& [key, payload] : old_map) {
            destroy_payload(payload, old_alloc);
          }
          temp.map_.clear();
          size_ = std::exchange(temp.size_, 0);
          return *this;
        }
      }
      clear();
      map_ = std::move(temp.map_);
      temp.map_.clear();
      size_ = std::exchange(temp.size_, 0);
      return *this;
    }

    auto operator=(unordered_flat_multimap&& other) noexcept(
      alloc_traits::propagate_on_container_move_assignment::value || alloc_traits::is_always_equal::value
    ) -> unordered_flat_multimap& {
      if (this == &other) {
        return *this;
      }
      if (
        alloc_traits::propagate_on_container_move_assignment::value ||
        map_.get_allocator() == other.map_.get_allocator()
      ) {
        clear();
        map_ = std::move(other.map_);
        other.map_.clear();
        size_ = std::exchange(other.size_, 0);
      } else {
        auto temp = unordered_flat_multimap{std::move(other), get_allocator()};
        clear();
        map_ = std::move(temp.map_);
        temp.map_.clear();
        size_ = std::exchange(temp.size_, 0);
      }
      return *this;
    }

    auto operator=(std::initializer_list<value_type> ilist) -> unordered_flat_multimap& {
      clear();
      insert(ilist);
      return *this;
    }

    // ------------------------------------------------------------------------
    // Observers
    // ------------------------------------------------------------------------

    [[nodiscard]] auto get_allocator() const noexcept -> allocator_type {
      return allocator_type(map_.get_allocator());
    }

    [[nodiscard]] auto hash_function() const -> hasher {
      return map_.hash_function();
    }

    [[nodiscard]] auto key_eq() const -> key_equal {
      return map_.key_eq();
    }

    // ------------------------------------------------------------------------
    // Iterators
    // ------------------------------------------------------------------------

    [[nodiscard]] auto begin() noexcept VAULT_LIFETIMEBOUND -> iterator {
      return make_iterator(map_.begin(), 0);
    }

    [[nodiscard]] auto begin() const noexcept VAULT_LIFETIMEBOUND -> const_iterator {
      return make_const_iterator(map_.begin(), 0);
    }

    [[nodiscard]] auto end() noexcept VAULT_LIFETIMEBOUND -> iterator {
      return make_iterator(map_.end(), 0);
    }

    [[nodiscard]] auto end() const noexcept VAULT_LIFETIMEBOUND -> const_iterator {
      return make_const_iterator(map_.end(), 0);
    }

    [[nodiscard]] auto cbegin() const noexcept VAULT_LIFETIMEBOUND -> const_iterator {
      return make_const_iterator(map_.begin(), 0);
    }

    [[nodiscard]] auto cend() const noexcept VAULT_LIFETIMEBOUND -> const_iterator {
      return make_const_iterator(map_.end(), 0);
    }

    // ------------------------------------------------------------------------
    // Capacity and Hash Policy
    // ------------------------------------------------------------------------

    [[nodiscard]] constexpr auto size() const noexcept -> size_type {
      return size_;
    }

    [[nodiscard]] constexpr auto empty() const noexcept -> bool {
      return size_ == 0;
    }

    [[nodiscard]] constexpr auto max_size() const noexcept -> size_type {
      return map_.max_size();
    }

    [[nodiscard]] auto bucket_count() const noexcept -> size_type {
      return map_.bucket_count();
    }

    /**
     * @brief Returns the average number of elements per bucket.
     */
    [[nodiscard]] auto load_factor() const noexcept -> float {
      return map_.load_factor();
    }

    /**
     * @brief Returns the maximum load factor of the container.
     */
    [[nodiscard]] auto max_load_factor() const noexcept -> float {
      return map_.max_load_factor();
    }

    /**
     * @brief Sets the maximum load factor of the container.
     */
    auto max_load_factor(float ml) -> void {
      map_.max_load_factor(ml);
    }

    /**
     * @brief Sets the number of buckets to the specified count and rehashes.
     * @complexity Average case linear in size, worst case quadratic.
     */
    auto rehash(size_type count) -> void {
      map_.rehash(count);
    }

    /**
     * @brief Sets space for at least the specified number of elements.
     * @complexity Average case linear in size.
     */
    auto reserve(size_type count) -> void {
      map_.reserve(count);
    }

    // ------------------------------------------------------------------------
    // Modifiers
    // ------------------------------------------------------------------------

    auto clear() noexcept -> void {
      for (auto const& [key, payload] : map_) {
        destroy_payload(payload);
      }
      map_.clear();
      size_ = 0;
    }

    auto insert(value_type const& value) VAULT_LIFETIMEBOUND -> iterator {
      return insert_impl(value.first, value.second);
    }

    auto insert(value_type&& value) VAULT_LIFETIMEBOUND -> iterator {
      return insert_impl(std::move(value.first), std::move(value.second));
    }

    template <typename P>
      requires(!std::same_as<std::remove_cvref_t<P>, value_type>) &&
              vault::concepts::allocator_constructible<Allocator, value_type, P&&> &&
              requires(P&& p) {
                std::forward<P>(p).first;
                std::forward<P>(p).second;
              }
              auto insert(P&& value) VAULT_LIFETIMEBOUND -> iterator {
      return insert_impl(std::forward<P>(value).first, std::forward<P>(value).second);
    }

    template <vault::concepts::input_iterator_like InputIt>
    auto insert(InputIt first, InputIt last) -> void {
      for (; first != last; ++first) {
        if constexpr (requires { insert(*first); }) {
          insert(*first);
        } else {
          emplace(*first);
        }
      }
    }

    auto insert(std::initializer_list<value_type> ilist) -> void {
      insert(ilist.begin(), ilist.end());
    }

    template <std::ranges::input_range R>
      requires vault::concepts::allocator_constructible<Allocator, value_type, std::ranges::range_reference_t<R>>
    auto insert_range(R&& rg) -> void {
      for (auto&& elem : rg) {
        if constexpr (requires { insert(std::forward<decltype(elem)>(elem)); }) {
          insert(std::forward<decltype(elem)>(elem));
        } else {
          emplace(std::forward<decltype(elem)>(elem));
        }
      }
    }

    template <typename K, typename V>
      requires vault::concepts::allocator_constructible<internal_allocator_type, Key, K&&> &&
               vault::concepts::allocator_constructible<mapped_allocator_type, Mapped, V&&>
               auto emplace(K&& key, V&& mapped) VAULT_LIFETIMEBOUND -> iterator {
      return insert_impl(std::forward<K>(key), std::forward<V>(mapped));
    }

    template <typename... Args>
    auto emplace(Args&&... args) VAULT_LIFETIMEBOUND -> iterator {
      auto val = std::pair<Key, Mapped>(std::forward<Args>(args)...);
      return insert_impl(std::move(val.first), std::move(val.second));
    }

    template <typename... Args>
    auto emplace_hint(const_iterator /*hint*/, Args&&... args) VAULT_LIFETIMEBOUND -> iterator {
      return emplace(std::forward<Args>(args)...);
    }

    /**
     * @brief Erases the element at `pos` in O(1) time without invoking `Hash` or `KeyEqual`.
     * @note Uses swap-and-pop inside multi-element buckets, reordering the bucket and invalidating
     *       iterators/references to the bucket's last element. For LSB-eligible types, erasing from
     *       a 2-element block demotes the surviving element to inline storage, invalidating
     *       references to that element.
     */
    auto erase(iterator pos) VAULT_LIFETIMEBOUND -> iterator {
      if (pos == end()) [[unlikely]] {
        return end();
      }
      return erase_at(pos.map_it_, pos.vec_idx_);
    }

    /**
     * @brief Erases the element at `pos`.
     * @note On multi-element blocks, this overload invokes `Hash`/`KeyEqual` to obtain a mutable
     *       bucket iterator. Prefer `erase(iterator)` when a mutable iterator is available.
     *       Shares the swap-and-pop reordering and 2->1 inline demotion invalidation rules of
     *       `erase(iterator)`.
     */
    auto erase(const_iterator pos) VAULT_LIFETIMEBOUND -> iterator {
      if (pos == cend()) [[unlikely]] {
        return end();
      }

      auto const payload = pos.map_it_->second;
      if constexpr (has_inline_storage) {
        if (!is_block(payload)) {
          return make_iterator(erase_bucket(pos.map_it_), 0);
        }
      }
      if (get_block(payload)->size == 1) {
        return make_iterator(erase_bucket(pos.map_it_), 0);
      }

      return erase_at(map_.find(pos.map_it_->first), pos.vec_idx_);
    }

    /**
     * @brief Erases all elements in `[first, last)`.
     * @note Preserves intra-bucket element order within partial buckets, and demotes 2->1
     *       LSB-eligible blocks back to inline storage (invalidating references to the surviving
     *       element).
     */
    auto erase(const_iterator first, const_iterator last) VAULT_LIFETIMEBOUND -> iterator {
      if (first == last) [[unlikely]] {
        return first == cend() ? end() : make_iterator(map_.find(first.map_it_->first), first.vec_idx_);
      }

      if (first.map_it_ == last.map_it_) {
        return erase_subrange(map_.find(first.map_it_->first), first.vec_idx_, last.vec_idx_);
      }

      typename underlying_map_type::iterator cur_map_it;
      if (first.vec_idx_ > 0) {
        auto mut_it = map_.find(first.map_it_->first);
        cur_map_it  = erase_subrange(mut_it, first.vec_idx_, get_block(mut_it->second)->size).map_it_;
      } else {
        cur_map_it = erase_bucket(first.map_it_);
      }

      while (cur_map_it != last.map_it_) {
        cur_map_it = erase_bucket(cur_map_it);
      }

      if (last.vec_idx_ > 0) {
        return erase_subrange(cur_map_it, 0, last.vec_idx_);
      }

      return make_iterator(cur_map_it, 0);
    }

    template <typename K>
      requires is_lookup_key<K>
    auto erase(K const& key) -> size_type {
      auto it = map_.find(key);
      if (it == map_.end()) {
        return 0;
      }
      auto const old_size = size_;
      (void)erase_bucket(it);
      return old_size - size_;
    }

    auto swap(unordered_flat_multimap& other) noexcept(noexcept(map_.swap(other.map_))) -> void {
      map_.swap(other.map_);
      std::swap(size_, other.size_);
    }

    // ------------------------------------------------------------------------
    // Lookup
    // ------------------------------------------------------------------------

    template <typename K>
      requires is_lookup_key<K>
    [[nodiscard]] auto count(K const& key) const -> size_type {
      auto it = map_.find(key);
      if (it == map_.end()) {
        return 0;
      }

      auto const span_size = get_contiguous_range(it->second).size();
      assert(span_size <= std::numeric_limits<size_type>::max() && "Size type overflow");

      return static_cast<size_type>(span_size);
    }

    template <typename K>
      requires is_lookup_key<K>
    [[nodiscard]] auto find(K const& key) VAULT_LIFETIMEBOUND -> iterator {
      auto it = map_.find(key);
      return it == map_.end() ? end() : make_iterator(it, 0);
    }

    template <typename K>
      requires is_lookup_key<K>
    [[nodiscard]] auto find(K const& key) const VAULT_LIFETIMEBOUND -> const_iterator {
      auto it = map_.find(key);
      return it == map_.end() ? cend() : make_const_iterator(it, 0);
    }

    template <typename K>
      requires is_lookup_key<K>
    [[nodiscard]] auto contains(K const& key) const -> bool {
      return map_.contains(key);
    }

    template <typename K>
      requires is_lookup_key<K>
    [[nodiscard]] auto equal_range(K const& key) VAULT_LIFETIMEBOUND -> std::pair<iterator, iterator> {
      auto it = map_.find(key);
      if (it == map_.end()) {
        return {end(), end()};
      }
      auto next_it = it;
      ++next_it;
      return {make_iterator(it, 0), make_iterator(next_it, 0)};
    }

    template <typename K>
      requires is_lookup_key<K>
    [[nodiscard]] auto equal_range(K const& key) const VAULT_LIFETIMEBOUND
      -> std::pair<const_iterator, const_iterator> {
      auto it = map_.find(key);
      if (it == map_.end()) {
        return {cend(), cend()};
      }
      auto next_it = it;
      ++next_it;
      return {make_const_iterator(it, 0), make_const_iterator(next_it, 0)};
    }

    // ------------------------------------------------------------------------
    // Contiguous Accessors (Non-Standard Extensions)
    // ------------------------------------------------------------------------

    /**
     * @brief Returns a contiguous span of mapped values for a given key.
     * @pre When `is_lsb_eligible` is true, any value written through the returned span must
     *      remain aligned with LSB == 0; writing a pointer with LSB == 1 violates the container's
     *      tagging invariant and causes undefined behavior.
     */
    template <typename K>
      requires is_lookup_key<K>
    [[nodiscard]] auto mapped_values(K const& key) & VAULT_LIFETIMEBOUND -> std::span<Mapped> {
      if (auto it = map_.find(key); it == map_.end()) {
        return {};
      } else {
        return get_contiguous_range(it->second);
      }
    }

    /**
     * @brief Returns a contiguous read-only span of mapped values for a given key.
     * @note Prefer this accessor (or `std::ranges` algorithms) for hot per-key loops.
     */
    template <typename K>
      requires is_lookup_key<K>
    [[nodiscard]] auto mapped_values(K const& key) const & VAULT_LIFETIMEBOUND -> std::span<Mapped const> {
      if (auto it = map_.find(key); it == map_.end()) {
        return {};
      } else {
        return get_contiguous_range(it->second);
      }
    }

    template <typename K>
    auto mapped_values(K const&) const&& -> void = delete;

    /**
     * @brief Returns a view of `(key, span of mapped values)` pairs for every unique key.
     * @pre When `is_lsb_eligible` is true, any value written through a returned span must
     *      remain aligned with LSB == 0; writing a pointer with LSB == 1 violates the container's
     *      tagging invariant and causes undefined behavior.
     */
    [[nodiscard]] auto buckets() & VAULT_LIFETIMEBOUND {
      return map_ | std::views::transform([](auto& entry) noexcept {
               return std::pair<Key const&, std::span<Mapped>>{
                 entry.first, get_contiguous_range(entry.second)
               };
             });
    }

    /**
     * @brief Returns a read-only view of `(key, span of mapped values)` pairs for every unique key.
     * @note Prefer this accessor for full-container scans over high-multiplicity maps.
     */
    [[nodiscard]] auto buckets() const& VAULT_LIFETIMEBOUND {
      return map_ | std::views::transform([](auto const& entry) noexcept {
               return std::pair<Key const&, std::span<Mapped const>>{
                 entry.first, get_contiguous_range(entry.second)
               };
             });
    }

    auto buckets() const&& -> void = delete;

    // ------------------------------------------------------------------------
    // Non-Member Operators (Equality)
    // ------------------------------------------------------------------------

    /**
     * @brief Compares two unordered_flat_multimaps for equality.
     * @details Uses a direct comparison for single-element buckets, an allocator-aware
     *          sorted-pointer fast path for large (> 32) buckets of integral or pointer
     *          `Mapped` types (ordered via `std::less<Mapped>`), and `std::is_permutation`
     *          otherwise.
     * @complexity O(N) average; O(K log K) for large integral/pointer buckets, O(K^2) worst case
     *             for other types with large duplicate-key buckets.
     */
    [[nodiscard]] friend auto operator==(unordered_flat_multimap const& lhs, unordered_flat_multimap const& rhs)
      -> bool {
      if (lhs.size() != rhs.size() || lhs.map_.size() != rhs.map_.size()) {
        return false;
      }

      for (auto lhs_it = lhs.map_.begin(); lhs_it != lhs.map_.end(); ++lhs_it) {
        auto rhs_it = rhs.map_.find(lhs_it->first);

        if (rhs_it == rhs.map_.end()) {
          return false;
        }

        auto const lhs_range = lhs.get_contiguous_range(lhs_it->second);
        auto const rhs_range = rhs.get_contiguous_range(rhs_it->second);

        if (lhs_range.size() != rhs_range.size()) {
          return false;
        }

        if (lhs_range.size() == 1) [[likely]] {
          if (!(lhs_range[0] == rhs_range[0])) {
            return false;
          }
          continue;
        }

        if constexpr (std::is_integral_v<Mapped> || std::is_pointer_v<Mapped>) {
          if (lhs_range.size() > 32) {
            auto const n      = lhs_range.size();
            using ptr_alloc_t = typename alloc_traits::template rebind_alloc<Mapped const*>;
            auto const                                                ptr_alloc = ptr_alloc_t(lhs.map_.get_allocator());
            vault::containers::fam_vector<Mapped const*, ptr_alloc_t> lhs_ptrs{ptr_alloc};
            vault::containers::fam_vector<Mapped const*, ptr_alloc_t> rhs_ptrs{ptr_alloc};
            lhs_ptrs.reserve(n);
            rhs_ptrs.reserve(n);
            for (std::size_t i = 0; i < n; ++i) {
              lhs_ptrs.push_back(&lhs_range[i]);
              rhs_ptrs.push_back(&rhs_range[i]);
            }
            auto const cmp = [](Mapped const* a, Mapped const* b) noexcept(
                               noexcept(std::less<Mapped>{}(*a, *b))
                             ) -> bool { return std::less<Mapped>{}(*a, *b); };
            std::sort(lhs_ptrs.begin(), lhs_ptrs.end(), cmp);
            std::sort(rhs_ptrs.begin(), rhs_ptrs.end(), cmp);
            for (std::size_t i = 0; i < n; ++i) {
              if (!(*lhs_ptrs[i] == *rhs_ptrs[i])) {
                return false;
              }
            }
            continue;
          }
        }

        if (!std::is_permutation(lhs_range.begin(), lhs_range.end(), rhs_range.begin(), rhs_range.end())) {
          return false;
        }
      }

      return true;
    }

  private:
    [[nodiscard]] auto mapped_allocator() const noexcept -> mapped_allocator_type {
      return mapped_allocator_type(map_.get_allocator());
    }

    [[nodiscard]] auto
    make_iterator(typename underlying_map_type::iterator map_it, size_type vec_idx) noexcept VAULT_LIFETIMEBOUND
      -> iterator {
      return iterator{map_it, vec_idx};
    }

    [[nodiscard]] auto make_const_iterator(
      typename underlying_map_type::const_iterator map_it,
      size_type                                    vec_idx
    ) const noexcept VAULT_LIFETIMEBOUND -> const_iterator {
      return const_iterator{map_it, vec_idx};
    }

    auto demote_or_release(typename underlying_map_type::iterator mut_it, fam_vec_type& handle) noexcept -> void {
      if constexpr (has_inline_storage) {
        if (handle.size() == 1) {
          mut_it->second = make_inline_payload(handle.front());
          return;
        }
      }
      mut_it->second = release_as_payload(handle);
    }

    template <typename MapIter>
    auto erase_bucket(MapIter map_it) noexcept -> typename underlying_map_type::iterator {
      auto const payload = map_it->second;
      auto const count   = static_cast<size_type>(get_contiguous_range(payload).size());
      destroy_payload(payload);
      size_ -= count;
      return map_.erase(map_it);
    }

    auto erase_subrange(
      typename underlying_map_type::iterator mut_it,
      size_type                              from_idx,
      size_type                              to_idx
    ) VAULT_LIFETIMEBOUND -> iterator {
      auto const payload = mut_it->second;
      auto const count   = to_idx - from_idx;
      auto       handle  = fam_vec_type::adopt_raw_block(get_block(payload), mapped_allocator());
      try {
        handle.erase(handle.begin() + from_idx, handle.begin() + to_idx);
      } catch (...) {
        mut_it->second = release_as_payload(handle);
        throw;
      }

      size_ -= count;
      if (handle.empty()) {
        return make_iterator(map_.erase(mut_it), 0);
      }

      auto const remaining_size = handle.size();
      demote_or_release(mut_it, handle);
      return from_idx < remaining_size ? make_iterator(mut_it, from_idx) : make_iterator(std::next(mut_it), 0);
    }

    auto erase_at(typename underlying_map_type::iterator map_it, size_type vec_idx) VAULT_LIFETIMEBOUND -> iterator {
      auto const payload = map_it->second;

      if constexpr (has_inline_storage) {
        if (!is_block(payload)) {
          return make_iterator(erase_bucket(map_it), 0);
        }
      }

      auto* blk = get_block(payload);
      if (blk->size == 1) {
        return make_iterator(erase_bucket(map_it), 0);
      }

      auto*      elems    = blk->elements();
      auto const last_idx = blk->size - 1;
      if (vec_idx != last_idx) {
        elems[vec_idx] = std::move(elems[last_idx]);
      }
      auto mapped_alloc = mapped_allocator();
      if constexpr (
        !std::is_trivially_destructible_v<Mapped> || vault::concepts::has_custom_destroy<mapped_allocator_type, Mapped>
      ) {
        std::allocator_traits<mapped_allocator_type>::destroy(mapped_alloc, elems + last_idx);
      }
      --blk->size;
      --size_;

      if constexpr (has_inline_storage) {
        if (blk->size == 1) {
          auto const sole = elems[0];
          destroy_payload(payload);
          map_it->second = make_inline_payload(sole);
          return vec_idx == 0 ? make_iterator(map_it, 0) : make_iterator(std::next(map_it), 0);
        }
      }

      return vec_idx < blk->size ? make_iterator(map_it, vec_idx) : make_iterator(std::next(map_it), 0);
    }

    /**
     * @brief Mutable contiguous range accessor.
     */
    [[nodiscard]] static constexpr auto get_contiguous_range(payload_type& payload) noexcept
      -> std::span<Mapped> {
      if constexpr (is_lsb_eligible) {
        if (!is_block(payload)) {
          return {&payload, 1};
        }
      } else if constexpr (is_inline_value_eligible) {
        if (!is_block(payload)) {
          return {&payload.inl.value, 1};
        }
      }
      auto* blk = get_block(payload);
      return {blk->elements(), blk->size};
    }

    /**
     * @brief Const contiguous range accessor.
     */
    [[nodiscard]] static constexpr auto get_contiguous_range(payload_type const& payload) noexcept
      -> std::span<Mapped const> {
      if constexpr (is_lsb_eligible) {
        if (!is_block(payload)) {
          return {&payload, 1};
        }
      } else if constexpr (is_inline_value_eligible) {
        if (!is_block(payload)) {
          return {&payload.inl.value, 1};
        }
      }
      auto const* blk = get_block(payload);
      return {blk->elements(), blk->size};
    }

    /**
     * @brief Safely applies the LSB tag (if eligible) and releases the fam_vector handle.
     */
    [[nodiscard]] auto release_as_payload(fam_vec_type& handle) noexcept -> payload_type {
      if constexpr (is_lsb_eligible) {
        return reinterpret_cast<Mapped>(reinterpret_cast<std::uintptr_t>(handle.release_raw_block()) | tag_bit);
      } else if constexpr (is_inline_value_eligible) {
        payload_type p{};
        p.bits = reinterpret_cast<std::uintptr_t>(handle.release_raw_block()) | tag_bit;
        return p;
      } else {
        return handle.release_raw_block();
      }
    }

    /**
     * @brief Safely drops a payload using the specified mapped allocator.
     */
    auto destroy_payload(payload_type const payload, mapped_allocator_type const& alloc) noexcept -> void {
      if constexpr (has_inline_storage) {
        if (!is_block(payload)) {
          return;
        }
      }
      auto handle = fam_vec_type::adopt_raw_block(get_block(payload), alloc);
    }

    /**
     * @brief Safely drops a payload, utilizing fam_vector's RAII to deallocate if it's a block.
     */
    auto destroy_payload(payload_type const payload) noexcept -> void {
      destroy_payload(payload, mapped_allocator());
    }

    template <bool Move, typename OtherMap>
    auto transfer_elements_from(OtherMap&& other) -> void {
      try {
        map_.max_load_factor(other.max_load_factor());
        map_.reserve(other.map_.size());
        for (auto& [key, payload] : other.map_) {
          auto const range = other.get_contiguous_range(payload);
          auto const count = static_cast<size_type>(range.size());

          if constexpr (has_inline_storage) {
            if (count == 1) {
              if constexpr (Move) {
                auto const value = std::move(range.front());
                map_.emplace(key, make_inline_payload(value));
              } else {
                map_.emplace(key, make_inline_payload(range.front()));
              }
              continue;
            }
          }

          auto handle = [&]() -> fam_vec_type {
            if constexpr (Move) {
              return fam_vec_type{
                std::make_move_iterator(range.begin()), std::make_move_iterator(range.end()), mapped_allocator()
              };
            } else {
              return fam_vec_type{range.begin(), range.end(), mapped_allocator()};
            }
          }();

          auto result          = map_.emplace(key, payload_type{});
          result.first->second = release_as_payload(handle);
        }
      } catch (...) {
        clear();
        throw;
      }
      if constexpr (Move) {
        size_ = std::exchange(other.size_, 0);
        other.clear();
      } else {
        size_ = other.size_;
      }
    }

    template <typename K, typename V>
    auto insert_impl(K&& key, V&& mapped) VAULT_LIFETIMEBOUND -> iterator {
      auto  result  = map_.try_emplace(std::forward<K>(key), payload_type{});
      auto  it      = result.first;
      auto& payload = it->second;

      // Brand new key inserted
      if (result.second) {
        try {
          if constexpr (has_inline_storage) {
            payload = make_inline_payload(static_cast<Mapped>(std::forward<V>(mapped)));
          } else {
            auto handle = fam_vec_type{mapped_allocator()};
            handle.push_back(std::forward<V>(mapped));
            payload = release_as_payload(handle);
          }
          ++size_;
          return make_iterator(it, 0);
        } catch (...) {
          map_.erase(it);
          throw;
        }
      }

      // Key exists, converting inline to block
      if constexpr (has_inline_storage) {
        if (!is_block(payload)) {
          auto handle = fam_vec_type{mapped_allocator()};
          handle.reserve(2);
          handle.push_back(get_single(payload));
          handle.push_back(std::forward<V>(mapped));

          payload = release_as_payload(handle);
          ++size_;
          return make_iterator(it, 1);
        }
      }

      // Key exists, appending to existing block
      auto* blk          = get_block(payload);
      auto  mapped_alloc = mapped_allocator();
      if (blk->size < blk->capacity) [[likely]] {
        auto const new_idx = blk->size;
        std::allocator_traits<mapped_allocator_type>::construct(
          mapped_alloc, blk->elements() + new_idx, std::forward<V>(mapped)
        );
        ++blk->size;
        ++size_;
        return make_iterator(it, new_idx);
      }

      auto handle = fam_vec_type::adopt_raw_block(blk, mapped_alloc);
      try {
        handle.push_back(std::forward<V>(mapped));
        auto const new_idx = handle.size() - 1;
        payload            = release_as_payload(handle);
        ++size_;
        return make_iterator(it, new_idx);
      } catch (...) {
        payload = release_as_payload(handle);
        throw;
      }
    }
  };

  // ------------------------------------------------------------------------
  // Deduction Guides
  // ------------------------------------------------------------------------

  template <
    vault::concepts::input_iterator_like InputIt,
    typename Hash = boost::hash<std::remove_const_t<typename std::iterator_traits<InputIt>::value_type::first_type>>,
    typename KeyEqual =
      std::equal_to<std::remove_const_t<typename std::iterator_traits<InputIt>::value_type::first_type>>,
    typename Allocator = std::allocator<std::pair<
      std::remove_const_t<typename std::iterator_traits<InputIt>::value_type::first_type> const,
      typename std::iterator_traits<InputIt>::value_type::second_type>>>
  unordered_flat_multimap(
    InputIt,
    InputIt,
    std::size_t = 0,
    Hash        = Hash(),
    KeyEqual    = KeyEqual(),
    Allocator   = Allocator()
  )
    -> unordered_flat_multimap<
      std::remove_const_t<typename std::iterator_traits<InputIt>::value_type::first_type>,
      typename std::iterator_traits<InputIt>::value_type::second_type,
      Hash,
      KeyEqual,
      Allocator>;

  template <
    typename Key,
    typename Mapped,
    typename Hash      = boost::hash<std::remove_const_t<Key>>,
    typename KeyEqual  = std::equal_to<std::remove_const_t<Key>>,
    typename Allocator = std::allocator<std::pair<std::remove_const_t<Key> const, Mapped>>>
  unordered_flat_multimap(
    std::initializer_list<std::pair<Key, Mapped>>,
    std::size_t = 0,
    Hash        = Hash(),
    KeyEqual    = KeyEqual(),
    Allocator   = Allocator()
  ) -> unordered_flat_multimap<std::remove_const_t<Key>, Mapped, Hash, KeyEqual, Allocator>;

  template <
    std::ranges::input_range R,
    typename Hash      = boost::hash<std::remove_const_t<typename std::ranges::range_value_t<R>::first_type>>,
    typename KeyEqual  = std::equal_to<std::remove_const_t<typename std::ranges::range_value_t<R>::first_type>>,
    typename Allocator = std::allocator<std::pair<
      std::remove_const_t<typename std::ranges::range_value_t<R>::first_type> const,
      typename std::ranges::range_value_t<R>::second_type>>>
  unordered_flat_multimap(
    std::from_range_t,
    R&&,
    std::size_t = 0,
    Hash        = Hash(),
    KeyEqual    = KeyEqual(),
    Allocator   = Allocator()
  )
    -> unordered_flat_multimap<
      std::remove_const_t<typename std::ranges::range_value_t<R>::first_type>,
      typename std::ranges::range_value_t<R>::second_type,
      Hash,
      KeyEqual,
      Allocator>;

  // ------------------------------------------------------------------------
  // Non-Member Operators & Functions
  // ------------------------------------------------------------------------

  /**
   * @brief Erases all elements satisfying the predicate from the container.
   */
  template <typename Key, typename Mapped, typename Hash, typename KeyEqual, typename Allocator, typename Pred>
  auto erase_if(unordered_flat_multimap<Key, Mapped, Hash, KeyEqual, Allocator>& c, Pred pred) ->
    typename unordered_flat_multimap<Key, Mapped, Hash, KeyEqual, Allocator>::size_type {
    auto const old_size = c.size();
    for (auto it = c.begin(), last = c.end(); it != last;) {
      if (pred(*it)) {
        it = c.erase(it);
      } else {
        ++it;
      }
    }
    return old_size - c.size();
  }

  /**
   * @brief Exchanges the contents of two unordered_flat_multimaps.
   */
  template <typename Key, typename Mapped, typename Hash, typename KeyEqual, typename Allocator>
  auto swap(
    unordered_flat_multimap<Key, Mapped, Hash, KeyEqual, Allocator>& lhs,
    unordered_flat_multimap<Key, Mapped, Hash, KeyEqual, Allocator>& rhs
  ) noexcept(noexcept(lhs.swap(rhs))) -> void {
    lhs.swap(rhs);
  }

} // namespace vault
