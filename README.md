# lopan-code

Source code as a [lopan](https://github.com/ailrk/lopan/) map: the files of a project,
what is defined in them, and what calls, uses and imports what.

It reads a folder and answers what it is asked of it ([lopan's protocol](https://github.com/ailrk/lopan/blob/master/docs/remote.md));
lopan draws the map. **To see a map of your code, get lopan:** it brings lopan-code along and starts it by itself.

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
