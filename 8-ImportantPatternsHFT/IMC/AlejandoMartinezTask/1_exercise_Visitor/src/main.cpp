#include <format>
#include <iostream>
#include <memory>
#include <vector>

#include "shapes.hpp"
#include "visitor.hpp"

int main() {
  AreaVisitor area_visitor;
  PerimeterVisitor perimeter_visitor;

  std::vector<std::unique_ptr<Shape>> shapes;
  shapes.reserve(3);

  shapes.emplace_back(std::make_unique<Rectangle>(3.1, 4.3));
  shapes.emplace_back(std::make_unique<Circle>(4.4));
  shapes.emplace_back(std::make_unique<Triangle>(2.1, 3.1, 4.2));

  for (const auto& shape : shapes) {
    std::cout << std::format("Area: {:.2f}\nPerimeter: {:.2f}\n\n", shape->accept(area_visitor),
                             shape->accept(perimeter_visitor));
  }
}