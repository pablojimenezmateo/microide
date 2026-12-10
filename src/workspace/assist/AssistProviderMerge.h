#pragma once

#include <algorithm>
#include <cstddef>
#include <functional>
#include <type_traits>
#include <utility>
#include <vector>

#include "util/FlatDedupSet.h"

namespace microide::workspace::assist_merge {

struct TwoSourceState {
  bool lsp_authoritative = false;
  bool lsp_pending = true;
  bool plugin_pending = true;
  bool lsp_failed = false;

  bool AnyPending() const { return lsp_pending || plugin_pending; }
};

template <typename Key, typename = void>
struct IsStdHashable : std::false_type {};
template <typename Key>
struct IsStdHashable<
    Key, std::void_t<decltype(std::declval<std::hash<Key>>()(std::declval<const Key&>()))>>
    : std::true_type {};

template <typename Item, typename KeyOf, typename Take>
std::vector<Item> RankedUnionImpl(std::size_t primary_size, std::size_t secondary_size,
                                  KeyOf key_of, Take&& take) {
  using Key = std::decay_t<decltype(key_of(std::declval<const Item&>()))>;
  const std::size_t total = primary_size + secondary_size;
  std::vector<Item> merged;
  merged.reserve(total);

  if constexpr (IsStdHashable<Key>::value) {
    constexpr std::size_t kHashThreshold = 128;
    if (total >= kHashThreshold) {
      util::FlatDedupSet<Key> seen(total);
      take([&](auto&& item) {
        if (seen.Contains(key_of(item))) {
          return;
        }
        merged.push_back(std::forward<decltype(item)>(item));
        (void)seen.Insert(key_of(merged.back()));
      });
      return merged;
    }
  }

  std::vector<Key> seen;
  seen.reserve(total);
  take([&](auto&& item) {
    if (std::find(seen.begin(), seen.end(), key_of(item)) != seen.end()) {
      return;
    }
    merged.push_back(std::forward<decltype(item)>(item));
    seen.push_back(key_of(merged.back()));
  });
  return merged;
}

template <typename Item, typename KeyOf>
std::vector<Item> RankedUnion(const std::vector<Item>& primary,
                              const std::vector<Item>& secondary, KeyOf key_of) {
  return RankedUnionImpl<Item>(primary.size(), secondary.size(), key_of, [&](auto&& append) {
    for (const Item& item : primary) {
      append(item);
    }
    for (const Item& item : secondary) {
      append(item);
    }
  });
}

template <typename Item, typename KeyOf>
std::vector<Item> RankedUnion(std::vector<Item>&& primary, std::vector<Item>&& secondary,
                              KeyOf key_of) {
  return RankedUnionImpl<Item>(primary.size(), secondary.size(), key_of, [&](auto&& append) {
    for (Item& item : primary) {
      append(std::move(item));
    }
    for (Item& item : secondary) {
      append(std::move(item));
    }
  });
}

enum class NavChoice { Pending, UseLsp, UsePlugin, None };

inline NavChoice ChooseNavigation(bool lsp_authoritative, bool lsp_pending, bool lsp_has_result,
                                  bool plugin_pending, bool plugin_has_result) {
  const bool preferred_pending = lsp_authoritative ? lsp_pending : plugin_pending;
  const bool preferred_has = lsp_authoritative ? lsp_has_result : plugin_has_result;
  const bool other_pending = lsp_authoritative ? plugin_pending : lsp_pending;
  const bool other_has = lsp_authoritative ? plugin_has_result : lsp_has_result;

  if (preferred_pending) {
    return NavChoice::Pending;
  }
  if (preferred_has) {
    return lsp_authoritative ? NavChoice::UseLsp : NavChoice::UsePlugin;
  }
  if (other_pending) {
    return NavChoice::Pending;
  }
  if (other_has) {
    return lsp_authoritative ? NavChoice::UsePlugin : NavChoice::UseLsp;
  }
  return NavChoice::None;
}

}
