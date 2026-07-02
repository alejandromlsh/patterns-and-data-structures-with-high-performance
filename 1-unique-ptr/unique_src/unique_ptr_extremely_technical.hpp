#pragma once
#include <type_traits>
#include <utility>
#include <memory>

namespace practice {

  // Excellent utility functions. Kept for completeness.
  template<typename T> std::remove_reference_t<T>&& move(T&& t) noexcept { return static_cast<std::remove_reference_t<T>&&>(t); }
  template<typename T> T&& forward(std::remove_reference_t<T>& t) noexcept { return static_cast<T&&>(t); }

  template<typename T, typename D = std::default_delete<T>>
  class unique_ptr {
  public:
    // For working with std functions. But in the code I wont use it for simplicity
    using pointer = T*; 
    using element_type = T;
    using deleter_type = D;

  private:
    pointer ptr_{nullptr};
    [[no_unique_address]] deleter_type del_{};

  public:
    constexpr unique_ptr() noexcept = default;
    constexpr explicit unique_ptr(pointer raw) noexcept : ptr_{raw} {}
    
    // Perfected deleter forwarding constructors. Con esto puedo reemplazar ambas constructiones en la que 
    template <typename U>
    requires std::is_constructible_v<D, U&&>
    unique_ptr(pointer raw, U&& del) noexcept 
        : ptr_(raw), 
          del_(practice::forward<U>(del)) {}

    ~unique_ptr() { reset(); }

    unique_ptr(const unique_ptr&) = delete;
    unique_ptr& operator=(const unique_ptr&) = delete;

    // Fixed Move Constructor
    // Lo uso explícitamente para soportar instanciaciones donde D es un tipo de referencia, como unique_ptr<T, Deleter&>. 
    // Si usara move, forzaría un cast a rvalue, y no podría inicializar la nueva referencia lvalue, provocando un error de compilación. 
    //  Al pasar explícitamente deleter_type a forward, el colapso de referencias asegura que si D es un valor obtengo un rvalue (como move),
    //   pero si D es una referencia, conservo el lvalue. De hecho, así es exactamente como lo requiere el estándar de C++.

    // El uso de ocnditional move using forward, viene directo del c++ standard. ASi que es perfecto
    // "Sé que std::forward se enseña normalmente solo para Perfect Forwarding con tipos deducidos.
    // Sin embargo, lo uso aquí porque sigo al pie de la letra la especificación de la STL de C++ para unique_ptr. 
    // El estándar requiere que el deleter se mueva si es un tipo por valor, pero que se copie si el usuario instanció la clase con un deleter tipo referencia (D&). 
    // Usar std::forward<deleter_type> es el mecanismo idiomático que GCC y Clang para lograr este colapso condicional en el constructor de movimiento, y quise replicar ese comportamiento exacto."
    constexpr unique_ptr(unique_ptr&& other) noexcept 
        : ptr_{other.release()}, del_{move(other.del_)} {}

    // Fixed Move Assignment: Exception safe & sequential lifecycle 
    constexpr unique_ptr& operator=(unique_ptr&& other) noexcept {
        if (this != &other) [[likely]] {
            reset(other.release());
            del_ = move(other.del_);
        }
        return *this;
    }

    // converting constructor y asignment
    template<typename TT, typename DD>
    requires std::is_convertible_v<TT*,T*> && std::is_constructible_v<D, DD&&> 
    constexpr unique_ptr(unique_ptr<TT, DD>&& other) noexcept 
        : ptr_{other.release()}, del_{practice::forward<DD>(other.get_deleter())} {}

    // 
    template<typename TT, typename DD>
    requires std::is_convertible_v<TT*,T*> && std::is_assignable_v<D, DD&&> 
    constexpr unique_ptr& operator=(unique_ptr<TT,DD>&& other) noexcept {
      reset(other.release());
      del_ = practice::forward<DD>(other.get_deleter());
      return *this;
    }

    constexpr pointer release() noexcept {
        pointer temp = ptr_;
        ptr_ = nullptr;
        return temp;
    }

    constexpr void reset(pointer new_raw = nullptr) noexcept {
        pointer old_ptr = ptr_;
        ptr_ = new_raw;
        if (old_ptr) {
            del_(old_ptr); // Safe from self-destruction ordering issues
        }
    }

    void swap(unique_ptr & other) noexcept {
      std::swap(ptr_,other.ptr_);
      std::swap(del_,other.del_);

    }
    constexpr explicit operator bool() const noexcept { return ptr_ != nullptr; }
    constexpr pointer get() const noexcept { return ptr_; }
    constexpr deleter_type& get_deleter() noexcept { return del_; }
    constexpr const deleter_type& get_deleter() const noexcept { return del_; }

    constexpr std::add_lvalue_reference_t<T> operator*() const noexcept { return *ptr_; }
    constexpr pointer operator->() const noexcept { return ptr_; }
  };

  // Fixed Exception-Safe Factory
  template<typename T, typename ...Args>
  unique_ptr<T> make_unique(Args&& ...args) {
      return unique_ptr<T>(new T(practice::forward<Args>(args)...));
  }
}


