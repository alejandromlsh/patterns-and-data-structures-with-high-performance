#include <cstddef>
#include <cstring>
#include <cstdint>
#include <iostream>
#include <memory>



// 9

template<std::size_t BlockSize,std::size_t PoolSize>
class MemoryPool {
  // intrusive list
  struct Node {
    Node * next;
  };

  void * chunk{nullptr};
  Node * intrusive_list{nullptr};
  
  // alignmentsalignmen
  static constexpr std::size_t Alignment = alignof(std::max_align_t);

  static constexpr std::size_t MinBlockSize = std::max(BlockSize,sizeof(Node));

  static constexpr std::size_t ActualBlockSize = (MinBlockSize + Alignment - 1) & ~(Alignment - 1);

  static constexpr std::size_t capacity_bytes = ActualBlockSize * PoolSize;

  MemoryPool() {
    chunk = operator new(capacity_bytes,std::align_val_t{Alignment});

    std::memset(chunk,0,capacity_bytes);

    char * start = static_cast<char*>(chunk);
    for (std::size_t i = 0; i < PoolSize;++i) {
      Node * node = reinterpret_cast<Node *>(start + i * ActualBlockSize);
      node->next = intrusive_list;
      intrusive_list = node;
    }
  }

public:
  ~MemoryPool() noexcept {
    operator delete(chunk,std::align_val_t{Alignment});
  }

  static MemoryPool& get_instance() {
    thread_local MemoryPool instance;
    return instance;
  }


  // The memory pool follows a LIFO approach that is more cache friendly
  void * allocate() noexcept {
    if (!intrusive_list) [[unlikely]] {
      return nullptr;
    }

    Node * node = intrusive_list;
    intrusive_list = intrusive_list->next;
    return node;
  }

  void deallocate(void * ptr) noexcept {
    if (!ptr) [[unlikely]] {
      return;
    }
    Node * node = static_cast<Node*>(ptr);
    node->next = intrusive_list;
    intrusive_list = node;
  }
};


// custom deleter
template<typename T, std::size_t B, std::size_t P>
struct PoolDeleter {
  void operator()(T * ptr) {
    if (ptr) {
      ptr->~T();
      MemoryPool<B,P>::get_instance().deallocate(ptr);
    }
  }
};

template<typename T, std::size_t B, std::size_t P,typename ... Args>
std::unique_ptr<T,PoolDeleter<T,B,P>> make_pool_unique(Args&& ... args) {
  static_assert(B >= sizeof(T),"T must fit in BlockSize");

  void * mem = MemoryPool<B,P>::get_instance().allocate();

  if (!mem) {
    return std::unique_ptr<T,PoolDeleter<T,B,P>>();
  }
  T * constructed_element = new(mem) T(std::forward<Args>(args)...);
  return std::unique_ptr<T,PoolDeleter<T,B,P>>(constructed_element);

}



































template<typename T,std::size_t BlockSize,std::size_t PoolSize>
class PoolAllocator {
public:
  using value_type = T;

  PoolAllocator() noexcept = default;

  template<typename U>
  PoolAllocator(const PoolAllocator<U,BlockSize,PoolSize>&) {}

  template<typename U>
  struct rebind {
    using other = PoolAllocator<U,BlockSize,PoolSize>;
  };

  T * allocate(std::size_t n) {
    if (n == 1 && sizeof(T) <= BlockSize) [[likely]] {
      if ( void *ptr = MemoryPool<BlockSize,PoolSize>::get_instance().allocate()) {
        return static_cast<T*>(ptr);
      }
    }
    throw std::bad_alloc();
  }

  void deallocate(T* ptr, std::size_t n = 1) {
    if (ptr && n == 1) [[likely]] {
      MemoryPool<BlockSize,PoolSize>::get_instance().deallocate(ptr);
      return;
    }
    throw std::bad_alloc();
  }
};

template<typename T, typename U, std::size_t BlockSize,std::size_t PoolSize>
bool operator==(const PoolAllocator<T,BlockSize,PoolSize>&,const PoolAllocator<U,BlockSize,PoolSize>&) noexcept {return true;}

template<typename T, typename U, std::size_t BlockSize,std::size_t PoolSize>
bool operator!=(const PoolAllocator<T,BlockSize,PoolSize>&,const PoolAllocator<U,BlockSize,PoolSize>&) noexcept {return false;}


int mmain(){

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

  auto& pool = MemoryPool<sizeof(Block),16>::get_instance();

  void * first_space_for_blocks = pool.allocate();

  Block * usable = static_cast<Block*>(first_space_for_blocks);

  new(first_space_for_blocks) Block();

  std::cout << usable->price << std::endl;

  {
    auto un_ptr = make_pool_unique<Block,sizeof(Block),16>();
    std::cout << un_ptr->a << std::endl;
  }

  std::cout << "still in main program\n";
  return 0;
  
}