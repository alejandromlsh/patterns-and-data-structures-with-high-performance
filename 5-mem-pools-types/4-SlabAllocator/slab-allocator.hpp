#include <cstddef>
#include <new>
#include <vector>
#include <cassert>

class SlabAllocator {
    struct Slab {
        char*  data;
        bool*  used;
        std::size_t capacity;
        std::size_t used_count;
    };

public:
    explicit SlabAllocator(std::size_t object_size,
                           std::size_t objects_per_slab = 1024)
        : object_size_(object_size),
          objects_per_slab_(objects_per_slab) {
        assert(object_size_ > 0);
    }

    SlabAllocator(const SlabAllocator&) = delete;
    SlabAllocator& operator=(const SlabAllocator&) = delete;

    ~SlabAllocator() {
        for (auto& slab : slabs_) {
            ::operator delete(slab.data);
            delete[] slab.used;
        }
    }

    void* allocate() {
        for (auto& slab : slabs_) {
            if (slab.used_count < slab.capacity) {
                for (std::size_t i = 0; i < slab.capacity; ++i) {
                    if (!slab.used[i]) {
                        slab.used[i] = true;
                        ++slab.used_count;
                        return slab.data + i * object_size_;
                    }
                }
            }
        }
        // No space: create new slab
        Slab slab;
        slab.capacity  = objects_per_slab_;
        slab.used_count = 0;
        slab.data = static_cast<char*>(::operator new(object_size_ * slab.capacity));
        slab.used = new bool[slab.capacity];
        for (std::size_t i = 0; i < slab.capacity; ++i) {
            slab.used[i] = false;
        }
        slabs_.push_back(slab);
        // allocate first object
        slabs_.back().used[0] = true;
        slabs_.back().used_count = 1;
        return slabs_.back().data;
    }

    void deallocate(void* p) noexcept {
        if (!p) return;
        char* addr = static_cast<char*>(p);
        for (auto& slab : slabs_) {
            char* begin = slab.data;
            char* end   = slab.data + object_size_ * slab.capacity;
            if (addr >= begin && addr < end) {
                std::size_t idx = (addr - begin) / object_size_;
                slab.used[idx] = false;
                --slab.used_count;
                return;
            }
        }
        assert(false && "pointer not from this SlabAllocator");
    }

private:
    std::size_t object_size_;
    std::size_t objects_per_slab_;
    std::vector<Slab> slabs_;
};