#pragma once


// NOTA INYECTED CLASS NAME. INSIDE THE TEMPLATED CLASS 
// NO n ecesito escribir unique_ptr<Type>, con unique_ptr basta

namespace mine {
  
  // This class use Early Empty Base Class Optimization
  template <typename Type>
  struct default_delete {

    // Necesito los constructores para los usos polimorficos del unique_ptr,
    // sin ello el default_delete falla porque es default_delete<Base> y otro default_delete<Derived>
    
    // 1. A normal default constructor
    constexpr default_delete() noexcept = default;

    // 2. A converting template constructor to allow Upcasting!
    // This allows default_delete<Base> to be constructed from default_delete<Derived>
    template <typename U>
    default_delete(const default_delete<U>&) noexcept {
        // We don't actually need to do anything because the struct is empty!
    }

    void operator()(Type * ptr) const noexcept {
      static_assert(sizeof(Type) > 0,"Cannot delete incomplete types");
      delete ptr;
    }
  };
  // we could create a different callable object
  template<typename Type>
  void my_delete_function(Type * p) {
    delete p;
  } 
  
  template<typename Type, typename CustomDeleter=default_delete<Type>>
  class unique_ptr  {
  private:
    [[no_unique_address]] CustomDeleter deleter_;
    Type * ptr_;

  public:
    // Noe: deleter_{} (Uniform Initialization call the default constructor, same as () but preferred in modern c++. Prevent narrowing conversions
    // and also prevent the most vexing parse. Where compiler confuse a variable initilization with a function declaration.
    constexpr unique_ptr() noexcept : deleter_{}, ptr_{nullptr}{} // this is constexpr since it can be initializr in compile time
    // NOTA: noexcept ayuda al compilador a eliminar codigo que normalmente insertaria

    // raw ptr constructor + default constructor fo rCustomDeleter
    explicit unique_ptr(Type * raw) noexcept : deleter_{}, ptr_{raw} {} // explcit prevent compiler of performing implicit conversions
            // sin explicit, una function que tome como argumento un unqieu_ptr y por error reciba un raw lo podria convertir implicitamente a unique usando este constructor
            // siendo explicit obliga a que si se quiere ahcer eso, se marque

    // This is necessary when passing a existing Functor or a existing function pointer variable. L value
    unique_ptr(Type * raw, const CustomDeleter & deleter) noexcept : deleter_{deleter},ptr_{raw} {}

    // This is necessary when passing a temporary lambda or moving the deleter
    unique_ptr(Type *raw, CustomDeleter && deleter) noexcept : deleter_{std::move(deleter)},ptr_{raw} {}

    unique_ptr(const unique_ptr& other) = delete;
    unique_ptr& operator=(const unique_ptr& other) = delete;

    ~unique_ptr() {
      if (ptr_) {
        deleter_(ptr_); // This operator is choosn because all Callable Objects(function pointers, lambas, Functors) have it defined
      }
    }

    // Move constructor
    unique_ptr(unique_ptr<Type> && other) noexcept : deleter_{std::move(other.deleter_)}, ptr_{other.ptr_} {
      other.ptr_ = nullptr;
    }

    // Move assignment operator
    unique_ptr & operator=(unique_ptr<Type>&& other) noexcept {
      if (this != &other) {
        reset(other.ptr_); // this delete our current pointer deallocating it
        deleter_ = std::move(other.deleter_);
        other.ptr_ = nullptr;
      }
      return *this;
    }
    // Assign nullptr operator. Copy assignment specifically for only nullptrs
    unique_ptr& operator=(std::nullptr_t) noexcept {
      reset(); // Resetting with no arguments defaults to nullptr, deleting the old pointer
      return *this;
    }

    // Polimorphic behaviour
    template<typename U,typename E>
    friend class unique_ptr;

    // polimorphic constructor
    template<typename U,typename E>
    unique_ptr(unique_ptr<U,E>&& other) : deleter_{std::move(other.deleter_)}, ptr_{other.ptr_} {
      other.ptr_ = nullptr;
    }

    // observers
    Type * get() const noexcept {return ptr_;}
    Type & operator*() const {return *ptr_;} 
    // no tiene noexcept para que se comporte igual que un puntero raw en una situacion como
    // int *p = nullptr;
    // int x = *p; // undefined but probably seg fault

    Type * operator->() const noexcept {return ptr_;}; 
    // Rule: solo con -> operator, si devuelve un ptr, el compilador aplica un segundo -> 
    // y dereferencia lo que apunte. Por eso parece que deberia haber un segundo -> pero no es necesario.
    // lo mismo aplica a los iteradores

    explicit operator bool() const noexcept {return ptr_ != nullptr;}
    // esto ultimo es el operador que usamos cuando hacemos if (ptr) {...} para comprobar un puntero contra nullptr
  
    void reset(Type * new_ptr = nullptr)  noexcept {
      // save old. protect against reasignation
      Type * old_ptr = ptr_;

      // take ownership of the new
      ptr_ = new_ptr;

      // delete old if exists
      if (old_ptr) {
        deleter_(old_ptr);
      }
    }
    
    Type * release() noexcept {
      Type * to_return = ptr_;
      ptr_ = nullptr;
      return to_return;
    }

    // Inside class template we do not need to specified types of the class again
    void swap(unique_ptr& other) noexcept{
      std::swap(ptr_,other.ptr_);
      std::swap(deleter_,other.deleter_);
    }

  };

}

void example() {
  mine::unique_ptr<int,void(*)(int*)> ptr_with_function_ptr_deleter(new int(43),mine::my_delete_function<int>);
}