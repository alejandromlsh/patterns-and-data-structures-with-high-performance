#include <string>
#include <iostream>
#include <format>
#include <memory>
#include <vector>

// Forward declaration
class Meat;
class Vegetables;
class Electronics;


// 1 Visitor Interface
class Visitor {
public:
  virtual ~Visitor() = default;

  virtual void visit(const Meat& meat) = 0;
  virtual void visit(const Vegetables& veg) = 0;
  virtual void visit(const Electronics& elec) = 0;


};




// Element interface
class Element {
public:
  virtual ~Element() = default;

  virtual void accept(Visitor& visitor) const = 0;
};

// Concrete elements
class Meat : public Element {
public:
  void accept(Visitor & visitor) const override {
    visitor.visit(*this);
  }
  double getWeight() const {return weight;}
  double getPrice() const {return pricePerKg;}

private:

  double weight = 1.2;
  double pricePerKg = 15.4;
};

class Vegetables : public Element {
public:
  void accept(Visitor & visitor) const override {
    visitor.visit(*this);
  }
  double getWeight() const {return weight;}
  double getPrice() const {return pricePerKg;}

private:
  double weight = 0.5;
  double pricePerKg = 2.4;
};

class Electronics : public Element {
public:
  void accept(Visitor& visitor) const override {
    visitor.visit(*this);
  }

  double getDiscount() const {
    return discount;
  }

  bool isThereOffer() const {
    return offer;
  }

  double getFlatPrice() const {
    return flat_price;
  }

private:  
  double discount = 0.2;
  bool offer = true;
  double flat_price = 100;

};


// IMPLEMENT CONCRETE VISITOR. This is the class that we may extend and modify
class Cashier : public Visitor {
private:
  double totalCartPrice{0.0};
public:
  void visit(const Meat& meat) override {
    double cost = meat.getWeight() * meat.getPrice();
    std::string res = std::format("Scanning Meat: ${:.2f}\n", cost);
    std::cout << res;
    totalCartPrice += cost;
  }
  void visit(const Vegetables& veg) override {
    double cost = veg.getWeight() * veg.getPrice();
    std::string res = std::format("Scanning Vegetables: ${:.2f}\n",cost);
    std::cout << res;
    totalCartPrice += cost;
  }
  void visit(const Electronics& electronic) override {
    bool any_offer = electronic.isThereOffer();
    double discount = any_offer ? electronic.getDiscount() : 1;
    double cost = discount * electronic.getFlatPrice();

    std::string res = std::format("Scanning Vegetables: ${:.2f}\n",cost);
    std::cout << res;
    totalCartPrice += cost;
  }

  double getTotalCartPrice() const {return totalCartPrice;}
};

int main() {
      // Setting up the shopping cart
    std::vector<std::unique_ptr<Element>> cart;
    cart.push_back(std::make_unique<Meat>());
    cart.push_back(std::make_unique<Vegetables>());
    cart.push_back(std::make_unique<Electronics>());

    // Creating the visitor
    Cashier cashier;

    // Double Dispatch mechanism at work
    for (const auto& item : cart) {
        item->accept(cashier);
    }

    std::cout << "---------------------------\n";
    std::string final_red = std::format("Total Checkout Bill: ${:.2f}\n", cashier.getTotalCartPrice());
    std::cout << final_red;


    return 0;
}

