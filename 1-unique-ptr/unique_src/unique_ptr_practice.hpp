#pragma once
#include <memory>
#include <type_traits>
#include <utility>



namespace practice {

  template<typename T>
  std::remove_reference_t<T>&& move(T&& target) noexcept {
    return static_cast<std::remove_reference_t<T>&&>(target);
  }

  template<typename T>
  T&& forward(std::remove_reference_t<T>& target) noexcept {
    return static_cast<T&&>(target);
  }

  template<typename T>
  T&& forward(std::remove_reference_t<T>&& target) noexcept {
    static_assert(!std::is_lvalue_reference_v<T>);
    return static_cast<T&&>(target);
  }


  template<typename T,typename D = std::default_delete<T>>
  class unique_ptr {
    T * ptr_{nullptr};
    [[no_unique_address]] D del_{};
  public:
    // empty
    constexpr unique_ptr() noexcept = default;
    
    // raw 
    constexpr explicit unique_ptr(T * raw) noexcept : ptr_{raw},del_{} {}

    /// raw with deleter
    template<typename U>
    requires std::is_constructible_v<D,U&&>// std::is_constructible_v< TargetType, ArgumentType1, ArgumentType2, ... >
    constexpr unique_ptr(T * raw,U&& del) noexcept : ptr_{raw},del_{forward<U>(del)} {}

    // destructor
    constexpr ~unique_ptr() noexcept { // destructor always noexcept by default
      reset();
    }

    // delete copy
    unique_ptr(const unique_ptr& other) = delete;
    unique_ptr& operator=(const unique_ptr& other) = delete;

    // asignment to null
    constexpr unique_ptr& operator=(std::nullptr_t) noexcept {
      reset();
      return *this;
    }

    // Move cons
    constexpr unique_ptr(unique_ptr&& other) noexcept 
                  : ptr_{std::exchange(other.ptr_,nullptr)},
                    del_{practice::move(other.del_)} {}

    // move asignment
    constexpr unique_ptr& operator=(unique_ptr&& other) noexcept {
      if (this == &other) [[unlikely]] {
        return *this;
      }
      reset(other.release());
      del_ = practice::move(other.del_);
      return *this;
    }

    template<typename TT,typename DD>
    friend class unique_ptr;

    // converting constructor
    template<typename TT,typename DD>
        requires std::is_convertible_v<TT*,T*> && std::is_constructible_v<D,DD&&>
    unique_ptr(unique_ptr<TT,DD>&& other) noexcept :
        ptr_{std::exchange(other.ptr_,nullptr)},
        del_{practice::forward<DD>(other.del_)} {}
    

    // converting assignment
    template<typename TT, typename DD>
        requires std::is_convertible_v<TT*,T*> && std::is_assignable_v<D,DD&&>
    unique_ptr& operator=(unique_ptr<TT,DD>&& other) noexcept  {
      reset(other.release());
      del_ = practice::forward<DD>(other.del_);
      return *this;
    }


    constexpr T* operator->() const noexcept { return ptr_;}
    constexpr T& operator*()  const noexcept { return *ptr_;}
    constexpr explicit operator bool() const noexcept { return ptr_ != nullptr;}

    constexpr T * get() const noexcept { return ptr_;}

    constexpr D& get_deleter() noexcept {
      return del_;
    } 

    constexpr T * release() noexcept {
      T * to_return = ptr_;
      ptr_ = nullptr;
      return to_return;
    }

    constexpr void reset(T * raw = nullptr) noexcept {
      T * to_delete = ptr_;
      ptr_ = raw;
      if (to_delete) {
        del_(to_delete);
      }
    }

    constexpr void swap(unique_ptr & other) noexcept {
      std::swap(ptr_,other.ptr_);
      std::swap(del_,other.del_);
    }
  };

  template<typename T, typename ... Args>
  constexpr unique_ptr<T> make_unique(Args&& ... args) {
    return unique_ptr<T>(new T(practice::forward<Args>(args)...));
  }


}

// int main(){}