#include "shapes.hpp"

#include "visitor.hpp"

double Circle::accept(const ShapeVisitor& visitor) const { return visitor.visit(*this); }

double Rectangle::accept(const ShapeVisitor& visitor) const { return visitor.visit(*this); }

double Triangle::accept(const ShapeVisitor& visitor) const { return visitor.visit(*this); }