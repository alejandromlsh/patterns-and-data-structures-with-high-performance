#pragma once

// Forward declarations
class Circle;
class Rectangle;
class Triangle;

// Visitor interface

/*
// Visitors return their computed value rather than storing mutable state.
// This keeps operations stateless and makes visitor instances safely reusable.
*/
class ShapeVisitor {
 public:
  virtual ~ShapeVisitor() = default;

  virtual double visit(const Circle& circle) const = 0;
  virtual double visit(const Rectangle& rectangle) const = 0;
  virtual double visit(const Triangle& triangle) const = 0;
};

class AreaVisitor : public ShapeVisitor {
 public:
  [[nodiscard]] double visit(const Circle& circle) const override;

  [[nodiscard]] double visit(const Rectangle& rectangle) const override;

  [[nodiscard]] double visit(const Triangle& triangle) const override;
};

class PerimeterVisitor : public ShapeVisitor {
 public:
  [[nodiscard]] double visit(const Circle& circle) const override;

  [[nodiscard]] double visit(const Rectangle& rectangle) const override;

  [[nodiscard]] double visit(const Triangle& triangle) const override;
};
