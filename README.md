# lopan-code

Maps of code, for [lopan](https://github.com/ailrk/lopan/): the files of a project, what is defined in them, and what
calls, uses and imports what.

**Get lopan:** it brings lopan-code along and starts it by itself. [What it shows, and the languages](https://ailrk.github.io/lopan-code/).

- Changes you haven't committed, in the code.
- Move, rename and remove from the map; undo puts every byte back. Types aren't known: renaming a method may take along a call
  of another type's method with the same name, so build afterwards.
- Layers from git: churn, age, owner.

No compiler is asked: names are matched, and some of that is [guessing](https://ailrk.github.io/lopan-code/#guess).

## By hand

```
lopan-code scan DIR      the map of DIR as text: what is defined in it, and what uses what
lopan-code serve         answers questions on stdin, as lopan asks them
lopan-code --help
```

What is inside a file comes from a program for its language. `lopan-ts`, which is built here too, reads some thirty of them with
tree-sitter. How to teach it another: [docs/frontends.md](docs/frontends.md).

## Building

With [nix](https://nixos.org/): `nix build`, or `nix develop` and then `just build`. Without it you need a C compiler, `just`, tree-sitter,
pkg-config and git. `just test` runs the tests; `nix build` runs none, `nix flake check` does.

`third_party/lopan/` is what lopan and lopan-code have in common. It is a copy: [how it is kept](third_party/lopan/README.md).
Where the code names `docs/remote.md`, `format.md`, `layers.md` or `edit.md`, those are [lopan's](https://github.com/ailrk/lopan/tree/master/docs).
How this got out of lopan, and why: [docs/split.md](docs/split.md).

## License

AGPL-3.0, as lopan. See [LICENSE](LICENSE).
