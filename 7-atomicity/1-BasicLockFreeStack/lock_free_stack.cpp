#include <vector>
#include <atomic>
#include <thread>
#include <cassert>



template<typename T>
class LockFreeStack {
  struct Node {
    T val_;
    Node * next_;
    explicit Node(const T& val) : val_{val},next_{nullptr} {}
  };

  std::atomic<Node*> head_;

public:
  LockFreeStack() : head_{nullptr}{}

  ~LockFreeStack() {
    Node * n = head_.load(std::memory_order_relaxed);
    while(n) {
      Node * next = n->next_;
      delete n;
      n = next;
    }
  }

  void push(const T& val) {
    Node * new_node = new Node(val);

    // snapshop of the value into the cache of the core. So far we do not need more
    Node * old_node = head_.load(std::memory_order_relaxed);

    // the actual CAS logic
    do {
      new_node->next_ = old_node;
    } while(!head_.compare_exchange_weak(old_node,
                                        new_node,
                                        std::memory_order_release,
                                        std::memory_order_relaxed));                                     
  }

  bool pop(T & out) {
    Node * old_head = head_.load(std::memory_order_acquire); // parece que acquire aqui tambien es mejor

    while(old_head) {
      Node * next = old_head->next_;

      if (head_.compare_exchange_weak(old_head,
                                      next,
                                      std::memory_order_acquire, // you need that old head -> next is sychronised with the push. With acquire you erase your local cache and load again
                                      std::memory_order_relaxed)) {
        
        out = std::move(old_head->val_);
        delete old_head; // quite unsafe
        return true;
      }

      // CAS operation failed. We updated old head to be current head, and repeat loop.
    }
    // stack empty
    return false;
  }

};


































int main(){
    
  LockFreeStack<int> stack;

  int threads = 4;
  int iters   = 1000;

  std::vector<std::thread> producers;
  producers.reserve(threads);

  for (int t = 0; t < threads; ++t) {
      producers.emplace_back([t, &stack,iters]() {
          for (int i = 0; i < iters; ++i) {
              stack.push(t * iters + i);
          }
      });
  }

  for (auto& th : producers) {
      th.join();
  }

  std::vector<bool> seen(threads * iters, false);

  int value;
  int count = 0;
  while (stack.pop(value)) {
      assert(value >= 0 && value < threads * iters);
      assert(!seen[value]); // no duplicates
      seen[value] = true;
      ++count;
  }

    assert(count == threads * iters);


}