#include <cstring> // required for std::memset
#include <cstdint>



template<std::size_t BlockSize,std::size_t PoolSize>
class MemoryPool {
  // intrusive list
  struct Node {
    Node * next;
  };

  void * chunk_{nullptr};
  Node * intrusive_list_{nullptr};

  // Align the data
  static constexpr std::size_t Alignment = alignof(max_align_t); // AI DICE QUE ESTA LINEA ES TRICKY y puede hacer desperdiciar mucho espacio

  static constexpr std::size_t MinBlockSize = std::max(Alignment,BlockSize);

  static constexpr std::size_t ActualBlockSize = (MinBlockSize + Alignment - 1) & ~(Alignment - 1); // Min multiple of Alignment that fits blocksize

  static constexpr std::size_t capacity_in_bytes = ActualBlockSize * PoolSize;


  /// constructor. 
  MemoryPool() {
    // allocate the memory
    chunk_ = ::operator new(capacity_in_bytes,std::align_val_t{Alignment});

    // page pre fault at construction so that TLB set memory
    std::memset(chunk_,0,capacity_in_bytes);

    // Fill the intrusive list nodes with the memory

    char * start = static_cast<char*>(chunk_);

    for (std::size_t i = 0; i < PoolSize;++i) {
      Node * node = reinterpret_cast<Node*>(start + i * ActualBlockSize);
      node->next = intrusive_list_;
      intrusive_list_ = node;
    }
  }


public:
  ~MemoryPool() {
    ::operator delete(chunk_,std::align_val_t{Alignment});
  }

  static MemoryPool& get_instance() {
    thread_local MemoryPool instance;
    return instance;
  }

  void * allocate() noexcept {
    if (!intrusive_list_) [[unlikely]] {
      return nullptr;
    }
    Node * node = intrusive_list_;
    intrusive_list_ = intrusive_list_->next;
    return node; // implicit conversion to void*
  }

  void deallocate(void * ptr) noexcept {
    if (!ptr) [[unlikely]] {
      return;
    }

    // Notifies the compiler to safely look past the destroyed Order object 
    // and re-initialize a valid Node pointer accessor.
    // Under strict C++ rules the object Node was destroyed when we used placement new in its place to build something.
    // In general compilers understand this, but std::launder() prevents optimisations that could take the
    // Node * node = static_cast<Node*>(ptr); as an error
    Node * node = std::launder(static_cast<Node*>(ptr));
    node->next = intrusive_list_;
    intrusive_list_ = node;
  }

};




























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