#pragma once
#include <unordered_map>
#include <list>

template<typename T>
class LRUCache {
  struct Node {
    int val;
    std::size_t key;
  };

  std::list<Node> items_;
  using iterator = std::list<Node>::iterator;
  std::unordered_map<std::size_t,iterator> cache_;
  std::size_t capacity_;

public:
  explicit LRUCache(std::size_t cap) : capacity_{cap} {}
  
  int get(std::size_t key) noexcept {
    if (auto it = cache_.find(key); it != cache_.end()) {
      items_.splice(items_.begin(),items_,it->second);
      return it->second->val;
    }
    return -1;


  }

  void put(std::size_t key, int val) noexcept {
    if (auto it = cache_.find(key); it != cache_.end()) {
      it->second->val = val;
      items_.splice(items_.begin(),items_,it->second);
    }

    if (items_.size() == capacity_) {
      // remove last
      auto & el = items_.back();
      cache_.erase(el.key);
      items_.pop_back();
    }

    items_.push_front({.val = val,.key = key});
    cache_[key] = items_.begin();
  }
};