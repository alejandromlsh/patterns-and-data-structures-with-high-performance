#include "visitor.hpp"

#include <cmath>
#include <numbers>

#include "shapes.hpp"

namespace {
// Keeps the circle-area expression readable.
constexpr double square(double x) noexcept { return x * x; }
}  // namespace

double AreaVisitor::visit(const Circle& circle) const {
  return std::numbers::pi * square(circle.radius());
}

double AreaVisitor::visit(const Rectangle& rectangle) const {
  return rectangle.width() * rectangle.height();
}

double AreaVisitor::visit(const Triangle& triangle) const {
  // Heron's formula expressed in terms of the three side lengths.
  const double a = triangle.side_a();
  const double b = triangle.side_b();
  const double c = triangle.side_c();

  double semi_perimeter = (a + b + c) / 2.0;

  return std::sqrt(semi_perimeter * (semi_perimeter - a) * (semi_perimeter - b) *
                   (semi_perimeter - c));
}

double PerimeterVisitor::visit(const Circle& circle) const {
  return 2.0 * std::numbers::pi * circle.radius();
}
double PerimeterVisitor::visit(const Rectangle& rectangle) const {
  return 2.0 * (rectangle.width() + rectangle.height());
}

double PerimeterVisitor::visit(const Triangle& triangle) const {
  return triangle.side_a() + triangle.side_b() + triangle.side_c();
}
