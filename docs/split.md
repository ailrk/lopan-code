# Taking code out of lopan

How it was planned, kept as it was written: lopan as of protocol 3, before the move. What came of it: the code part is this
repository, with its history (up to the move the files were in lopan's `src/`, and for a short while in its `code/`), and what both
need is a copy of lopan's files, in `third_party/lopan/`. A few files came from two of lopan's, `project_remote.c` and `lopan_layer.c`,
which were cut in two; until then their history here has what stayed in lopan as well.

## The aim

lopan draws maps and doesn't know what they are of. Whatever knows about source code is
in a program of its own, `lopan-code`, which lopan talks to as it does to every source.

## How it is today

- What is inside a file comes from a program of its own already: `lopan-ts`, by the
  frontend protocol (lopan's `docs/frontends.md`).
- Everything else about code is linked into lopan: listing and watching files, matching
  a mention to its definition, git, editing.
- `lopan serve` answers the source protocol (lopan's `docs/remote.md`) for a directory
  of code. It is what a project on another machine is opened with. So the program
  wanted here exists in all but name; a directory on this machine doesn't use it.

## Who gets what

| in lopan now | goes to |
|---|---|
| `lopan_project.c`, `project_frontends.c`, `project_index.c`, `project_git.c` | lopan-code |
| `project_remote.c`, the end that serves | lopan-code |
| `project_remote.c`, the end that asks | lopan |
| `lopan_edit.c`: changing files | lopan-code; lopan keeps asking for an edit and undoing it |
| `plugins/ts`, `lang/` (queries, frontends, grammars) | lopan-code |
| `lang/i18n`, the fonts | lopan |
| `lopan_group.c`: parts of a big directory, found from the edges | open: it needs only edges, so any source could profit |
| `lopan_index.c` (the map format), `base_*`, `os_*` | both need them, see below |
| `lopan_layer.c`: churn, age and owner, which read git | lopan-code |
| `lopan_layer.c`: the table of layers and their drawing | lopan |
| layout, labels, trail, pager, inbox, everything `view_*` | lopan |

## What has to stay true

1. `lopan DIR` opens a directory of code, with nothing more to install or to say.
2. It is no slower to open, or to follow a change, so that anybody would notice.
3. lopan builds, and its tests pass, without lopan-code being there. Without it a
   directory is refused with a sentence that says what is missing.
4. lopan never asks whether a map is of code. A source says what it can do, layers of
   its own included.
5. A project on another machine opens as before.
6. The protocol's number stays 3: what is new are optional fields, and a released lopan
   goes on working with them.

The third is what keeps the others honest. It needs a source made for tests, in lopan,
that says everything the protocol can say; `tests/fake-source.sh` is its beginning. It is
never installed.

## Order

1. In lopan: a directory on this machine is opened through the protocol, by `lopan serve`.
   What the window reaches around the protocol shows here, and is put into it or dropped.
   Measured before and after on a big project: opening, a saved file until it shows, memory.
2. In lopan: the test source covers the whole protocol, and the tests of the window use it.
3. In lopan: the code part becomes a program, `lopan-code`, built beside `lopan`, and
   lopan is built and tested once without it. The tests of the code part (golden files,
   matching) go along with it.
4. That program moves here, with its history, before lopan 0.11.0 is released.

## Open

- **What both need.** The map format and the base library: a copy in each, as the other
  sources do with the base library, or one library. A copy of the format is safe only
  with one set of golden files that both are tested with.
- **The browser.** lopan on a web page can't start a program. There both are built into
  one, so lopan-code has to be usable as a library, too, behind the same questions.
- **The commands that aren't the window.** `lopan scan`, `html`, `stats` and the agent
  read a project directly. Proposed: they stay in lopan and ask as the window does, so
  that each works for any source, and lopan-code needs only `serve`.
- **Changing code from the map.** The protocol has no word for "this may be renamed,
  moved, removed"; lopan offers it today wherever no source is named. Without such a
  word lopan-code would lose it.
- **Installing.** lopan's packages bring lopan-code along. Which version goes with which
  is said by the protocol's number (`hello`).
- **Settings and saved layouts** are kept per project by lopan. Which belong to code?
