#include <cmath>
#include <exception>
#include <format>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "shapes.hpp"
#include "visitor.hpp"

namespace {

int failures = 0;

void expect_near(double actual, double expected, std::string_view test_name,
                 double tolerance = 1e-12) {
  if (std::abs(actual - expected) <= tolerance) {
    return;
  }

  ++failures;

  std::cerr << std::format(
      "FAILED: {}\n"
      "  expected: {}\n"
      "  actual:   {}\n",
      test_name, expected, actual);
}

template <typename Operation>
void expect_invalid_argument(Operation&& operation, std::string_view test_name) {
  try {
    std::forward<Operation>(operation)();

    ++failures;
    std::cerr << std::format(
        "FAILED: {}\n"
        "  expected std::invalid_argument\n",
        test_name);
  } catch (const std::invalid_argument&) {
    // Expected exception: test passes.
  } catch (const std::exception& exception) {
    ++failures;
    std::cerr << std::format(
        "FAILED: {}\n"
        "  expected std::invalid_argument\n"
        "  actual exception: {}\n",
        test_name, exception.what());
  } catch (...) {
    ++failures;
    std::cerr << std::format(
        "FAILED: {}\n"
        "  expected std::invalid_argument\n"
        "  actual exception: unknown\n",
        test_name);
  }
}

void test_circle_area() {
  double radius = 2.0;
  double area = radius * radius * std::numbers::pi;

  const Circle circle{radius};
  AreaVisitor visitor;

  std::string name = std::format("{:.2f} radius circle area", radius);

  expect_near(circle.accept(visitor), area, name);
}

void test_rectangle_area() {
  double width = 3.0;
  double height = 4.0;
  double area = width * height;

  const Rectangle rectangle{width, height};
  AreaVisitor visitor;

  std::string name = std::format("{:.2f},{:.2f} sides rectangle area", width, height);

  expect_near(rectangle.accept(visitor), area, name);
}

void test_triangle_area() {
  double a = 3.0;
  double b = 4.0;
  double c = 5.0;

  double semi_perimeter = (a + b + c) / 2.0;

  double area = std::sqrt(semi_perimeter * (semi_perimeter - a) * (semi_perimeter - b) *
                          (semi_perimeter - c));

  const Triangle triangle{a, b, c};
  AreaVisitor visitor;

  std::string name = std::format("{:.2f},{:.2f},{:.2f} sides triangle area", a, b, c);

  expect_near(triangle.accept(visitor), area, name);
}
void test_circle_perimeter() {
  double radius = 2.0;
  const Circle circle{radius};
  double perimeter = 2 * radius * std::numbers::pi;
  PerimeterVisitor visitor;

  std::string name = std::format("{:.2f} radius circle perimeter", radius);

  expect_near(circle.accept(visitor), perimeter, name);
}

void test_rectangle_perimeter() {
  double width = 3.1;
  double height = 4.1;
  double perimeter = 2 * (width + height);

  const Rectangle rectangle{width, height};
  PerimeterVisitor visitor;

  std::string name = std::format("{:.2f},{:.2f} sides rectangle perimeter", width, height);

  expect_near(rectangle.accept(visitor), perimeter, name);
}

void test_triangle_perimeter() {
  double a = 3.0;
  double b = 4.0;
  double c = 5.0;
  double perimeter = a + b + c;

  const Triangle triangle{a, b, c};
  PerimeterVisitor visitor;

  std::string name = std::format("{:.2f},{:.2f},{:.2f} sides triangle perimeter", a, b, c);

  expect_near(triangle.accept(visitor), perimeter, name);
}

void test_circle_area_known_value() {
    const Circle circle{1.0};
    const AreaVisitor visitor;
    expect_near(
        circle.accept(visitor),
        std::numbers::pi,
        "Unit circle area equals pi");
}

void test_triangle_area_known_value() {
    const Triangle triangle{3.0, 4.0, 5.0};
    const AreaVisitor visitor;

    expect_near(
        triangle.accept(visitor),
        6.0,
        "3-4-5 triangle area equals 6");
}

void test_polymorphic_dispatch() {
  const Circle circle{3.0};
  const Shape& shape = circle;
  AreaVisitor visitor;

  expect_near(shape.accept(visitor), 9.0 * std::numbers::pi,
              "Area computed through Shape reference");
}

void test_invalid_dimensions() {
  expect_invalid_argument([] { [[maybe_unused]] Circle circle{0.0}; },
                          "Circle rejects zero radius");

  expect_invalid_argument([] { [[maybe_unused]] Rectangle rectangle{-1.0, 2.0}; },
                          "Rectangle rejects negative width");

  expect_invalid_argument([] { [[maybe_unused]] Triangle triangle{1.0, 2.2, 0.0}; },
                          "Triangle rejects zero side length");
}

void test_triangle_rejects_invalid_side_combination() {
  expect_invalid_argument([] { [[maybe_unused]] Triangle triangle{1.0, 2.0, 3.0}; },
                          "Triangle rejects degenerate sides");

  expect_invalid_argument([] { [[maybe_unused]] Triangle triangle{1.0, 2.0, 4.0}; },
                          "Triangle rejects impossible sides");
}

}  // namespace

int main() {
  test_circle_area();
  test_rectangle_area();
  test_triangle_area();

  test_circle_perimeter();
  test_rectangle_perimeter();
  test_triangle_perimeter();

  test_circle_area_known_value();
  test_triangle_area_known_value();

  test_polymorphic_dispatch();
  test_invalid_dimensions();
  test_triangle_rejects_invalid_side_combination();

  if (failures == 0) {
    std::cout << "All tests passed\n";
    return 0;
  }

  std::cerr << failures << " test(s) failed\n";
  return 1;
}