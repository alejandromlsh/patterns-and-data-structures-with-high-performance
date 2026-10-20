#include <format>
#include <iostream>
#include <stdexcept>
#include <string>

// Forward declaration
class ShapeVisitor;

class Shape {
 public:
  virtual ~Shape() = default;
  [[nodiscard]] virtual double accept(const ShapeVisitor& visitor) const = 0;
};

class Circle final : public Shape {
  double radius_;

 public:
  explicit Circle(double r) : radius_{r} {
    if (radius_ <= 0.0) {
      throw std::invalid_argument("Circle radius  must be positive");
    }
  }

  [[nodiscard]] double accept(const ShapeVisitor& visitor) const override;

  [[nodiscard]] double radius() const noexcept { return radius_; }
};

class Rectangle final : public Shape {
  double width_;
  double height_;

 public:
  explicit Rectangle(double width, double height) : width_{width}, height_{height} {
    if (width_ <= 0.0 || height_ <= 0.0) {
      throw std::invalid_argument("Rectangle sides must be positive");
    }
  }
  [[nodiscard]] double accept(const ShapeVisitor& visitor) const override;
  [[nodiscard]] double width() const noexcept { return width_; }
  [[nodiscard]] double height() const noexcept { return height_; }
};

// Three side lengths completely define a triangle for area and perimeter.
// A base and its corresponding height determine area, but not perimeter.
class Triangle final : public Shape {
  double side_a_;
  double side_b_;
  double side_c_;

 public:
  explicit Triangle(double side_a, double side_b, double side_c)
      : side_a_{side_a}, side_b_{side_b}, side_c_{side_c} {
    if (side_a_ <= 0.0 || side_b_ <= 0.0 || side_c_ <= 0) {
      throw std::invalid_argument("Triangle sides must be positive");
    }

    if (side_a_ + side_b_ <= side_c_ || side_a_ + side_c_ <= side_b_ ||
        side_b_ + side_c_ <= side_a_) {
      throw std::invalid_argument("Triangle sides must satisfy the triangle inequality");
    }
  }
  [[nodiscard]] double accept(const ShapeVisitor& visitor) const override;
  [[nodiscard]] double side_a() const noexcept { return side_a_; }
  [[nodiscard]] double side_b() const noexcept { return side_b_; }
  [[nodiscard]] double side_c() const noexcept { return side_c_; }
};
