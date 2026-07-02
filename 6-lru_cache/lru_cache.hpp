#pragma once
#include <unordered_map>
#include <list>



template<typename T>
class LRUCache {
  struct Node {
    int key;
    T val;
  };


  using iterator = std::list<Node>::iterator;
  std::list<Node> items_;
  std::unordered_map<int,iterator> cache_;
  std::size_t capacity_{0};

public:
  LRUCache(std::size_t cap) noexcept : capacity_{cap}{}

  int get(int key) {
    if (auto it = cache_.find(key); it != cache_.end()) {
      items_.splice(items_.begin(),items_,it->second);
      return it->second->val;
    }
    return -1;
  }

  template<typename ...Args>
  void put(int key, Args&& ... args) {
    if (auto it = cache_.find(key);it != cache_.end()) {
      items_.splice(items_.begin(),items_,it->second);
      it->second->val = T(std::forward<Args>(args) ...);
      return;
    }

    if (items_.size() == capacity_) {
      Node& to_remove = items_.back();
      items_.pop_back();
      cache_.erase(to_remove.key);
    }

    items_.push_front({.key = key,.val = T(std::forward<Args>(args)...)});
    cache_[key] = items_.begin();
  }
};
