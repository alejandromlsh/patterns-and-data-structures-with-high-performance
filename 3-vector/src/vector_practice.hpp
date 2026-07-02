#pragma once

#include <memory>
#include <utility>
#include <type_traits>
#include <vector>

namespace practice {
template<typename T, typename Allocator = std::allocator<T>>
class vector {
public:
  using size_type = std::size_t;
  using alloc_traits = std::allocator_traits<Allocator>;
  using value_type = T;

  vector() noexcept = default;

  // contruct n default objects
  vector(size_type n) : size_{0}, capacity_{n} {
    data_ = alloc_traits::allocate(alloc_,capacity_);
    try {
      for (;size_ < n;++size_) {
        alloc_traits::construct(alloc_,data_ + size_); //default construct
      }
    } catch (...) {
      clear();
      alloc_traits::deallocate(alloc_,data_,capacity_);
      throw;
    }
  }

  // rule of 5
  vector(const vector& other) : size_{other.size_}, capacity_{other.capacity_} {
    // copy allocator
    alloc_ = alloc_traits::select_on_container_copy_construction(other.alloc_);
    // allocate data
    data_ = alloc_traits::allocate(alloc_,capacity_);
    // copy data
    size_type i = 0;
    try {
      for(; i < size_;++i) {
        alloc_traits::construct(alloc_, data_ + i,other.data_[i]);
      }
    } catch (...) {
      while (i > 0) {
        alloc_traits::destroy(alloc_,data_ + --i);
      }
      alloc_traits::deallocate(alloc_,data_,capacity_);
      throw;
    }
  }

  vector(vector&& other) noexcept :
      size_{std::exchange(other.size_,0)},
      capacity_{std::exchange(other.capacity_,0)},
      data_{std::exchange(other.data_,nullptr)},
      alloc_{std::move(other.alloc_)} {}

  // for simplicity we will use the copy and swap idiom. In production you wouldnt want to do this, since you do not want to copy huge vectors around. But the good solutions are very long
  vector& operator=(const vector& other) {
    if (this == &other) {
      return *this;
    }
    vector tmp{other};
    swap(tmp);
    return *this;
  }

  // here we are assuming that the alloc_ is of a compatible type and can be moves
  vector& operator=(vector&& other) {
    if (this == &other) return *this;

    clear();
    if(data_) alloc_traits::deallocate(alloc_,data_,capacity_);

    size_ = std::exchange(other.size_,0);
    capacity_ = std::exchange(other.capacity_,0);
    data_ = std::exchange(other.data_,nullptr);
    alloc_ = std::move(other.alloc_);
    return *this;
  }

  ~vector() {
    clear();
    if (data_) {
      alloc_traits::deallocate(alloc_,data_,capacity_);
    }
  }


  

  ///////////////// modifiers

  // emplace_back
  template<typename ...Args>
  T& emplace_back(Args&& ...args) {
    if (size_ == capacity_) {
      // reallocate(capacity_ == 0 ? 1 : 2 * capacity_);// NO REALLOCATE. WHAT IF vector.emplace_bacj(v[0])
      size_type new_capacity = capacity_ == 0 ? 1 : 2 * capacity_;
      T * new_data = alloc_traits::allocate(alloc_,new_capacity);

      /////// CONSTRUCT only the ELEMENT TO INSERT in the new data
      try {
        alloc_traits::construct(alloc_,new_data + size_,std::forward<Args>(args) ...);
      } catch (...) {
        alloc_traits::destroy(alloc_,data_ + size_);
        throw;
      }

      ///////// NOW safely transfer the rest of the elements
      try {
        if constexpr (std::is_nothrow_move_constructible_v<T> || !std::is_copy_constructible_v<T>) { // is nothrow move constructible o no es copy constructivle at all
          std::uninitialized_move(data_,data_ + size_,new_data); // this moves the elements, and if throws, destroy what it has moved
        } else {
          std::uninitialized_copy(data_,data_ + size_,new_data);
        }
      } catch (...) {
        // If a copy throws midway, uninitialized_copy cleans up the partially copied elements automatically.
        // so we do not have to manually destoy anything done by it
        // however we still have to destroy the ELEMENT to insert that we inserted manually.
        alloc_traits::destroy(alloc_,new_data + size_);
        alloc_traits::deallocate(alloc_,new_data,new_capacity);
        throw;
      }

      // 3. Destroy old elements since they have been safely transferred
      // std::destroy(data_, data_ + size_); ///////// This OPtion while great, could be problematic working with a very specific custom allocator
      destroy_range(data_,data_ + size_);
      if (data_) alloc_traits::deallocate(alloc_,data_,capacity_);
      data_ = new_data;
      capacity_ = new_capacity;
      
      return data_[size_++];
    }

    // FAST PATH
    alloc_traits::construct(alloc_,data_ + size_,std::forward<Args>(args)...);
    return data_[size_++];

  }

  // push_back
  void push_back(const T& item) {
    emplace_back(item);
  }

  //push_back
  void push_back(T&& item) {
    emplace_back(std::move(item));
  }

  // pop_back
  void pop_back() {
    alloc_traits::destroy(alloc_,data_ + --size_);
  }


  void clear() {
    while (size_ > 0) {
      alloc_traits::destroy(alloc_,data_ + --size_);
    }
  }
  void swap(vector& other) {
    std::swap(size_,other.size_);
    std::swap(capacity_,other.capacity_);
    std::swap(data_,other.data_);
    std::swap(alloc_,other.alloc_);
  }


  //////////// capacity
  void reserve(size_type new_capacity) {
    if (new_capacity > capacity_) {
      reallocate(new_capacity);
    }

  }

  void resize(size_type new_size) {
    if ( new_size < size_) {
      while(size_ > new_size) {
        alloc_traits::destroy(alloc_,data_ + --size_);
      }
    } else if (new_size > size_) {
      reserve(new_size);
      size_type i = size_;
      try {
        for(;i < new_size;++i) {
          alloc_traits::construct(alloc_,data_ + i); // try default construct until new size
        }
      } catch (...) {
        while(i > size_) {
          alloc_traits::destroy(alloc_,data_ + --i);
        }
        throw;
      }
      size_ = i;
    }
  }

  // operadores
  T& operator[](size_type i) {return data_[i];}
  const T& operator[](size_type i)  const {return data_[i];}
  T * begin() const noexcept {return data_;}
  T * end() const noexcept {return data_ + size_;}
  size_type size() const noexcept {return size_;}
  size_type capacity() const noexcept {return capacity_;}




private:
  size_type size_{0};
  size_type capacity_{0};
  T * data_{nullptr};
  [[no_unique_address]] Allocator alloc_;

  void reallocate(size_type new_capacity) {
    T * new_data = alloc_traits::allocate(alloc_,new_capacity);
    size_type i = 0;
    try {
      for (;i < size_;++i) {
        alloc_traits::construct(alloc_,new_data + i,std::move_if_noexcept(data_[i]));
      }
    } catch (...) {
      while ( i > 0) {
        alloc_traits::destroy(alloc_,new_data + --i);
      }
      alloc_traits::deallocate(alloc_,new_data,new_capacity);
      throw;
    }
    clear();
    if (data_) {
      alloc_traits::deallocate(alloc_,data_,capacity_);
    }
    data_ = new_data;
    capacity_ = new_capacity;
    size_ = i;
  }


  void destroy_range(T * first, T* last) {
    for(;first != last;++first) {
      alloc_traits::destroy(alloc_,first);
    }
  }

};
}