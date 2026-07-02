template <class T>
class MySpecificAllocator {
public:
    using value_type = T;

    // 1. Pointer to the specific pool
    SpecificPoolClass* pool = nullptr;

    // 2. Constructors
    MySpecificAllocator() noexcept = default;
    explicit MySpecificAllocator(SpecificPoolClass* p) noexcept : pool(p) {}

    template <class U>
    MySpecificAllocator(const MySpecificAllocator<U>& other) noexcept : pool(other.pool) {}

    // 3. Allocate
    [[nodiscard]] T* allocate(std::size_t n) {
        if (n == 0) return nullptr;
        // CUSTOM LOGIC TO CALL SPECIFIC POOL
    }

    // 4. Deallocate
    void deallocate(T* p, std::size_t n) noexcept {
        if (!p) return;
        // CUSTOM LOGIC TO CALL SPECIFIC POOL
    }
};

// 5. Equality operators (Required for allocator traits)
template <class T, class U>
bool operator==(const MySpecificAllocator<T>& a, const MySpecificAllocator<U>& b) noexcept {
    return a.pool == b.pool;
}
template <class T, class U>
bool operator!=(const MySpecificAllocator<T>& a, const MySpecificAllocator<U>& b) noexcept {
    return a.pool != b.pool;
}