# Changes

## Unreleased

- C++: a member function that returns a pointer or a reference has a box of its own; so do operators, destructors written outside
  their class, functions of a class in a class (`A::B::f`) and specialised templates. They were part of the text around them.
- C++: `A::f()`, `f<T>()`, `A::f<T>()` and `a.f<T>()` are calls. The first three were recorded as uses, the last not at all.
- C++: what stands before `::` counts. `X::f()` leads to the `f` that X has, `::f()` to no member, and neither is taken for a call of
  the function it stands in. Names of the standard library (`std::max`) lead nowhere: they led to a `max` of the project.
- C++: `::N::f()`, `x->Base::f()` and `x.template f<T>()` are calls. `&X::f`, and `X::Red` of an enum in X, lead to what X has: such a
  function could look unused. `E::None` leads to the enum E, not to another one with a `None`; the parameter T of a template, and `T::f`, to
  nothing of the project. `X::Type` leads to the type in the class X.
- C++: a template function right above another one, with no empty line between, has a box of its own. It was in the box of the one below.
- C++: `template <class T>` on a line of its own is in the box of what it stands above, and so is a comment above it. Removing the function
  left the line behind.
- C++: a header named `.h` is read as C++ if its own text is C++. All were read as C, and a class in one was in pieces.
- C++: a `static` function of a class is seen from other files. It was taken for private to its own, as a `static` function of C is.
- C++: a function written outside its class (`int X::f() {}`) is known to be X's. `X::f()` leads to it and not to another class's `f`, and
  what X has is found from inside it: a type, a value or a function of X led nowhere, or to another one of that name.
- C++: a local variable that is a reference, or comes from `auto [x, y]`, `for (auto &x : list)` or `if (int x = f())`, is known as one. Its name
  led to a function of that name. A local ends with its block; it counted to the end of the function.
- Renaming a function from the map could report success and leave broken code; it is refused now, with the reason. A C++ function written
  outside its class (`int X::f() {}`) was renamed without its declaration in the class. And of several functions of one name in one
  class or file (overloads), one was renamed, and calls that meant another with it, or none. Overloads right below each other are still
  renamed together.
- Renaming a function that calls itself, or a type that names itself (`struct node *next`), left that name as it was and reported success. It is
  renamed too. Where it isn't known whether the same function is meant (`self.left.depth()` in `depth`), it stays, and the message names its line.
- C++: of two enums of one name (`Meta::Kind` and `Other::Kind`), `Other::Kind::None` leads to the one it names. A value of an `enum class` is no
  name by itself, so a class called the same is found: in kakoune, 793 mentions of its class `String` led nowhere.
- `x.name` is no local variable, whatever is called `name` there: in `w = c.w()` the call wasn't seen. In Go and Rust that is so for
  calls only. As in every language, renaming a method may take along a call of another type's method with the same name; in Go
  and Rust now also beside such a local. Build afterwards; undo takes the rename back.
- C++: `x.begin()`, `x.size()`, `s.c_str()` and other names that every container of the standard library has lead to a class of the project
  only from inside that class, or from a function that names it. In ninja, 180 calls of `std::string`'s `c_str` led to a class of a test.
- C: `#include <a/b.h>` leads to the project's own header, and a function or a macro in it is found: only `#include "a/b.h"` did. If several
  headers could be meant and the folders don't say which, it leads nowhere. So it is for C++ now, where the nearest one was taken.
- C and C++: a name leads to a macro only if the file includes the one with its `#define`, or if an include isn't found and it can't be told.
  In redis, calls of the C library's `read` and `strcasecmp` led to macros of other parts of the project.

## 0.11.0

- The part of lopan that reads a folder of code is a program of its own, in its own repository. Up to lopan 0.10.1 it was
  part of lopan. What changed until then, and what is new in 0.11.0, is in
  [lopan's changelog](https://github.com/ailrk/lopan/blob/master/CHANGELOG.md).
