# Shape Visitor

A small C++ console application demonstrating the classic object-oriented **Visitor pattern** over a `Shape` hierarchy.

The project implements:

- `Shape`: abstract base class
- `Circle`, `Rectangle`, and `Triangle`: concrete shapes
- `AreaVisitor`: computes each shape's area
- `PerimeterVisitor`: computes each shape's perimeter
- A console demo that stores shapes polymorphically and applies visitors
- A dependency-free test executable registered with CMake/CTest

## Requirements

- CMake 3.15 or newer
- Tested with GCC 14

The project uses C++23 and `std::format`. It has been tested in GCC14 but according to documentation GCC13 would work as well.

## Build and run

From the repository root:

```bash
cmake -S . -B build -DCMAKE_CXX_COMPILER=g++-14
cmake --build build
./build/shape_visitor_demo
```

Run the tests:

```bash
cd build
ctest
```

For test failure output:

```bash
ctest --output-on-failure
```

## Design

### Shape model

`Shape` is an abstract interface with a virtual `accept` method. The concrete shapes are immutable after construction and validate their dimensions in their constructors:

- Circle radius must be positive
- Rectangle width and height must be positive
- Triangle side lengths must be positive and satisfy the strict triangle inequality

A triangle is represented by its three side lengths rather than a base and perpendicular height. Base and height are sufficient for the original area-only requirement, but they do not determine the other two sides and therefore cannot support perimeter calculation.

Three side lengths provide a complete side-length representation of a non-degenerate triangle. They support:

- Perimeter as `a + b + c`
- Area through Heron's formula

This makes `PerimeterVisitor` a meaningful extension without storing redundant or potentially inconsistent geometric data.

### Visitor and double dispatch

The `ShapeVisitor` interface has one `visit` overload for each concrete shape:

```cpp
virtual double visit(const Circle&) const = 0;
virtual double visit(const Rectangle&) const = 0;
virtual double visit(const Triangle&) const = 0;
```

Each concrete shape implements `accept` in the same form:

```cpp
double Circle::accept(const ShapeVisitor& visitor) const {
    return visitor.visit(*this);
}
```

This is double dispatch:

1. Calling `shape.accept(visitor)` through a `Shape` reference or pointer uses virtual dispatch to select the concrete `accept` implementation, for example `Circle::accept`.
2. Inside `Circle::accept`, `*this` is a `const Circle&`, so the `visit(const Circle&)` overload is selected.
3. Virtual dispatch on the visitor invokes the matching concrete operation, for example `AreaVisitor::visit(const Circle&)`.

The design keeps shape data and visitor operations separate.

### Extensibility

The Visitor pattern is useful when the shape hierarchy is relatively stable but new operations are expected.

`PerimeterVisitor` demonstrates this extension point: it was added without changing `Shape`, `Circle`, `Rectangle`, or `Triangle`. A future operation can be added by implementing another `ShapeVisitor`.

The trade-off is intentional: adding a new concrete shape requires adding a corresponding `visit` overload to `ShapeVisitor` and implementing it in every existing visitor. The compiler then identifies every operation that needs a policy for the new type.

## Testing

Tests are implemented as a small, dependency-free executable and run with CTest. CTest runs the executable and marks the test as passed when it returns exit code `0`.

The tests cover:

- Area calculations for circle, rectangle, and triangle
- Perimeter calculations for circle, rectangle, and triangle
- Dispatch through a `Shape` reference, verifying the polymorphic `accept` path
- Rejection of invalid dimensions
- Rejection of degenerate and impossible triangles


No external test framework is used because the test scope is small. This keeps the project straightforward to configure and build on a clean environment while still providing clear failure diagnostics and CTest integration.