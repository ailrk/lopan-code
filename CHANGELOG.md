# Changes

## Unreleased

- C++: a member function that returns a pointer or a reference has a box of its own; so do operators, destructors written outside
  their class, functions of a class in a class (`A::B::f`) and specialised templates. They were part of the text around them.

## 0.11.0

- The part of lopan that reads a folder of code is a program of its own, in its own repository. Up to lopan 0.10.1 it was
  part of lopan. What changed until then, and what is new in 0.11.0, is in
  [lopan's changelog](https://github.com/ailrk/lopan/blob/master/CHANGELOG.md).
