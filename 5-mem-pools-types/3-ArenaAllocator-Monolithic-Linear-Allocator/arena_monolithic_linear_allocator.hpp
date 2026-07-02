#include <cstddef>
#include <cstdint>
#include <new>
#include <memory>
#include <utility>
#include <type_traits>
#include <concepts>

// Alineación típica de una línea de caché en arquitecturas x86_64 / ARM64
inline constexpr std::size_t CacheLineSize = 64;

template<std::size_t ArenaSize>
class alignas(CacheLineSize) FixedArenaMemoryPool {
private:
    std::byte* buffer_{nullptr};      // Inicio del bloque contiguo de memoria
    std::byte* current_ptr_{nullptr};  // El "Bump Pointer" que avanza linealmente
    std::byte* end_ptr_{nullptr};      // Límite superior de la Arena

    // Inicialización privada para control total de recursos (RAII)
    void allocate_arena() {
        // En HFT real, aquí se podría usar mmap con Huge Pages (MAP_HUGETLB)
        buffer_ = static_cast<std::byte*>(::operator new(ArenaSize, std::align_val_t{CacheLineSize}));
        current_ptr_ = buffer_;
        end_ptr_ = buffer_ + ArenaSize;
    }

public:
    // Constructor: Reserva toda la memoria de inmediato en el arranque de la aplicación
    FixedArenaMemoryPool() {
        allocate_arena();
    }

    // Destructor: Libera el bloque masivo por completo
    ~FixedArenaMemoryPool() noexcept {
        if (buffer_) {
            ::operator delete(buffer_, ArenaSize, std::align_val_t{CacheLineSize});
        }
    }

    // Deshabilitar semánticas de copia y movimiento para garantizar seguridad en sistemas de baja latencia
    FixedArenaMemoryPool(const FixedArenaMemoryPool&) = delete;
    FixedArenaMemoryPool(FixedArenaMemoryPool&&) = delete;
    FixedArenaMemoryPool& operator=(const FixedArenaMemoryPool&) = delete;
    FixedArenaMemoryPool& operator=(FixedArenaMemoryPool&&) = delete;

    /**
     * @brief Asigna memoria continua respetando la alineación estricta del tipo de dato.
     * @note Complejidad O(1) determinista en nanosegundos.
     */
    template<typename T>
    [[nodiscard]] void* allocate() noexcept {
        constexpr std::size_t size = sizeof(T);
        constexpr std::size_t alignment = alignof(T);

        // std::align calcula cuántos bytes de padding se necesitan y ajusta el puntero de forma nativa
        void* ptr = static_cast<void*>(current_ptr_);
        std::size_t space = static_cast<std::size_t>(end_ptr_ - current_ptr_);

        if (std::align(alignment, size, ptr, space)) [[likely]] {
            current_ptr_ = static_cast<std::byte*>(ptr) + size;
            return ptr;
        }

        // HFT Policy: Si la Arena se llena en producción, es un fallo crítico de dimensionamiento
        return nullptr; 
    }

    /**
     * @brief Libera TODA la memoria de la Arena reposicionando el puntero al inicio.
     * @note Operación O(1). No invoca destructores de objetos individuales.
     */
    void reset() noexcept {
        current_ptr_ = buffer_;
    }

    // Métodos de monitoreo (útiles para telemetría y perfiles de rendimiento)
    [[nodiscard]] std::size_t used_bytes() const noexcept {
        return static_cast<std::size_t>(current_ptr_ - buffer_);
    }

    [[nodiscard]] std::size_t available_bytes() const noexcept {
        return static_cast<std::size_t>(end_ptr_ - current_ptr_);
    }
};

// ==========================================
// MÓDULO GESTOR DE OBJETOS RAII (FACTORY PATTERN)
// ==========================================

template<typename T, std::size_t ArenaSize>
class ArenaDeleter {
private:
    // Guardamos puntero para saber si queremos registrar la destrucción (opcional en HFT)
    // En Arenas puras, la destrucción manual se suele omitir en favor del reset() general.
public:
    void operator()(T* p) const noexcept {
        if (p) {
            p->~T(); // Invocamos el destructor para limpiar recursos internos (ej. std::string o vectores dentro de T)
            // NOTA: No devolvemos la memoria individualmente a la Arena porque es un Bump Allocator.
        }
    }
};

/**
 * @brief Factory en línea para instanciar objetos de manera segura dentro de la Arena.
 */
template<typename T, std::size_t ArenaSize, typename... Args>
[[nodiscard]] auto make_arena_unique(FixedArenaMemoryPool<ArenaSize>& arena, Args&&... args) {
    void* mem = arena.template allocate<T>();
    if (!mem) [[unlikely]] {
        throw std::bad_alloc(); // O política personalizada de caída/pánico en HFT
    }

    T* obj = ::new (mem) T(std::forward<Args>(args)...);
    return std::unique_ptr<T, ArenaDeleter<T, ArenaSize>>(obj);
}

