#pragma once

namespace practice {

  // template<typename T>
  // std::remove_reference_t<T>&& move(T&& target) {
  //   return static_cast<std::remove_reference_t<T>&&>(target);
  // }

  // template<typename T>
  // T && forward(std::remove_reference_t<T>& target) {
  //   return static_cast<T&&>(target);
  // }

  // template<typename T>
  // T&& forward(std::remove_reference_t<T>&& target) {
  //   static_assert(std::is_lvalue_reference_v<T>,"should not be l value reference here");
  //   return static_cast<T&&>(target);
  // }
    
  
}







