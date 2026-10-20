#include <variant>
#include <format>
#include <vector>
#include <iostream>


// 1 Independent Decoupled Data structures
struct Meat {
  double weight_kg{1.2};
  double price_per_kg{15.4};
};

struct Vegetables {
  double weight_kg{0.6};
  double price_per_kg{1.4};
};

struct Electronic {
  double flat_price{300};
  bool discounted{false};
  double discount{0.15};
};

// 2 Define bounded set of types (the Variant)
using CartItem = std::variant<Meat,Vegetables,Electronic>;

// 3 Overloaded Helper Pattern
template<typename ...Ts>
struct Overloaded : Ts... {
  using Ts::operator()...;
  //   In C++, if a derived class inherits from multiple base classes,
  //   and more than one base class defines a function with the same name (in this case, operator()),
  //   the compiler gets confused.

  // using keyword pulls a base class method into the scope of the derived class.

  // you tell the compiler: "Take the operator() 
  // from every single base class and bring them all
  // into the current Overloaded scope together.
};

// 4 Concrete Visitor that overloads the operator()
class CashierVisitor {
private:
  double total_cart_price{0.0};
public:
  void operator()(const Meat& meat) {
    const double cost = meat.weight_kg * meat.price_per_kg;
    std::string res = std::format("Scanning Meat: ${:.2f}\n", cost);
    std::cout << res;
    total_cart_price += cost;
  }

  void operator()(const Vegetables& veg) {
    const double cost = veg.weight_kg * veg.price_per_kg;
    std::string res = std::format("Scanning Vegetables: ${:.2f}\n", cost);
    std::cout << res;
    total_cart_price += cost;
  }

  void operator()(const Electronic& elec) {
    const double cost = elec.discounted ? elec.flat_price * elec.discount : elec.flat_price;
    std::string res = std::format("Scanning Electronic: ${:.2f}\n", cost);
    std::cout << res;
    total_cart_price += cost;
  }
  [[nodiscard]] double get_total() const noexcept {return total_cart_price;}
};

int main() {
    // Crucial HFT Optimization: Contiguous memory storage. No pointers, no heap fragmentation.
    std::vector<CartItem> cart;
    cart.reserve(3); // Avoid reallocations
    
    // Objects are stored directly in the vector as value types
    cart.emplace_back(Meat{});
    cart.emplace_back(Vegetables{});
    cart.emplace_back(Electronic{});

    // Approach A: Using the stateful class visitor (Best for complex logic)
    CashierVisitor cashier;
    for (const auto& item : cart) {
        std::visit(cashier, item); // Compile-time dispatch
    }

    std::cout << std::format("---------------------------\nTotal Cart Bill: ${:.2f}\n\n", cashier.get_total());

    // Approach B: Inline Lambda Visitor (Highly prized for quick, stateless local operations)
    std::cout << "--- Quick Inventory Count via Inline Overloads ---\n";
    size_t electronics_count = 0;

    for (const auto& item : cart) {
        std::visit(Overloaded{
            [](const Meat&) { std::cout << "Item is Meat\n"; },
            [](const Vegetables&) { std::cout << "Item is a Vegetable\n"; },
            [&electronics_count](const Electronic&) { 
                std::cout << "Item is Electronics\n"; 
                ++electronics_count; 
            }
        }, item);
    }
    
    std::cout << std::format("Total Electronics found: {}\n", electronics_count);

    return 0;
}