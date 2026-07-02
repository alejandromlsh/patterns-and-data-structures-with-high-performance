#include <iostream>
#include <utility>

// Target functions to observe which overload is called
void target_function(int& x) {
    std::cout << "Called with Lvalue Reference\n";
}

void target_function(int&& x) {
    std::cout << "Called with Rvalue Reference\n";
}

// Wrapper function using a universal reference
template <typename T>
void wrapper(T&& arg) {
    // std::forward restores the original type category based on T
    target_function(std::forward<T>(arg));
}

int main() {
    int lvalue_var = 10;

    std::cout << "Passing lvalue:\n";
    wrapper(lvalue_var); 

    std::cout << "\nPassing rvalue:\n";
    wrapper(42);         
}

// Case 1: Passing the Lvalue (lvalue_var)
// 1 - Deduction: You pass lvalue_var (an lvalue int) into wrapper(T&& arg).
// 2- Template Rule: When passing an lvalue to a universal reference, T is deduced as an lvalue reference: T = int&.
// 3 - Collapsing: The argument type T&& becomes int& &&. Under C++ reference collapsing rules, this simplifies to int&.
// 4 - Forwarding: Inside the wrapper, std::forward<T>(arg) becomes std::forward<int&>(arg).
// 5 - the Cast: std::forward<int&> casts arg to int& &&, which collapses to int&.
// 6 - Result: target_function receives an lvalue reference and prints "Called with Lvalue Reference".

// Case 2: Passing the Rvalue (42)
// 1 - Deduction: You pass 42 (an rvalue int) into wrapper(T&& arg).
// 2 - Template Rule: When passing an rvalue to a universal reference, T is deduced as the plain type: T = int.
// 3 - Collapsing: The argument type T&& becomes int&& (no collapsing needed).
