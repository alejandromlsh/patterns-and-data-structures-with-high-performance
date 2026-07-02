#include <cstddef>
#include <cstdint>
#include <new>
#include <memory>
#include <utility>
#include <type_traits>

#include <iostream>

template<std::size_t BlockSize>
class alignas(64) FreeListMemoryPool { // Align to cache-line size to avoid false sharing
  struct Node {
    Node* next;
  };

  Node* free_list_{nullptr};

  static constexpr std::size_t Alignment = alignof(std::max_align_t);
  static constexpr std::size_t MinBlockSize = BlockSize > sizeof(Node) ? BlockSize : sizeof(Node);
  static constexpr std::size_t ActualBlockSize = (MinBlockSize + Alignment - 1) & ~(Alignment - 1);

  FreeListMemoryPool() noexcept = default;
  
public:
  // FIX 1: Enforce RAII cleanup on thread/pool destruction to prevent massive memory leaks
  ~FreeListMemoryPool() noexcept {
    release_free_list();
  }

  FreeListMemoryPool(const FreeListMemoryPool&) = delete;
  FreeListMemoryPool(FreeListMemoryPool&&) = delete;
  FreeListMemoryPool& operator=(const FreeListMemoryPool&) = delete;
  FreeListMemoryPool& operator=(FreeListMemoryPool&&) = delete;

  static FreeListMemoryPool& get_instance() {
    thread_local FreeListMemoryPool instance;
    return instance;
  }

  void* allocate() {
    if (free_list_) [[likely]] {
      Node* node = free_list_;
      free_list_ = node->next;
      return static_cast<void*>(node);
    }
    return ::operator new(ActualBlockSize, std::align_val_t{Alignment});
  }

  void deallocate(void* p) noexcept {
    if (!p) [[unlikely]] {
      return;
    }
    // FIX 2: Placement new to formally start the lifetime of Node to comply with strict aliasing rules
    Node* node = ::new (p) Node;
    node->next = free_list_;
    free_list_ = node;
  }

  void release_free_list() noexcept {
    while (free_list_) {
      Node* node = free_list_;
      free_list_ = node->next;
      // FIX 3: Sized delete optimization to prevent undefined compilation behavior
      ::operator delete(node, ActualBlockSize, std::align_val_t{Alignment});
    }
  }

  static constexpr std::size_t block_size() noexcept {
    return ActualBlockSize;
  }
};

template<typename T, std::size_t BlockSize>
struct FreeListDeleter {
  void operator()(T* p) const noexcept {
    if (!p) return;
    p->~T();
    FreeListMemoryPool<BlockSize>::get_instance().deallocate(p);
  }
};

template<typename T, std::size_t BlockSize, typename... Args>
[[nodiscard]] std::unique_ptr<T, FreeListDeleter<T, BlockSize>>
make_freelist_unique(Args&&... args) {
  static_assert(sizeof(T) <= BlockSize, "Object size exceeds requested BlockSize.");
  static_assert(alignof(T) <= alignof(std::max_align_t), "Object alignment requirements too high.");

  void* mem = FreeListMemoryPool<BlockSize>::get_instance().allocate();
  try {
    T* obj = ::new (mem) T(std::forward<Args>(args)...);
    return std::unique_ptr<T, FreeListDeleter<T, BlockSize>>(obj);
  } catch (...) {
    FreeListMemoryPool<BlockSize>::get_instance().deallocate(mem);
    throw;
  }
}



int main(){

  struct Block {
    int date = 23092026;
    double price = 66666;
    std::uint64_t a = 8;
    bool start = true;
    const char * b = "hola/0"; 
    Block() = default;
    ~Block() {
      std::cout << "destroying a block\n";
    }
  };

  auto& pool = FreeListMemoryPool<sizeof(Block)>::get_instance();

  void * first_space_for_blocks = pool.allocate();

  Block * usable = static_cast<Block*>(first_space_for_blocks);

  new(first_space_for_blocks) Block();

  std::cout << usable->price << std::endl;

  {
    auto un_ptr = make_freelist_unique<Block,sizeof(Block)>();
    std::cout << un_ptr->a << std::endl;
  }

  std::cout << "still in main program\n";
  return 0;
  
}
