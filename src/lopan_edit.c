#include "code.h"
#include "../third_party/lopan/third_party/cbelt/cbelt.h"
#include <stdlib.h>

/*
 * Editing a project through its map (docs/edit.md).
 *
 * An operation names nodes by id and says what should happen to them:
 * move this function into that file, rename this type, remove this file.
 * It is worked out here into new contents for whole files, the files are
 * written, and what was there before is given back as operations that put
 * it back exactly. So anything that can send a line of text can edit, and
 * everything can be undone.
 *
 * Nothing here knows a language, but for what a module may be called
 * (name_importable): a definition is the lines its node covers, and a name
 * is where the frontend said it is written. Moving a
 * function does not add the import its new neighbours would need; the map
 * shows what broke.
 */

#define NONE NODE_NONE

/* What a text is. A path in the project ("src/x.c"), and one on the disk ("/home/.../src/x.c"); what a node is called ("src/x.c#f").
 * Each is made in a few places alone, where the text comes in: path_read, path_node, path_old, path_new, full_of */
typedef struct {
    String8 s;
} Path;
typedef struct {
    String8 s;
} Full;
typedef struct {
    String8 s;
} Id;

typedef struct {
    Path path;
    String8 text;
    b32 remove, is_dir;

    String8 expect; /* put, del: what must be there now for it to be done: a hash of its bytes, or `-` for nothing */
    u32 mode;       /* who may read, write and run the file written (0755); 0: as the file there has it, or the usual */
    Path from; /* the file it is written in the place of (moved, renamed): the folders made for it are as its are */
    Path to;   /* removed: the file written in its place */

    /* what was there before, read just before writing: for the undo, and to put back if the writing fails */
    OS_Kind was;    /* OS_Kind_None: nothing was there */
    u32 was_mode;   /* its permission bits, a file's or a directory's */
    String8 before; /* a file's bytes */
    b32 written;    /* this change was made on disk */
    b32 done;       /* it was made already, by the same edit asked before and broken off (done_before) */
} Change;

Slice(ChangeSlice, Change);
GrowingArray(Changes, ChangeSlice, Change);
Slice(PathSlice, Path);
GrowingArray(PathArray, PathSlice, Path);
Slice(Str8Slice, String8);
GrowingArray(Str8Array, Str8Slice, String8);
Slice(NodeSlice, u32); /* nodes, by their numbers */
GrowingArray(NodeArray, NodeSlice, u32);

/* a directory made for this edit: taken away again if the edit fails, and closed to its owner too, if the one it
 * stands for was, once all is written */
typedef struct MadeDir MadeDir;
struct MadeDir {
    MadeDir *next; /* the one made before it, never one inside it */
    Full full;
    u32 closed; /* the mode it gets at the end; 0: it has it */
};

typedef struct {
    Project *p;
    Index *ix;
    Arena *arena;
    Changes changes; /* the files the operation writes */
    MadeDir *made;   /* the last first */
    String8 error;
    Id now;                  /* id of what the operation made or moved, to select */
    u32 rewrites;            /* places where an import or a module's name was written again */
    u32 unsure, unsure_line; /* a rename left so many f in f as they were, and where the first is */
    /* files whose imports still say the old name of what was moved */
    Str8Array stale;
    String8 unimportable; /* the new name, if they do because their language can't import it */
} Edit;

#define CBELT_UNSAFE "each format has one %.*s"
internal b32 fail(Edit *e, char const *fmt, String8 a) {
    if (!e->error.size)
        e->error = Str8F(e->arena, fmt, Str8Expand(a));
    return b_false;
}
#undef CBELT_UNSAFE

internal b32 is_kind(Node const *n, char const *k) {
    return Str8Match(n->kind, Str8Literal(k));
}

internal u32 file_of(Index *ix, u32 at) {
    for (; at != NONE; at = node_of(ix, at)->parent) {
        if (is_kind(node_of(ix, at), "file"))
            return at;
        if (is_kind(node_of(ix, at), "dir"))
            return NONE;
    }
    return NONE;
}

internal b32 same_path(Path a, Path b) {
    return Str8Match(a.s, b.s);
}

/* a path made here: one as the files lie before the edit, one where they are after it */
#define CBELT_UNSAFE "here it is said which is which"
internal Path path_old(String8 s) {
    return (Path){ s };
}
internal Path path_new(String8 s) {
    return (Path){ s };
}
#undef CBELT_UNSAFE

/* a file or folder is called as its path */
internal Path path_node(Node const *n) {
    return (Path){ n->id };
}
internal Id id_node(Node const *n) {
    return (Id){ n->id };
}
internal Id id_path(Path p) {
    return (Id){ p.s };
}

/* the folder it is in; empty at the top */
internal Path path_up(Path p) {
    return (Path){ Str8PathDir(p.s) };
}

internal Full root_of(Edit *e) {
    return (Full){ Code_Root(e->p) };
}
internal Full full_of(Arena *arena, Full root, Path p) {
    return (Full){ Str8PathJoin(arena, root.s, p.s) };
}

/* what is asked of the disk takes a full path, and nothing else that is a text */
internal OS_Stat disk_stat(Full f) {
    return OS_StatPath(f.s);
}
internal b32 disk_write(Full f, String8 text) {
    return OS_FileWrite(f.s, text);
}
internal b32 disk_remove(Full f) {
    return OS_Remove(f.s);
}
internal b32 disk_dirs(Full f) {
    return OS_MakeDirs(f.s);
}
internal b32 disk_mode(Full f, u32 mode) {
    return OS_SetMode(f.s, mode);
}

/* a file's text as this edit sees it: changed already, or as on disk */
internal String8 text_of(Edit *e, Path path) {
    for (u32 i = e->changes.count; i-- > 0;)
        if (same_path(e->changes.v[i].path, path))
            return e->changes.v[i].remove ? (String8){ 0 } : e->changes.v[i].text;
    return Code_Text(e->p, path.s);
}

internal b32 change(Edit *e, Path path, String8 text, b32 remove, b32 is_dir) {
    for (u32 i = 0; i < e->changes.count; i++) {
        Change *c = &e->changes.v[i];
        if (same_path(c->path, path) && c->is_dir == is_dir) {
            c->text = text;
            c->remove = remove;
            return b_true;
        }
    }
    ChangesPush(e->arena, &e->changes,
                (Change){ .path = { Str8Copy(e->arena, path.s) }, .text = text, .remove = remove, .is_dir = is_dir });
    return b_true;
}

/* A file written in the place of another (moved, renamed): it may be read,
 * written and run by whom the other could. A script moved still runs. */
internal b32 change_moved(Edit *e, Path from, Path to, String8 text) {
    if (!change(e, to, text, b_false, b_false))
        return b_false;
    ArenaTemp scratch = ScratchGet(&e->arena, 1);
    OS_Stat was = disk_stat(full_of(scratch.arena, root_of(e), from));
    ScratchRelease(scratch);
    for (u32 i = 0; i < e->changes.count; i++) {
        Change *c = &e->changes.v[i];
        if (same_path(c->path, to) && !c->is_dir) {
            c->mode = was.mode;
            c->from.s = Str8Copy(e->arena, from.s);
        }
        if (same_path(c->path, from) && c->remove && !c->is_dir)
            c->to.s = Str8Copy(e->arena, to.s);
    }
    return b_true;
}

/* ---- lines ---- */

Slice(LineStarts, u32);
typedef struct {
    String8 text;
    LineStarts at; /* where each begins, and twice where the text ends */
    u32 count;
} Lines;

internal Lines lines_of(Arena *arena, String8 text) {
    Lines l = { 0 };
    l.text = text;
    u32 n = 0;
    for (usize i = 0; i < text.size; i++)
        if (text.str[i] == '\n')
            n++;
    if (text.size && text.str[text.size - 1] != '\n')
        n++;
    l.at = LineStartsMakeNoZero(arena, n + 2);
    l.count = n;
    u32 k = 0;
    l.at.v[k++] = 0;
    for (usize i = 0; i < text.size && k <= n; i++)
        if (text.str[i] == '\n')
            l.at.v[k++] = (u32)i + 1;
    while (k <= n + 1)
        l.at.v[k++] = (u32)text.size;
    return l;
}

/* a line that the index has, in a text */
#define CBELT_UNSAFE "0 is no line there, and before the first here"
internal u32 edit_line(u32 line) {
    return line;
}
#undef CBELT_UNSAFE

/* lines a..b, 1-based inclusive, with their line ends */
internal String8 lines_get(Lines *l, u32 a, u32 b) {
    if (a < 1)
        a = 1;
    if (b > l->count)
        b = l->count;
    if (a > b)
        return (String8){ 0 };
    return Str8Substr(l->text, l->at.v[a - 1], l->at.v[b]);
}

internal b32 line_blank(Lines *l, u32 n) {
    if (n < 1 || n > l->count)
        return b_true;
    String8 s = lines_get(l, n, n);
    for (usize i = 0; i < s.size; i++)
        if (s.str[i] != ' ' && s.str[i] != '\t' && s.str[i] != '\n' && s.str[i] != '\r')
            return b_false;
    return b_true;
}

internal String8 with_newline(Arena *arena, String8 s) {
    if (!s.size || s.str[s.size - 1] == '\n')
        return s;
    return Str8Cat2(arena, s, Str8Lit("\n"));
}

/* the text without lines a..b; one of the blank lines around the hole goes too */
internal String8 cut_lines(Arena *arena, String8 text, u32 a, u32 b) {
    Lines l = lines_of(arena, text);
    if (line_blank(&l, a - 1) && line_blank(&l, b + 1)) {
        if (b < l.count)
            b++;
        else if (a > 1)
            a--;
    }
    return Str8Cat2(arena, lines_get(&l, 1, a - 1), lines_get(&l, b + 1, l.count));
}

/* the text with `piece` after line `after` (0: at the top), a blank line on each side that touches code */
internal String8 paste_lines(Arena *arena, String8 text, u32 after, String8 piece) {
    text = with_newline(arena, text);
    Lines l = lines_of(arena, text);
    if (after > l.count)
        after = l.count;
    piece = with_newline(arena, piece);
    String8 before = lines_get(&l, 1, after), rest = lines_get(&l, after + 1, l.count);
    b32 gap_before = after >= 1 && !line_blank(&l, after);
    b32 gap_after = after < l.count && !line_blank(&l, after + 1);
    Buf out = BufMake(arena, before.size + piece.size + rest.size + 2);
    BufStr(&out, before);
    if (gap_before)
        BufByte(&out, '\n');
    BufStr(&out, piece);
    if (gap_after)
        BufByte(&out, '\n');
    BufStr(&out, rest);
    return BufDone(&out);
}

/* ---- fields ---- */

internal b32 good_path(String8 p) {
    if (!p.size || p.str[0] == '/' || p.str[p.size - 1] == '/')
        return b_false;
    String8 rest = p;
    while (rest.size) {
        String8 part = Str8Eat(&rest, '/');
        if (!part.size || Str8Match(part, Str8Lit(".")) || Str8Match(part, Str8Lit("..")) ||
            Str8Match(part, Str8Lit(".git")))
            return b_false;
    }
    for (usize i = 0; i < p.size; i++)
        if (p.str[i] < 0x20)
            return b_false;
    return b_true;
}

/* a path as somebody wrote it; empty if it is none inside the project */
internal Path path_read(String8 said) {
    return good_path(said) ? (Path){ said } : (Path){ 0 };
}

internal b32 exists_on_disk(Edit *e, Path path) {
    ArenaTemp scratch = ScratchGet(&e->arena, 1);
    b32 yes = disk_stat(full_of(scratch.arena, root_of(e), path)).kind != OS_Kind_None;
    ScratchRelease(scratch);
    return yes;
}

internal u32 node_checked(Edit *e, Id id, String8 hash) {
    u32 at = Idx_Find(e->ix, id.s);
    if (at == NONE) {
        fail(e, "no node %.*s", id.s);
        return NONE;
    }
    /* a group is a box on the map, not something in the files */
    if (is_kind(node_of(e->ix, at), "group")) {
        fail(e, "%.*s is a group: it is only on the map", id.s);
        return NONE;
    }
    if (hash.size && !Str8Match(hash, node_of(e->ix, at)->hash)) {
        fail(e, "%.*s has changed since it was looked at", id.s);
        return NONE;
    }
    return at;
}

/* ---- the operations ---- */

/* where a path is once `from` is at `to` */
internal Path moved_path(Edit *e, Path path, Path from, Path to) {
    if (same_path(path, from))
        return to;
    if (path.s.size > from.s.size && Str8HasPrefix(path.s, from.s) && path.s.str[from.s.size] == '/')
        return (Path){ Str8Cat2(e->arena, to.s, Str8Skip(path.s, from.s.size)) };
    return (Path){ path.s }; /* it stays */
}

/* every file under a directory node (or the file itself), to another path prefix */
internal b32 move_tree(Edit *e, u32 at, Path from, Path to) {
    Index *ix = e->ix;
    Node *n = node_of(ix, at);
    if (is_kind(n, "file")) {
        Path dest = moved_path(e, path_node(n), from, to);
        if (exists_on_disk(e, dest))
            return fail(e, "%.*s is already there", dest.s);
        ArenaTemp scratch = ScratchGet(&e->arena, 1);
        String8 text = n->line1 ? Code_Text(e->p, n->id)
                                : OS_FileRead(e->arena, full_of(scratch.arena, root_of(e), path_node(n)).s);
        ScratchRelease(scratch);
        return change(e, path_node(n), (String8){ 0 }, b_true, b_false) && change_moved(e, path_node(n), dest, text);
    }
    if (!is_kind(n, "dir"))
        return b_true;
    for (u32 c = n->first_child; c != NONE; c = node_of(ix, c)->next_sibling)
        if (!move_tree(e, c, from, to))
            return b_false;
    return change(e, path_node(n), (String8){ 0 }, b_true, b_true);
}

/* ---- imports follow a file that moves ---- */

internal String8 path_dir(String8 p) {
    String8 d = Str8PathDir(p);
    return Str8Match(d, Str8Lit(".")) ? (String8){ 0 } : d;
}

internal String8 path_no_ext(String8 p) {
    for (usize i = p.size; i-- > 0;) {
        if (p.str[i] == '/')
            break;
        if (p.str[i] == '.')
            return i && p.str[i - 1] != '/' ? Str8Prefix(p, i) : p;
    }
    return p;
}

/* how to write `to` from inside the directory `dir` */
internal String8 path_between(Arena *arena, String8 dir, String8 to) {
    usize same = 0, i = 0;
    for (;; i++) {
        b32 de = i == dir.size, te = i == to.size;
        if ((de || dir.str[i] == '/') && (te || to.str[i] == '/'))
            same = i;
        if (de || te || dir.str[i] != to.str[i])
            break;
    }
    if (!dir.size)
        same = 0;
    u32 ups = 0;
    if (dir.size > same) {
        ups = 1;
        for (usize k = same + 1; k < dir.size; k++)
            if (dir.str[k] == '/')
                ups++;
    }
    String8 rest = same < to.size ? Str8Skip(to, same ? same + 1 : 0) : (String8){ 0 };
    Buf b = BufMake(arena, ups * 3 + rest.size);
    for (u32 k = 0; k < ups; k++)
        BufStr(&b, Str8Lit("../"));
    BufStr(&b, rest);
    String8 out = BufDone(&b);
    if (out.size && out.str[out.size - 1] == '/')
        out = Str8Chop(out, 1);
    return out.size ? out : Str8Lit(".");
}

/* a file as an import may name it: 0 whole, 1 without its type, 2 by its directory */
internal String8 stem_of(String8 path, u32 form) {
    return form == 0 ? path : form == 1 ? path_no_ext(path) : path_dir(path);
}

internal b32 word_char(u8 c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' ||
           c == '\'' || c >= 0x80;
}

internal String8 dotted(Arena *arena, String8 path) {
    String8 out = Str8Copy(arena, path);
    for (usize i = 0; i < out.size; i++)
        if (out.str[i] == '/')
            out.str[i] = '.';
    return out;
}

internal b32 has_word(String8 text, String8 old) {
    if (!old.size)
        return b_false;
    for (usize i = 0; i + old.size <= text.size; i++) {
        if (text.str[i] != old.str[0] || (i && word_char(text.str[i - 1])))
            continue;
        if (!Str8Match(Str8Substr(text, i, i + old.size), old))
            continue;
        if (i + old.size == text.size || !word_char(text.str[i + old.size]))
            return b_true;
    }
    return b_false;
}

/* every `old` standing as a word of its own becomes `fresh` */
/* After a module's name, `.x` is something of the module (App.Types.area);
 * `.Other` is too, unless App.Types.Other is a module itself. `modules`:
 * every name a file of the project could have as a module, each ending in a dot. */
internal b32 word_ends(String8 text, usize at, String8 old, String8 modules) {
    if (at >= text.size || !word_char(text.str[at]))
        return b_true;
    if (text.str[at] != '.' || !modules.size)
        return b_false;
    if (at + 1 >= text.size)
        return b_true;
    u8 c = text.str[at + 1];
    if (c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == ')')
        return b_true; /* the end of a sentence */
    if ((c >= 'a' && c <= 'z') || c == '_')
        return b_true;
    if (!(c >= 'A' && c <= 'Z'))
        return b_false;
    usize end = at + 1;
    while (end < text.size && word_char(text.str[end]) && text.str[end] != '.')
        end++;
    /* old.Seg. somewhere in the list: a module of its own, or the way to one */
    usize need = old.size + (end - at) + 1;
    for (usize i = 0; i + need <= modules.size; i++) {
        if (i && modules.str[i - 1] != '\n')
            continue;
        if (!Str8Match(Str8Substr(modules, i, i + old.size), old))
            continue;
        if (!Str8Match(Str8Substr(modules, i + old.size, i + need - 1), Str8Substr(text, at, end)))
            continue;
        if (modules.str[i + need - 1] == '.')
            return b_false;
    }
    return b_true;
}

internal String8 replace_words(Arena *arena, String8 text, String8 old, String8 fresh, String8 modules, u32 *count) {
    if (!old.size)
        return text;
    /* most files do not say it at all: look before making anything */
    usize first = Str8FindSubstr(text, old);
    if (first == STR8_NOT_FOUND)
        return text;
    Out o = OutMake();
    usize from = 0;
    for (usize i = first; i + old.size <= text.size; i++) {
        if (text.str[i] != old.str[0] || (i && word_char(text.str[i - 1])))
            continue;
        if (!Str8Match(Str8Substr(text, i, i + old.size), old))
            continue;
        if (!word_ends(text, i + old.size, old, modules))
            continue;
        OutStr(&o, Str8Substr(text, from, i));
        OutStr(&o, fresh);
        from = i + old.size;
        i = from - 1;
        (*count)++;
    }
    OutStr(&o, Str8Skip(text, from));
    String8 out = Str8Copy(arena, OutString(&o));
    ArenaRelease(o.arena);
    return out;
}

/* a module that moved: the file it is in now, and its name before and after */
typedef struct {
    Path file;
    String8 old, fresh;
} Renamed;

Slice(RenamedSlice, Renamed);
GrowingArray(RenamedArray, RenamedSlice, Renamed);

/* an import that names a file of the project (ProjImport), before the move */
typedef struct {
    Path from, to;
    String8 target;
    u32 line;
    b32 rooted;
} Import;
Slice(Imports, Import);

/* what fixing the imports of one move finds on its way */
typedef struct {
    RenamedArray renamed;
    /* where module names start from: hs/ for hs/App/Types.hs called App.Types; one a file at most */
    Str8Array roots;
    /* files that go on calling a module by its old name (import util2 as util), and that name */
    RenamedArray aliased; /* .file, .old */
} ImportFix;

internal b32 renamed_has(ImportFix *fx, Path file) {
    for (u32 k = 0; k < fx->renamed.count; k++)
        if (same_path(fx->renamed.v[k].file, file))
            return b_true;
    return b_false;
}

internal void root_add(Edit *e, ImportFix *fx, String8 root) {
    for (u32 k = 0; k < fx->roots.count; k++)
        if (Str8Match(fx->roots.v[k], root))
            return;
    Str8ArrayPush(e->arena, &fx->roots, root);
}

/* Where on its line an import's target is written, and how: as a path
 * after a quote or <, or else as a module name (the path with dots), a
 * whole word. STR8_NOT_FOUND if it is neither */
internal usize import_find(Edit *e, String8 line, String8 target, String8 *written, b32 *module) {
    *module = b_false;
    *written = target;
    for (usize k = 1; k + target.size <= line.size; k++) {
        u8 c = line.str[k - 1];
        if ((c == '"' || c == '\'' || c == '<') && Str8Match(Str8Substr(line, k, k + target.size), target))
            return k;
    }
    String8 name = dotted(e->arena, target);
    *written = name;
    for (usize k = 1; k + name.size <= line.size; k++) {
        if (word_char(line.str[k - 1]) || !Str8Match(Str8Substr(line, k, k + name.size), name))
            continue;
        if (k + name.size < line.size && word_char(line.str[k + name.size]))
            continue;
        *module = b_true;
        return k;
    }
    return STR8_NOT_FOUND;
}

/* `stem` is `tail`, or ends with /`tail`: the tail names it from some root */
internal b32 named_from_root(String8 stem, String8 tail) {
    if (Str8Match(stem, tail))
        return b_true;
    return stem.size > tail.size && stem.str[stem.size - tail.size - 1] == '/' &&
           Str8Match(Str8Suffix(stem, tail.size), tail);
}

/* What an import should say once the move is made, as a path (empty: leave
 * it). The imported file is tried in the forms an import may name it by
 * (stem_of); the import names it either from beside the importer, or from
 * a root. importer1 and imported1 are where the two files are afterwards */
internal String8 import_fresh(Edit *e, ImportFix *fx, Import *im, Path importer1, Path imported1, b32 imported_moved,
                              b32 module) {
    String8 t = im->target;
    String8 near = module || im->rooted ? (String8){ 0 } : Str8PathResolve(e->arena, path_dir(im->from.s), t);
    for (u32 form = 0; form < 3; form++) {
        String8 stem = stem_of(im->to.s, form);
        if (!stem.size)
            continue;
        /* a file renamed away from speaking for its directory is named itself */
        u32 form1 = form;
        if (form == 2 && !Str8Match(path_no_ext(Str8PathBase(im->to.s)), path_no_ext(Str8PathBase(imported1.s))))
            form1 = 1;
        String8 stem1 = stem_of(imported1.s, form1);
        if (near.size && Str8Match(near, stem)) {
            /* from beside the importer */
            String8 fresh = path_between(e->arena, path_dir(importer1.s), stem1);
            b32 dot = t.str[0] == '.';
            if (dot && !Str8HasPrefix(fresh, Str8Lit("../")))
                fresh = Str8Cat2(e->arena, Str8Lit("./"), fresh);
            return fresh;
        }
        if (imported_moved && named_from_root(stem, t)) {
            /* from a root: src/ + base/x.h. Still under that root, it is named from there */
            String8 root = Str8Prefix(stem, stem.size - t.size);
            if (module && form == 1)
                root_add(e, fx, root);
            if (Str8HasPrefix(stem1, root) && stem1.size > root.size)
                return Str8Skip(stem1, root.size);
            return (String8){ 0 };
        }
    }
    return (String8){ 0 };
}

/* (what lang/frontends has as C++, and .h, which may be) */
internal b32 is_cpp(Path path) {
    String8 ext = Str8Skip(path.s, path_no_ext(path.s).size);
    return Str8Match(ext, Str8Lit(".cc")) || Str8Match(ext, Str8Lit(".cpp")) || Str8Match(ext, Str8Lit(".cxx")) ||
           Str8Match(ext, Str8Lit(".hh")) || Str8Match(ext, Str8Lit(".hpp")) || Str8Match(ext, Str8Lit(".h"));
}

internal b32 is_python(Path path) {
    String8 ext = Str8Skip(path.s, path_no_ext(path.s).size);
    return Str8Match(ext, Str8Lit(".py")) || Str8Match(ext, Str8Lit(".pyi"));
}

/* Can a file of the importer's language name the module at this path, without its type (my-util: not in Python)? Where that isn't plain, yes: some
 * languages take any name (Lua's require "my-util"), some have a way to quote one */
internal b32 name_importable(Path importer, String8 path) {
    static char const *const python_words[] = {
        "False", "None",     "True",  "and",    "as",   "assert", "async",  "await",    "break",
        "class", "continue", "def",   "del",    "elif", "else",   "except", "finally",  "for",
        "from",  "global",   "if",    "import", "in",   "is",     "lambda", "nonlocal", "not",
        "or",    "pass",     "raise", "return", "try",  "while",  "with",   "yield",
    };
    String8 ext = Str8Skip(importer.s, path_no_ext(importer.s).size);
    b32 python = is_python(importer);
    b32 haskell = Str8Match(ext, Str8Lit(".hs")) || Str8Match(ext, Str8Lit(".lhs"));
    if (!python && !haskell && !Str8Match(ext, Str8Lit(".java")))
        return b_true;
    while (path.size) {
        String8 part = Str8Eat(&path, '/');
        if (!part.size || (part.str[0] >= '0' && part.str[0] <= '9') ||
            (haskell && part.str[0] < 0x80 && !(part.str[0] >= 'A' && part.str[0] <= 'Z')))
            return b_false;
        for (usize i = 0; i < part.size; i++)
            if (!word_char(part.str[i]) || part.str[i] == '.' || (part.str[i] == '\'' && !haskell))
                return b_false;
        for (u32 k = 0; python && k < ArrayCount(python_words); k++)
            if (Str8Match(part, Str8Literal(python_words[k])))
                return b_false;
    }
    return b_true;
}

/* an import in `file` still says the old name; `unimportable`: the new one, if that is why */
internal void stale_add(Edit *e, Path file, String8 unimportable) {
    if (unimportable.size)
        e->unimportable = unimportable;
    for (u32 k = 0; k < e->stale.count; k++)
        if (Str8Match(e->stale.v[k], file.s))
            return;
    Str8ArrayPush(e->arena, &e->stale, file.s);
}

/* does the line say `name`, whole, whatever dots stand beside it (.util, pkg.util)? */
internal b32 says_name(String8 line, String8 name) {
    for (usize i = 0; name.size && i + name.size <= line.size; i++) {
        u8 before = i ? line.str[i - 1] : ' ', after = i + name.size < line.size ? line.str[i + name.size] : ' ';
        if (Str8Match(Str8Substr(line, i, i + name.size), name) && (before == '.' || !word_char(before)) &&
            (after == '.' || !word_char(after)))
            return b_true;
    }
    return b_false;
}

/* An import that isn't rewritten, though the file it means has gone from under it: in Python one of a name out of a
 * package (from pkg import util), or any whose name can't be written now */
internal void stale_if_python(Edit *e, Import *im, String8 line, Path from, Path to) {
    if (!is_python(im->from))
        return;
    String8 name = path_no_ext(Str8PathBase(from.s));
    /* what is new in its path: a folder it is in now may be what can't be named */
    usize same = 0;
    for (usize i = 0; i < from.s.size && i < to.s.size && from.s.str[i] == to.s.str[i]; i++)
        if (to.s.str[i] == '/')
            same = i + 1;
    String8 fresh = path_no_ext(Str8Skip(to.s, same));
    b32 its_package = Str8Match(path_no_ext(Str8PathBase(im->to.s)), Str8Lit("__init__")) &&
                      Str8Match(path_dir(im->to.s), path_dir(from.s));
    b32 it = same_path(im->to, from) || Str8HasPrefix(im->to.s, Str8Cat2(e->arena, from.s, Str8Lit("/")));
    line = Str8Prefix(line, Min(line.size, Str8FindByte(line, '#')));
    while (its_package && line.size && !Str8HasPrefix(line, Str8Lit("import")))
        line = Str8Skip(line, 1); /* what comes out of it, not where from */
    if ((it || its_package) && says_name(line, name))
        stale_add(e, moved_path(e, im->from, from, to),
                  name_importable(im->from, fresh) ? (String8){ 0 } : dotted(e->arena, fresh));
}

/* a file as Python imports it: a package goes by its folder */
internal String8 python_stem(Path path) {
    String8 stem = path_no_ext(path.s);
    return Str8Match(Str8PathBase(stem), Str8Lit("__init__")) ? path_dir(stem) : stem;
}

/* where a relative import leads, written in `file`: a dot (here /) is its folder, each further one the folder above */
internal String8 relative_stem(Edit *e, String8 target, Path file) {
    String8 base = path_dir(file.s);
    usize dots = 0;
    for (; dots < target.size && target.str[dots] == '/'; dots++)
        base = dots ? path_dir(base) : base;
    String8 rest = Str8Skip(target, dots);
    return !rest.size ? base : !base.size ? rest : Str8Cat3(e->arena, base, Str8Lit("/"), rest);
}

/* A relative import of Python (from .util import f, from ..core.types import T) once the move is made, as im->target
 * is: dots as slashes. As it was, if it still leads there; empty if it is not known to have led there, or none can */
internal String8 relative_fresh(Edit *e, Import *im, Path importer1, Path imported1) {
    String8 stem = python_stem(imported1), dots = Str8Lit("/");
    if (!Str8Match(relative_stem(e, im->target, im->from), python_stem(im->to)))
        return (String8){ 0 };
    if (Str8Match(relative_stem(e, im->target, importer1), stem))
        return im->target;
    for (String8 base = path_dir(importer1.s); base.size; base = path_dir(base)) {
        if (Str8Match(stem, base))
            return dots;
        if (stem.size > base.size && Str8HasPrefix(stem, base) && stem.str[base.size] == '/')
            return Str8Cat2(e->arena, dots, Str8Skip(stem, base.size + 1));
        dots = Str8Cat2(e->arena, dots, Str8Lit("/"));
    }
    return (String8){ 0 };
}

/* ---- a module under its old name (Python) ----
 * import util, and util.f() further down: the import alone can't say util2.
 * import util2 as util changes one line, and what stands below it holds */

internal b32 py_char(u8 c) {
    return word_char(c) && c != '.' && c != '\'';
}

/* past spaces, lines that go on (\\), and in brackets line ends and comments */
internal usize py_skip(String8 text, usize at, b32 brackets) {
    for (; at < text.size; at++) {
        u8 c = text.str[at];
        if (c == '\\' && at + 1 < text.size && (text.str[at + 1] == '\n' || text.str[at + 1] == '\r'))
            continue;
        b32 end = c == '\n' || c == '\r';
        if (end && at && !brackets && text.str[at - 1] != '\\' && text.str[at - 1] != '\r')
            break;
        if (c == '#' && brackets)
            while (at + 1 < text.size && text.str[at + 1] != '\n')
                at++;
        else if (c != ' ' && c != '\t' && !end)
            break;
    }
    return at;
}

/* the word at `at` (with dots: a module's), `end` past it */
internal String8 py_word(String8 text, usize at, b32 dots, usize *end) {
    usize to = at;
    while (to < text.size && (py_char(text.str[to]) || (dots && text.str[to] == '.')))
        to++;
    *end = to;
    return Str8Substr(text, at, to);
}

/* the name given with `as` after `at`, and where that ends; empty, and `at`, if none is */
internal String8 py_alias(String8 text, usize at, b32 brackets, usize *end) {
    usize to;
    *end = at;
    if (!Str8Match(py_word(text, py_skip(text, at, brackets), b_false, &to), Str8Lit("as")))
        return (String8){ 0 };
    String8 alias = py_word(text, py_skip(text, to, brackets), b_false, &to);
    if (alias.size)
        *end = to;
    return alias;
}

/* is the module at `at` of a line imported whole (import os, util), not names out of it (from util import f)? */
internal b32 py_imports_whole(String8 line, usize at) {
    b32 whole = b_false;
    for (usize i = 0, end; i < at; i = Max(end, i + 1)) {
        String8 word = py_word(line, i, b_false, &end);
        if (Str8Match(word, Str8Lit("import")))
            whole = b_true;
        else if (Str8Match(word, Str8Lit("from")))
            whole = b_false;
    }
    return whole;
}

/* what an import says that gives `fresh` the name the file calls it by */
internal String8 py_as(Edit *e, String8 fresh, String8 called) {
    return Str8Match(fresh, called) ? fresh : Str8Cat3(e->arena, fresh, Str8Lit(" as "), called);
}

/* from PACKAGE import a, b as c: where the package stands, how many names, and the one looked for */
typedef struct {
    usize from0, pack0, pack1, name0, name1; /* name1: past its `as` */
    b32 brackets;
    u32 count;
    String8 called; /* what the file calls it; empty: it isn't there */
} PyFrom;

internal PyFrom py_from(String8 text, usize at, String8 package, String8 name) {
    PyFrom f = { 0 };
    usize stop = at, end;
    while (stop < text.size && text.str[stop] != '\n')
        stop++;
    for (; at < stop; at = Max(end, at + 1)) {
        if (!Str8Match(py_word(text, at, b_false, &end), Str8Lit("from")))
            continue;
        f.from0 = at;
        f.pack0 = py_skip(text, end, b_false);
        if (Str8Match(py_word(text, f.pack0, b_true, &f.pack1), package))
            break;
    }
    if (at >= stop || !Str8Match(py_word(text, py_skip(text, f.pack1, b_false), b_false, &end), Str8Lit("import")))
        return f;
    at = py_skip(text, end, b_false);
    b32 brackets = f.brackets = at < text.size && text.str[at] == '(';
    for (at += brackets;; at = end + 1) {
        at = py_skip(text, at, brackets);
        String8 one = py_word(text, at, b_false, &end), alias;
        if (!one.size)
            break;
        f.count++;
        usize one0 = at;
        alias = py_alias(text, end, brackets, &end);
        if (Str8Match(one, name) && !f.called.size) {
            f.name0 = one0;
            f.name1 = end;
            f.called = alias.size ? alias : one;
        }
        end = py_skip(text, end, brackets);
        if (end >= text.size || text.str[end] != ',')
            break;
    }
    return f;
}

/* does an import in this text give that name (from .util import util, from . import core as util)? */
internal b32 py_import_gives(String8 text, String8 name) {
    for (usize i = 0, end; i < text.size; i = Max(end, i + 1)) {
        end = i;
        if (text.str[i] == '#')
            while (end < text.size && text.str[end] != '\n')
                end++;
        if (!py_char(text.str[i]) || !Str8Match(py_word(text, i, b_false, &end), Str8Lit("import")))
            continue;
        usize at = py_skip(text, end, b_false), past;
        b32 brackets = at < text.size && text.str[at] == '(';
        for (at += brackets;; at = past + 1) {
            String8 one = py_word(text, py_skip(text, at, brackets), b_true, &past);
            String8 alias = one.size ? py_alias(text, past, brackets, &past) : one;
            if (one.size && Str8Match(alias.size ? alias : one, name))
                return b_true;
            past = py_skip(text, past, brackets);
            if (!one.size || past >= text.size || text.str[past] != ',')
                break;
        }
    }
    return b_false;
}

/* Does a package's own text give something that name in another way (util = ...)? Then that may be
 * what is imported from it */
internal b32 py_gives(String8 text, String8 name) {
    for (usize i = 0, end; i + name.size <= text.size; i = Max(end, i + 1)) {
        u8 c = text.str[i], before = i ? text.str[i - 1] : ' ';
        end = i;
        if (c == '#')
            while (end < text.size && text.str[end] != '\n')
                end++;
        if (!py_char(c) || !Str8Match(py_word(text, i, b_false, &end), name))
            continue;
        u8 after = end < text.size ? text.str[end] : ' ';
        usize past;
        b32 other = py_alias(text, end, b_false, &past).size != 0; /* import util as u gives u */
        if (before != '.' && before != '"' && before != '\'' && after != '.' && !other)
            return b_true;
    }
    return b_false;
}

/* from pkg import util, and pkg/util.py is somewhere else or called something else. What can't be written on that one
 * line is left, and said */
internal b32 fix_from_package(Edit *e, ImportFix *fx, Import *im, Path file, Path from, Path to) {
    u32 at_node = Idx_Find(e->ix, from.s);
    b32 dir = at_node != NONE && is_kind(node_of(e->ix, at_node), "dir");
    String8 name = Str8PathBase(from.s), name1 = Str8PathBase(to.s);
    if (!dir) {
        name = path_no_ext(name);
        name1 = path_no_ext(name1);
    }
    if (!is_python(im->from) || !Str8Match(path_dir(im->to.s), path_dir(from.s)))
        return b_true;
    String8 text = text_of(e, file);
    Lines l = lines_of(e->arena, text);
    if (!im->line || im->line > l.count)
        return b_true;
    usize line_at = l.at.v[im->line - 1];
    PyFrom f = py_from(text, line_at, dotted(e->arena, im->target), name);
    if (!f.called.size)
        return b_true;

    /* one that the package makes itself, or imports: there it was mended, and here it holds */
    b32 own = same_path(im->to, im->from);
    b32 can = name_importable(im->from, name1);
    if (can && !own && py_import_gives(text_of(e, im->to), name))
        return b_true;

    String8 package = Str8Substr(text, f.pack0, f.pack1), dir1 = path_dir(to.s);
    b32 to_root = !dir1.size && path_dir(from.s).size && f.count == 1 && !f.brackets;
    if (can && to_root) { /* out of any package: import util */
        String8 whole = Str8Cat2(e->arena, Str8Lit("import "), py_as(e, name1, f.called));
        e->rewrites++;
        return change(e, file, Str8Cat3(e->arena, Str8Prefix(text, f.from0), whole, Str8Skip(text, f.name1)), b_false,
                      b_false);
    }
    if (!Str8Match(dir1, path_dir(from.s))) {
        /* another package: the line can say so if that is all it imports */
        Path init1 = { Str8Cat2(e->arena, dir1, Str8Lit("/__init__.py")) };
        String8 fresh = { 0 };
        if (dir1.size && f.count == 1)
            fresh = im->target.str[0] == '/' ? relative_fresh(e, im, file, init1)
                                             : import_fresh(e, fx, im, file, init1, b_true, b_true);
        String8 names = fresh;
        while (names.size && names.str[0] == '/')
            names = Str8Skip(names, 1);
        can = can && fresh.size && name_importable(im->from, names);
        package = dotted(e->arena, fresh);
    }
    if (!can || (!own && py_gives(text_of(e, im->to), name))) {
        String8 whole =
            !dir1.size || Str8Match(dir1, path_dir(from.s)) ? name1 : Str8Cat3(e->arena, dir1, Str8Lit("/"), name1);
        stale_add(e, file, name_importable(im->from, whole) ? (String8){ 0 } : dotted(e->arena, whole));
        return b_true;
    }
    String8 out = Str8Cat3(e->arena, Str8Prefix(text, f.pack0), package, Str8Substr(text, f.pack1, f.name0));
    out = Str8Cat3(e->arena, out, py_as(e, name1, f.called), Str8Skip(text, f.name1));
    if (!change(e, file, out, b_false, b_false))
        return b_false;
    e->rewrites++;
    return b_true;
}

/* one import, rewritten in its file if the move changes what it should say. False if the file could not be changed */
internal b32 fix_one_import(Edit *e, ImportFix *fx, Import *im, Path from, Path to) {
    Path importer1 = moved_path(e, im->from, from, to);
    Path imported1 = moved_path(e, im->to, from, to);
    b32 importer_moved = importer1.s.str != im->from.s.str;
    b32 imported_moved = imported1.s.str != im->to.s.str;
    String8 t = im->target;
    b32 package =
        Str8Match(path_no_ext(Str8PathBase(im->to.s)), Str8Lit("__init__")); /* what is in it may have moved */
    if ((!importer_moved && !imported_moved && !package) || !t.size)
        return b_true;

    if (!importer_moved && !imported_moved)
        return fix_from_package(e, fx, im, importer1, from, to);

    /* how it is written on its line */
    String8 text = text_of(e, importer1);
    Lines l = lines_of(e->arena, text);
    if (!im->line || im->line > l.count)
        return b_true;
    String8 line = lines_get(&l, im->line, im->line);
    String8 written;
    b32 module;
    usize at = import_find(e, line, t, &written, &module);
    if (at == STR8_NOT_FOUND) {
        stale_if_python(e, im, line, from, to);
        return b_true;
    }

    b32 relative = module && t.str[0] == '/' && is_python(im->from);
    String8 fresh = relative ? relative_fresh(e, im, importer1, imported1)
                             : import_fresh(e, fx, im, importer1, imported1, imported_moved, module);
    b32 led_there = relative && Str8Match(relative_stem(e, t, im->from), python_stem(im->to));
    if (!fresh.size && led_there) /* out of its top folder: no dots lead back */
        stale_add(e, importer1, (String8){ 0 });
    else if (!fresh.size)
        stale_if_python(e, im, line, from, to);
    if (!fresh.size || Str8Match(fresh, t))
        return b_true;
    if (module) {
        String8 names = fresh; /* (without the dots before them) */
        while (names.size && names.str[0] == '/')
            names = Str8Skip(names, 1);
        b32 importable = name_importable(im->from, names);
        fresh = dotted(e->arena, fresh);
        if (!importable) {
            stale_add(e, importer1, dotted(e->arena, names));
            return b_true;
        }
        if (!relative && !renamed_has(fx, imported1))
            RenamedArrayPush(e->arena, &fx->renamed, (Renamed){ imported1, written, fresh });
    }
    usize off = l.at.v[im->line - 1] + at, past = off + written.size;
    /* import util, not from util import f; and pkg.util is written anew wherever it stands */
    if (module && !relative && is_python(im->from) && Str8FindByte(written, '.') == STR8_NOT_FOUND &&
        py_imports_whole(line, at)) {
        String8 alias = py_alias(text, past, b_false, &past), called = alias.size ? alias : written;
        fresh = py_as(e, fresh, called);
        RenamedArrayPush(e->arena, &fx->aliased, (Renamed){ .file = importer1, .old = written });
    }
    String8 out = Str8Cat3(e->arena, Str8Prefix(text, off), fresh, Str8Skip(text, past));
    if (!change(e, importer1, out, b_false, b_false))
        return b_false;
    e->rewrites++;
    return b_true;
}

/* The root a moved module is named from, when nothing imports it: one the
 * imports showed, or else the one it calls itself by (its text has its
 * path from there, with dots). stem and stem1: its path without its type,
 * before and after; file1: where its text is now */
internal b32 module_root(Edit *e, ImportFix *fx, String8 stem, String8 stem1, Path file1, String8 *root) {
    for (u32 k = 0; k < fx->roots.count; k++)
        if (Str8HasPrefix(stem, fx->roots.v[k]) && Str8HasPrefix(stem1, fx->roots.v[k])) {
            *root = fx->roots.v[k];
            return b_true;
        }
    String8 text = text_of(e, file1);
    for (usize k = 0; k < stem.size; k++) {
        if (k && stem.str[k - 1] != '/')
            continue;
        String8 rest = Str8Skip(stem, k);
        if (Str8FindByte(rest, '/') == STR8_NOT_FOUND)
            break;
        if (has_word(text, dotted(e->arena, rest)) && Str8HasPrefix(stem1, Str8Prefix(stem, k))) {
            *root = Str8Prefix(stem, k);
            return b_true;
        }
    }
    return b_false;
}

/* a module that moved and that nothing imports has a name too */
internal void rename_unimported(Edit *e, ImportFix *fx, Path from, Path to) {
    for (u32 i = 0; i < e->ix->node_count; i++) {
        Node *n = node_of(e->ix, i);
        if (!is_kind(n, "file") || !n->line1)
            continue;
        Path file1 = moved_path(e, path_node(n), from, to);
        if (file1.s.str == n->id.str || renamed_has(fx, file1))
            continue;
        String8 stem = path_no_ext(n->id);
        String8 stem1 = path_no_ext(file1.s);
        String8 root = { 0 };
        if (!module_root(e, fx, stem, stem1, file1, &root))
            continue;
        if (stem1.size <= root.size || stem.size <= root.size)
            continue;
        String8 old = dotted(e->arena, Str8Skip(stem, root.size));
        String8 fresh = dotted(e->arena, Str8Skip(stem1, root.size));
        if (!Str8Match(old, fresh) && name_importable(file1, Str8Skip(stem1, root.size)))
            RenamedArrayPush(e->arena, &fx->renamed, (Renamed){ file1, old, fresh });
    }
}

/* every module there could be: each file's path without its type, from
 * every directory on the way down, "A.B.\n" each. It tells
 * App.Types.Other the module from Other of App.Types. */
internal String8 all_modules(Edit *e) {
    Out mods = OutMake();
    Index *ix = e->ix;
    for (u32 i = 0; i < ix->node_count; i++) {
        if (!is_kind(node_of(ix, i), "file"))
            continue;
        String8 name = dotted(e->arena, path_no_ext(node_of(ix, i)->id));
        for (usize k = 0; k < name.size; k++) {
            if (k && name.str[k - 1] != '.')
                continue;
            OutStr(&mods, Str8Skip(name, k));
            OutStr(&mods, Str8Lit(".\n"));
        }
    }
    String8 modules = Str8Copy(e->arena, OutString(&mods));
    ArenaRelease(mods.arena);
    return modules;
}

/* Every other file that writes a renamed module's name out whole is told
 * it: a list of modules to build (a .cabal file), a comment. Only a name
 * with a dot in it: a bare word could be anything. */
internal b32 rename_everywhere(Edit *e, ImportFix *fx, String8 modules, Path from, Path to) {
    b32 any = b_false;
    for (u32 k = 0; k < fx->renamed.count && !any; k++)
        any = Str8FindByte(fx->renamed.v[k].old, '.') != STR8_NOT_FOUND;
    if (!any)
        return b_true;
    Index *ix = e->ix;
    for (u32 i = 0; i < ix->node_count; i++) {
        Node *n = node_of(ix, i);
        if (!is_kind(n, "file") || !n->line1)
            continue;
        Path path = moved_path(e, path_node(n), from, to);
        String8 text = text_of(e, path);
        if (!text.size || text.size > MB(1))
            continue;
        u32 total = 0;
        for (u32 k = 0; k < fx->renamed.count; k++) {
            Renamed *r = &fx->renamed.v[k];
            if (Str8FindByte(r->old, '.') == STR8_NOT_FOUND)
                continue;
            b32 under_old = b_false; /* import lib as pkg: there pkg.util is still what it was */
            for (u32 q = 0; q < fx->aliased.count && !under_old; q++) {
                Renamed *a = &fx->aliased.v[q];
                under_old = same_path(a->file, path) && Str8HasPrefix(r->old, a->old) && r->old.size > a->old.size &&
                            r->old.str[a->old.size] == '.';
            }
            if (under_old)
                continue;
            u32 hits = 0;
            String8 out = replace_words(e->arena, text, r->old, r->fresh, modules, &hits);
            if (hits) {
                text = out;
                total += hits;
            }
        }
        if (total && !change(e, path, text, b_false, b_false))
            return b_false;
        e->rewrites += total;
    }
    return b_true;
}

/* A package that imports out of itself (from . import util, in pkg/__init__.py): no import of another file, so not
 * among those */
internal b32 fix_own_package(Edit *e, ImportFix *fx, Path from, Path to) {
    String8 dir = path_dir(from.s);
    Path init = path_old(dir.size ? Str8Cat2(e->arena, dir, Str8Lit("/__init__.py")) : Str8Lit("__init__.py"));
    if (Idx_Find(e->ix, init.s) == NONE)
        return b_true;
    u32 count = lines_of(e->arena, text_of(e, init)).count;
    for (u32 line = 1; line <= count; line++) {
        Import own = { .from = init, .to = init, .target = Str8Lit("/"), .line = line };
        if (!fix_from_package(e, fx, &own, moved_path(e, init, from, to), from, to))
            return b_false;
    }
    return b_true;
}

#define CBELT_UNSAFE "as many as it says there are"
internal Imports imports_of(Edit *e) {
    u32 count = 0;
    ProjImport *imps = Code_Imports(e->p, e->arena, &count);
    Imports all = ImportsMake(e->arena, count);
    for (u32 i = 0; i < count; i++)
        all.v[i] = (Import){ path_old(imps[i].from), path_old(imps[i].to), imps[i].target, edit_line(imps[i].line),
                             imps[i].rooted };
    return all;
}
#undef CBELT_UNSAFE

/* `from` (a file, or a directory with all in it) is about to be at `to`.
 * An import that names a file of the project is rewritten to say where
 * the file now is, in the two ways imports are written:
 *   a path in quotes    "x.h", './lib/util', <base/x.h>: beside
 *                       the importer, or from some root the file's path
 *                       ends with (src/ + base/x.h);
 *   a module name       App.Types, pkg.util: always from a root. The file
 *                       that moved is told its own new name too
 *                       (module App.Types where). */
internal b32 fix_imports(Edit *e, Path from, Path to) {
    Imports imps = imports_of(e);
    ImportFix fx = { 0 };

    if (!fix_own_package(e, &fx, from, to))
        return b_false;
    for (u32 i = 0; i < imps.count; i++)
        if (!fix_one_import(e, &fx, &imps.v[i], from, to))
            return b_false;
    rename_unimported(e, &fx, from, to);

    String8 modules = fx.renamed.count ? all_modules(e) : (String8){ 0 };
    /* the module that moved says its own name somewhere: module App.Types where */
    for (u32 k = 0; k < fx.renamed.count; k++) {
        Renamed *r = &fx.renamed.v[k];
        u32 n = 0;
        if (is_python(r->file) && Str8FindByte(r->old, '.') == STR8_NOT_FOUND)
            continue; /* Python's don't: util there is a name like any other */
        String8 out = replace_words(e->arena, text_of(e, r->file), r->old, r->fresh, modules, &n);
        if (n && !change(e, r->file, out, b_false, b_false))
            return b_false;
        e->rewrites += n;
    }
    return rename_everywhere(e, &fx, modules, from, to);
}

internal b32 remove_tree(Edit *e, u32 at) {
    Index *ix = e->ix;
    Node *n = node_of(ix, at);
    if (is_kind(n, "file"))
        return change(e, path_node(n), (String8){ 0 }, b_true, b_false);
    for (u32 c = n->first_child; c != NONE; c = node_of(ix, c)->next_sibling)
        if (!remove_tree(e, c))
            return b_false;
    return change(e, path_node(n), (String8){ 0 }, b_true, b_true);
}

/* the parent of a node, looking through the groups it is shown in */
internal u32 real_parent_of(Index *ix, u32 at) {
    u32 up = node_of(ix, at)->parent;
    while (up != NONE && is_kind(node_of(ix, up), "group"))
        up = node_of(ix, up)->parent;
    return up;
}

/* the last line of a container's children that are not loose text */
internal u32 last_child_line(Index *ix, u32 container) {
    u32 last = 0;
    for (u32 k = node_of(ix, container)->first_child; k != NONE; k = node_of(ix, k)->next_sibling) {
        u32 l = is_kind(node_of(ix, k), "group")  ? last_child_line(ix, k)
                : is_kind(node_of(ix, k), "text") ? 0
                                                  : edit_line(node_of(ix, k)->line1);
        if (l > last)
            last = l;
    }
    return last;
}

/* the line of the container after which something new goes: after `after`,
 * else after its last child, else at its end (a file) or before its last line */
internal u32 landing_line(Edit *e, u32 container, u32 after, Lines *l) {
    Index *ix = e->ix;
    Node *c = node_of(ix, container);
    if (after != NONE)
        return edit_line(node_of(ix, after)->line1);
    b32 is_file = is_kind(c, "file");
    if (is_file)
        return l->count;
    u32 last = last_child_line(ix, container);
    if (last)
        return last;
    u32 line0 = edit_line(c->line0), line1 = edit_line(c->line1);
    return line1 > line0 ? line1 - 1 : line1;
}

/* the node something is put into: for a group, what the group is in */
#define CBELT_UNSAFE "here it is said which node is which"
internal u32 into_find(Edit *e, Id id) {
    u32 to = Idx_Find(e->ix, id.s);
    while (to != NONE && is_kind(node_of(e->ix, to), "group") && node_of(e->ix, to)->parent != NONE)
        to = node_of(e->ix, to)->parent;
    return to;
}

/* the node after which it goes, directly in `to`; NONE if none is said. False if there is no such */
internal b32 after_find(Edit *e, Id id, u32 to, u32 *after) {
    *after = NONE;
    if (!id.s.size)
        return b_true;
    *after = Idx_Find(e->ix, id.s);
    if (*after == NONE || real_parent_of(e->ix, *after) != to)
        return fail(e, "%.*s is not directly inside the target", id.s);
    return b_true;
}
#undef CBELT_UNSAFE

/* What is cut out of a file has lines there. If the index says none (0), nothing is done: cut_lines would write the file's
 * text twice */
internal b32 lines_known(Edit *e, Node *n, Id id) {
    return (n->line0 && n->line0 <= n->line1) || fail(e, "%.*s has no lines in its file", id.s);
}

/* ... and so has what something is put after, or into: else it would land at the top of the file. (A file may be empty) */
internal b32 landing_known(Edit *e, u32 to, u32 after) {
    Node *by = after != NONE ? node_of(e->ix, after) : node_of(e->ix, to);
    return is_kind(by, "file") || lines_known(e, by, id_node(by));
}

internal b32 op_move(Edit *e, Id id, String8 hash, Id to_id, Id after_id) {
    Index *ix = e->ix;
    u32 at = node_checked(e, id, hash);
    if (at == NONE)
        return b_false;
    u32 to = into_find(e, to_id);
    if (to == NONE)
        return fail(e, "no node %.*s to move into", to_id.s);
    to_id = id_node(node_of(ix, to));
    Node *n = node_of(ix, at), *t = node_of(ix, to);
    for (u32 a = to; a != NONE; a = node_of(ix, a)->parent)
        if (a == at)
            return fail(e, "%.*s cannot move into itself", id.s);

    if (is_kind(n, "file") || is_kind(n, "dir")) {
        if (!is_kind(t, "dir"))
            return fail(e, "%.*s is not a directory", to_id.s);
        if (real_parent_of(ix, at) == to)
            return fail(e, "%.*s is already there", id.s);
        if (n->parent == NONE)
            return fail(e, "the project itself cannot be moved%.*s", Str8Lit(""));
        Path dest =
            path_new(Str8Match(to_id.s, Str8Lit(".")) ? n->name : Str8Cat3(e->arena, to_id.s, Str8Lit("/"), n->name));
        if (exists_on_disk(e, dest))
            return fail(e, "%.*s is already there", dest.s);
        e->now = id_path(dest);
        return move_tree(e, at, path_node(n), dest) && fix_imports(e, path_node(n), dest);
    }

    /* lines of one file into a file, or into a definition */
    u32 src_file = file_of(ix, at), dst_file = file_of(ix, to);
    if (src_file == NONE)
        return fail(e, "%.*s is not in a file", id.s);
    if (dst_file == NONE)
        return fail(e, "%.*s is not a file or inside one", to_id.s);
    if (!lines_known(e, n, id))
        return b_false;
    u32 line0 = edit_line(n->line0), line1 = edit_line(n->line1);
    u32 after;
    if (!after_find(e, after_id, to, &after))
        return b_false;
    if (after == at)
        return fail(e, "%.*s cannot go after itself", id.s);
    if (!landing_known(e, to, after))
        return b_false;
    Path src_path = path_node(node_of(ix, src_file)), dst_path = path_node(node_of(ix, dst_file));
    String8 src_text = text_of(e, src_path);
    Lines sl = lines_of(e->arena, src_text);
    String8 piece = Str8Copy(e->arena, lines_get(&sl, line0, line1));
    String8 own = n->name.size ? n->name : Str8Cat2(e->arena, Str8Lit("@"), n->kind);
    e->now.s = to == dst_file ? Str8F(e->arena, "%.*s#%.*s", Str8Expand(dst_path.s), Str8Expand(own))
                              : Str8F(e->arena, "%.*s.%.*s", Str8Expand(to_id.s), Str8Expand(own));
    if (src_file == dst_file) {
        Lines dl = sl;
        u32 land = landing_line(e, to, after, &dl);
        if (land >= line0 && land < line1)
            return fail(e, "%.*s cannot move into itself", id.s);
        if (land == line1 || land + 1 == line0)
            return fail(e, "%.*s is already there", id.s);
        String8 cut = cut_lines(e->arena, src_text, line0, line1);
        /* where the landing line is once the lines above it are gone */
        u32 removed = sl.count - lines_of(e->arena, cut).count;
        if (land > line1)
            land -= removed;
        return change(e, src_path, paste_lines(e->arena, cut, land, piece), b_false, b_false);
    }
    String8 dst_text = text_of(e, dst_path);
    Lines dl = lines_of(e->arena, dst_text);
    u32 land = landing_line(e, to, after, &dl);
    return change(e, src_path, cut_lines(e->arena, src_text, line0, line1), b_false, b_false) &&
           change(e, dst_path, paste_lines(e->arena, dst_text, land, piece), b_false, b_false);
}

internal b32 op_remove(Edit *e, Id id, String8 hash) {
    Index *ix = e->ix;
    u32 at = node_checked(e, id, hash);
    if (at == NONE)
        return b_false;
    Node *n = node_of(ix, at);
    if (n->parent == NONE)
        return fail(e, "the project itself cannot be removed%.*s", Str8Lit(""));
    if (is_kind(n, "file") || is_kind(n, "dir"))
        return remove_tree(e, at);
    u32 f = file_of(ix, at);
    if (f == NONE)
        return fail(e, "%.*s is not in a file", id.s);
    if (!lines_known(e, n, id))
        return b_false;
    u32 line0 = edit_line(n->line0), line1 = edit_line(n->line1);
    Path path = path_node(node_of(ix, f));
    return change(e, path, cut_lines(e->arena, text_of(e, path), line0, line1), b_false, b_false);
}

internal b32 op_write(Edit *e, Id id, String8 hash, String8 text) {
    Index *ix = e->ix;
    u32 at = node_checked(e, id, hash);
    if (at == NONE)
        return b_false;
    Node *n = node_of(ix, at);
    if (is_kind(n, "dir"))
        return fail(e, "%.*s is a directory", id.s);
    u32 f = file_of(ix, at);
    if (f == NONE)
        return fail(e, "%.*s is not in a file", id.s);
    Path path = path_node(node_of(ix, f));
    e->now = id;
    if (at == f)
        return change(e, path, text, b_false, b_false);
    if (!lines_known(e, n, id))
        return b_false;
    u32 line0 = edit_line(n->line0), line1 = edit_line(n->line1);
    String8 old = text_of(e, path);
    Lines l = lines_of(e->arena, old);
    String8 out = Str8Cat3(e->arena, lines_get(&l, 1, line0 - 1), with_newline(e->arena, text),
                           lines_get(&l, line1 + 1, l.count));
    return change(e, path, out, b_false, b_false);
}

internal b32 op_insert(Edit *e, Id to_id, Id after_id, String8 text) {
    Index *ix = e->ix;
    u32 to = into_find(e, to_id);
    if (to == NONE)
        return fail(e, "no node %.*s to insert into", to_id.s);
    u32 f = file_of(ix, to);
    if (f == NONE)
        return fail(e, "%.*s is not a file or inside one", to_id.s);
    u32 after;
    if (!after_find(e, after_id, to, &after) || !landing_known(e, to, after))
        return b_false;
    Path path = path_node(node_of(ix, f));
    String8 old = text_of(e, path);
    Lines l = lines_of(e->arena, old);
    e->now = id_path(path);
    return change(e, path, paste_lines(e->arena, old, landing_line(e, to, after, &l), text), b_false, b_false);
}

typedef struct {
    u32 line, col;
} Site;

Slice(SiteSlice, Site);
GrowingArray(Sites, SiteSlice, Site);

internal int cmp_site(void const *a, void const *b) {
    Site const *x = a, *y = b;
    if (x->line != y->line)
        return x->line > y->line ? -1 : 1; /* last first: columns stay valid */
    return (x->col < y->col) - (x->col > y->col);
}

internal b32 name_char(u8 c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '\'' ||
           c >= 0x80;
}

/* ---- what the rename of a function would leave behind ---- */

internal b32 is_function(Node const *n) {
    return is_kind(n, "fn") || is_kind(n, "method");
}

/* where a definition's own name is written, and where it is named inside itself */
internal b32 own_name(Ref const *r) {
    return Str8Match(r->type, Str8Lit("def")) && !r->guess;
}

internal b32 named_inside(Ref const *r) {
    return Str8Match(r->type, Str8Lit("def")) && r->guess;
}

/* where the last <...> or (...) of s begins, if s ends in one; else its end */
internal usize bracket_start(String8 s, u8 open, u8 close) {
    u32 depth = 0;
    for (usize i = s.size; i-- > 0;) {
        depth += s.str[i] == close;
        if (!depth)
            return s.size;
        depth -= s.str[i] == open;
        if (!depth)
            return i;
    }
    return s.size;
}

/* What stands right before the name where a function is defined, if it says whose it is: `X::` of `int X::f()`, `M.` of Lua's
 * `function M.f()`, `(a *A)` of Go's `func (a *A) f()` */
internal String8 owner_written(Edit *e, u32 at) {
    Index *ix = e->ix;
    u32 file = file_of(ix, at);
    for (u32 i = 0; i < ix->ref_count && file != NONE; i++) {
        Ref *r = ref_of(ix, i);
        if (r->dst != at || !own_name(r) || !Str8Match(r->name, node_of(ix, at)->name))
            continue;
        Lines l = lines_of(e->arena, text_of(e, path_node(node_of(ix, file))));
        String8 before = lines_get(&l, edit_line(r->line), edit_line(r->line));
        before = Str8Prefix(before, r->col ? r->col - 1 : 0);
        usize b = before.size;
        while (b && before.str[b - 1] == ' ')
            b--;
        if (b < before.size)
            return Str8Skip(Str8Prefix(before, b), bracket_start(Str8Prefix(before, b), '(', ')'));
        while (b) {
            u8 c = before.str[b - 1];
            usize start = c == '>' ? bracket_start(Str8Prefix(before, b), '<', '>') : b;
            if (start < b)
                b = start;
            else if (name_char(c) || c == ':' || c == '.')
                b--;
            else
                break;
        }
        return Str8Skip(before, b);
    }
    return (String8){ 0 };
}

/* the X of `X::`, `N::X::` and `X<T>::`; empty if it isn't written so */
internal String8 class_written(String8 owner) {
    if (!Str8Match(Str8Suffix(owner, 2), Str8Lit("::")))
        return (String8){ 0 };
    String8 s = Str8Chop(owner, 2);
    s = Str8Prefix(s, bracket_start(s, '<', '>'));
    usize b = s.size;
    while (b && name_char(s.str[b - 1]))
        b--;
    return Str8Skip(s, b);
}

/* does the file of a include the file of b, or is it the same? */
internal b32 file_sees(Index *ix, u32 a, u32 b) {
    u32 from = file_of(ix, a), to = file_of(ix, b);
    for (u32 i = 0; i < ix->edge_count && from != to; i++) {
        Edge *d = edge_of(ix, i);
        if (d->type_id == Edge_Import && d->dst == to && file_of(ix, d->src) == from)
            return b_true;
    }
    return from == to;
}

/* can f, inside a box, be in the class that another f, outside of any, is written as X::f of? */
internal b32 in_and_out(Index *ix, u32 in, u32 out) {
    u32 box = node_of(ix, in)->parent, around = node_of(ix, out)->parent;
    return box != NONE && around != NONE && !is_kind(node_of(ix, box), "file") &&
           is_kind(node_of(ix, around), "file") && file_sees(ix, out, in);
}

/* C++: `int X::f() {}` is always declared somewhere else too. Is there no declaration that we know to be of it? One in a class
 * isn't told by the frontend, one in a namespace is */
internal b32 declared_unseen(Edit *e, u32 at) {
    Index *ix = e->ix;
    u32 file = file_of(ix, at);
    if (file == NONE || !is_cpp(path_node(node_of(ix, file))) || !class_written(owner_written(e, at)).size)
        return b_false;
    for (u32 i = 0; i < ix->ref_count; i++) {
        if (ref_of(ix, i)->dst == at && Str8Match(ref_of(ix, i)->type, Str8Lit("declare")))
            return b_false;
    }
    return b_true;
}

/* How many functions there are of its name and its owner, in boxes of their own: overloads, of which one is meant by a call, and
 * which one isn't known. (Those in one box are renamed together) */
internal u32 overload_boxes(Edit *e, u32 at) {
    Index *ix = e->ix;
    Node *n = node_of(ix, at);
    String8 owner = owner_written(e, at), x = class_written(owner);
    u32 count = 1;
    for (u32 k = 0; k < ix->node_count; k++) {
        Node *o = node_of(ix, k);
        if (k == at || !Str8Match(o->name, n->name) || !is_function(o))
            continue;
        if (o->parent == n->parent)
            count += Str8Match(owner_written(e, k), owner);
        else if (x.size && o->parent != NONE && in_and_out(ix, k, at))
            count += Str8Match(x, node_of(ix, o->parent)->name);
        else if (n->parent != NONE && in_and_out(ix, at, k))
            count += Str8Match(class_written(owner_written(e, k)), node_of(ix, n->parent)->name);
    }
    return count;
}

internal b32 ends_with(String8 s, String8 end) {
    return s.size >= end.size && Str8Match(Str8Suffix(s, end.size), end);
}

internal b32 begins_with(String8 s, String8 begin) {
    return s.size >= begin.size && Str8Match(Str8Prefix(s, begin.size), begin);
}

/* is it one of the words, with a space between them? */
internal b32 one_of(String8 word, String8 words) {
    while (word.size && words.size) {
        if (Str8Match(Str8Eat(&words, ' '), word))
            return b_true;
    }
    return b_false;
}

/* the name that s ends with; empty if it ends with something else */
internal String8 last_name(String8 s) {
    usize b = s.size;
    while (b && name_char(s.str[b - 1]))
        b--;
    return Str8Skip(s, b);
}

/* s from its first word on, without `pub`, `pub(crate)` and the like */
internal String8 past_marks(String8 s) {
    for (;;) {
        s = Str8Trim(s);
        usize n = 0;
        while (n < s.size && name_char(s.str[n]))
            n++;
        if (!one_of(Str8Prefix(s, n), Str8Lit("pub unsafe default const async auto")))
            return s;
        s = Str8Skip(s, n);
        if (s.size && s.str[0] == '(') {
            while (s.size && s.str[0] != ')')
                s = Str8Skip(s, 1);
            s = Str8Skip(s, s.size ? 1 : 0);
        }
    }
}

/* Rust: the head of the `impl` or `trait` whose block s, a file up to somewhere, ends in; empty if it ends in another, or in none */
internal String8 impl_head(String8 s) {
    u32 depth = 0;
    usize open = s.size;
    for (usize i = s.size; i-- > 0 && open == s.size;) {
        b32 quoted = i && i + 1 < s.size && s.str[i - 1] == '\'' && s.str[i + 1] == '\'';
        if (quoted)
            continue;
        if (s.str[i] == '}')
            depth++;
        else if (s.str[i] == '{' && !depth)
            open = i;
        else if (s.str[i] == '{')
            depth--;
    }
    if (open == s.size)
        return (String8){ 0 };

    /* a head may go over several lines: up to the one that begins it */
    for (usize end = open, b = open;; end = --b) {
        while (b && s.str[b - 1] != '\n')
            b--;
        String8 line = Str8Trim(Str8Substr(s, b, end)), head = past_marks(Str8Substr(s, b, open));
        usize n = 0;
        while (n < head.size && name_char(head.str[n]))
            n++;
        String8 word = Str8Prefix(head, n);
        if (one_of(word, Str8Lit("impl trait")))
            return head;
        if (!b || one_of(word, Str8Lit("fn mod")) || (end != open && !line.size) || begins_with(line, Str8Lit("}")))
            return (String8){ 0 };
    }
}

/* Rust: the X of `impl X {`, `impl<T: A> a::X<T> {` and `impl A for X {` */
internal String8 impl_type(String8 head) {
    if (!begins_with(head, Str8Lit("impl")))
        return (String8){ 0 };
    String8 s = Str8Trim(Str8Skip(head, 4));
    usize type = 0, end = 0;
    u32 depth = 0;
    b32 generic = s.size && s.str[0] == '<';
    for (usize i = 0; i < s.size; i++) {
        u8 c = s.str[i];
        if (c == '<' || c == '(' || c == '[')
            depth++;
        else if (depth && (c == ')' || c == ']' || (c == '>' && s.str[i - 1] != '-')))
            depth--;
        if (generic && !depth) {
            generic = b_false;
            type = i + 1;
        }
        if (!depth && begins_with(Str8Skip(s, i), Str8Lit(" for ")))
            type = i + 5;
    }
    s = Str8Trim(Str8Skip(s, type));
    while (s.size && (s.str[0] == '&' || s.str[0] == '\'' || begins_with(s, Str8Lit("mut ")) ||
                      begins_with(s, Str8Lit("dyn ")))) {
        usize n = 1; /* a reference, how long it lives, `mut` */
        while (s.str[0] != '&' && n < s.size && name_char(s.str[n]))
            n++;
        s = Str8Trim(Str8Skip(s, n));
    }
    while (end < s.size && (name_char(s.str[end]) || s.str[end] == ':'))
        end++;
    return last_name(Str8Prefix(s, end));
}

/* does `x, f as g, h` make the name known? (`f as g` makes g known) */
internal b32 import_makes(String8 list, String8 name) {
    for (usize i = 0; name.size && i + name.size <= list.size; i++) {
        String8 rest = Str8Skip(list, i);
        if (!begins_with(rest, name) || (i && (name_char(list.str[i - 1]) || list.str[i - 1] == '.')))
            continue;
        rest = Str8Skip(rest, name.size);
        if (rest.size && (name_char(rest.str[0]) || rest.str[0] == ':'))
            continue;
        if (!begins_with(rest, Str8Lit(" as ")))
            return b_true;
    }
    return b_false;
}

/* Python and Rust: is the name imported by a line of the function itself? */
internal b32 imported_inside(Lines *l, Node const *n, b32 python) {
    u32 end = edit_line(n->line1);
    for (u32 k = edit_line(n->line0); k <= end; k++) {
        String8 line = lines_get(l, k, k), rest = Str8Trim(line);
        String8 word = python ? Str8Lit("import ") : Str8Lit("use ");
        if (python && !begins_with(rest, word) && !begins_with(rest, Str8Lit("from ")))
            continue;
        for (usize i = 0; i + word.size <= line.size; i++) {
            if ((i && name_char(line.str[i - 1])) || !begins_with(Str8Skip(line, i), word))
                continue;
            /* to its end: `;`, or `)` where it is in brackets */
            String8 list = Str8Skip(lines_get(l, k, end), i + word.size);
            u8 stop = !python ? ';' : list.size && list.str[0] == '(' ? ')' : '\n';
            usize to = 0;
            while (to < list.size && list.str[to] != stop)
                to++;
            if (import_makes(Str8Prefix(list, to), n->name))
                return b_true;
            break;
        }
    }
    return b_false;
}

/* where f is defined, or is named inside itself */
typedef struct {
    String8 ext;    /* the file's, without the dot */
    String8 file;   /* all of the file before it */
    String8 before; /* on its line, before it */
    String8 last;   /* before it, over lines, up to what isn't blank */
    String8 after;  /* on its line, after it */
} Spot;

internal Spot spot_of(Lines *l, String8 path, Ref const *r) {
    Spot p = { 0 };
    p.ext = Str8Skip(path, path_no_ext(path).size);
    p.ext = Str8Skip(p.ext, p.ext.size ? 1 : 0);
    String8 line = lines_get(l, edit_line(r->line), edit_line(r->line));
    usize col = Min(r->col ? r->col - 1 : 0, line.size);
    p.before = Str8Prefix(line, col);
    p.after = Str8Skip(line, Min(col + r->name.size, line.size));
    p.file = Str8Prefix(l->text, line.size ? (usize)(line.str - l->text.str) + col : 0);
    p.last = Str8Trim(p.file);
    return p;
}

/* where the definition's name is written */
internal Spot spot_defined(Edit *e, u32 at, Lines *l, String8 path) {
    Index *ix = e->ix;
    for (u32 i = 0; i < ix->ref_count; i++) {
        Ref *r = ref_of(ix, i);
        if (r->dst == at && own_name(r) && Str8Match(r->name, node_of(ix, at)->name))
            return spot_of(l, path, r);
    }
    return (Spot){ 0 };
}

/* `f = 1` and `f: 1`: an argument's name, or a field's, is another than the function's */
internal b32 names_a_field(Spot *p) {
    String8 next = Str8Trim(p->after);
    u8 c = next.size ? next.str[0] : 0, d = next.size > 1 ? next.str[1] : 0,
       was = p->last.size ? p->last.str[p->last.size - 1] : 0;
    b32 in_a_list = was == '(' || was == '{' || was == ',';
    if (c == '=' && d != '=' && d != '>' && d != '~') {
        if (one_of(p->ext, Str8Lit("lua")))
            return in_a_list; /* (`f = nil` is f) */
        return !one_of(p->ext, Str8Lit("js jsx mjs cjs ts tsx mts cts nix"));
    }
    return c == ':' && d != ':' && in_a_list && one_of(p->ext, Str8Lit("cs swift go rs php"));
}

/* does what stands before it say that a type follows? A function is none */
internal b32 names_a_type(Spot *p) {
    String8 next = Str8Trim(p->after), s = p->last;
    if (!one_of(p->ext, Str8Lit("ts tsx mts cts")) || begins_with(next, Str8Lit("(")))
        return b_false;
    if (one_of(last_name(s), Str8Lit("as is extends implements satisfies keyof")))
        return b_true;
    return ends_with(s, Str8Lit(":")) || ends_with(s, Str8Lit("<")) ||
           (ends_with(s, Str8Lit("|")) && !ends_with(s, Str8Lit("||"))) ||
           (ends_with(s, Str8Lit("&")) && !ends_with(s, Str8Lit("&&")));
}

/* Is it a method in a language where a method is never called without what it is of? A bare f is another f there. */
internal b32 bare_is_another(Edit *e, u32 at, Spot *p, Spot *defined) {
    u32 up = node_of(e->ix, at)->parent;
    Node *in = up == NONE ? 0 : node_of(e->ix, up);
    if (one_of(p->ext, Str8Lit("py pyi"))) /* (but `@size.setter` is of the size before it) */
        return in && is_kind(in, "class") && !ends_with(p->last, Str8Lit("@"));
    if (one_of(p->ext, Str8Lit("php")))
        return in && !is_kind(in, "file") && !is_kind(in, "namespace");
    if (one_of(p->ext, Str8Lit("go")))
        return owner_written(e, at).size > 0;
    if (one_of(p->ext, Str8Lit("rs")))
        return impl_head(defined->file).size > 0;
    return b_false;
}

typedef enum {
    Itself_Not,
    Itself_Yes,
    Itself_Unknown, /* x.f() in f: x may be another of its kind, or something else that has an f */
} Itself;

/* a function f is written inside f, and nothing before it says whose: is it f that is meant? */
internal Itself bare_itself(Edit *e, u32 at, Lines *l, Spot *p, Spot *defined) {
    Node *n = node_of(e->ix, at);
    b32 python = one_of(p->ext, Str8Lit("py pyi"));
    if (ends_with(p->before, Str8Lit("\\")) && one_of(p->ext, Str8Lit("php")))
        return Itself_Not;
    if (names_a_field(p) || bare_is_another(e, at, p, defined))
        return Itself_Not;
    if ((python || one_of(p->ext, Str8Lit("rs"))) && imported_inside(l, n, python))
        return Itself_Not;
    return names_a_type(p) ? Itself_Unknown : Itself_Yes;
}

/* f is written inside f: is it f that is meant? By what stands before it, after it, and where f is defined. Where it isn't clear, not: to
 * rename what is something else breaks what was right */
internal Itself itself_at(Edit *e, u32 at, Ref const *r) {
    Index *ix = e->ix;
    Node *n = node_of(ix, at);
    u32 file = file_of(ix, at);
    if (file == NONE)
        return Itself_Unknown;
    String8 path = path_node(node_of(ix, file)).s;
    Lines l = lines_of(e->arena, text_of(e, path_node(node_of(ix, file))));
    Spot p = spot_of(&l, path, r), defined = spot_defined(e, at, &l, path);
    String8 s = p.before, next = Str8Trim(p.after);
    b32 rust = one_of(p.ext, Str8Lit("rs")), function = is_function(n);

    /* `f::x` and `f!()` are a module and a macro; a field in Java and PHP has names of its own */
    if (function && rust &&
        ((begins_with(p.after, Str8Lit("::")) && !begins_with(p.after, Str8Lit("::<"))) ||
         (begins_with(p.after, Str8Lit("!")) && !begins_with(p.after, Str8Lit("!=")))))
        return Itself_Not;
    if (function && one_of(p.ext, Str8Lit("java php")) && !begins_with(next, Str8Lit("(")) &&
        !(ends_with(s, Str8Lit("::")) && one_of(p.ext, Str8Lit("java"))))
        return Itself_Not;
    if (one_of(p.ext, Str8Lit("php")) && ends_with(s, Str8Lit("$")))
        return Itself_Not;
    if (one_of(p.ext, Str8Lit("clj cljs cljc")) && ends_with(s, Str8Lit("/")))
        return Itself_Not;
    /* `let f x = f x`, without `rec`: the f before it */
    if (one_of(p.ext, Str8Lit("ml mli sml sig fun v")) &&
        one_of(last_name(defined.last), Str8Lit("let val nonrec Definition")))
        return Itself_Not;
    if (function && one_of(p.ext, Str8Lit("py pyi")) &&
        (begins_with(Str8Trim(s), Str8Lit("from ")) || begins_with(Str8Trim(s), Str8Lit("import "))))
        return Itself_Not;

    b32 colons = ends_with(s, Str8Lit("::")), lua = one_of(p.ext, Str8Lit("lua"));
    if (colons || ends_with(s, Str8Lit("->")))
        s = Str8Chop(s, 2);
    else if ((ends_with(s, Str8Lit(".")) && !ends_with(s, Str8Lit(".."))) || (lua && ends_with(s, Str8Lit(":"))))
        s = Str8Chop(s, 1);
    else
        return function ? bare_itself(e, at, &l, &p, &defined) : Itself_Yes;
    if (colons && is_cpp(path_read(path)))
        return Itself_Yes; /* (whose it is was known when it was matched) */
    if (ends_with(s, Str8Lit("super()")))
        return Itself_Not;
    if (colons && rust) { /* X::<T>::f */
        s = Str8Prefix(s, bracket_start(s, '<', '>'));
        s = ends_with(s, Str8Lit("::")) ? Str8Chop(s, 2) : s;
    }

    /* all of a.b.c, or it is no name alone */
    usize b = s.size;
    while (b && (name_char(s.str[b - 1]) || s.str[b - 1] == '.' || s.str[b - 1] == '$' || s.str[b - 1] == '@'))
        b--;
    String8 x = Str8Skip(s, b), before = Str8Prefix(s, b);
    if (ends_with(before, Str8Lit("->")) || ends_with(before, Str8Lit("::")))
        x = (String8){ 0 };
    if (rust && colons && Str8Match(x, Str8Lit("self"))) /* the module's */
        return bare_itself(e, at, &l, &p, &defined);
    if (one_of(x, Str8Lit("self this $this Self static cls __MODULE__")))
        return Itself_Yes;
    if (one_of(x, Str8Lit("super parent base")) || ends_with(x, Str8Lit(".super")))
        return Itself_Not;
    if (x.size && n->parent != NONE && !is_kind(node_of(ix, n->parent), "file") &&
        Str8Match(x, node_of(ix, n->parent)->name))
        return Itself_Yes;
    String8 owner = owner_written(e, at); /* `M.` in Lua; `(a *A)` in Go */
    if (x.size && Str8Match(x, Str8Chop(owner, 1)))
        return Itself_Yes;
    if (one_of(p.ext, Str8Lit("go"))) {
        String8 rest = owner, name = Str8Eat(&rest, ' ');
        if (!owner.size)
            return Itself_Not; /* a function of a package is not called so: that is another package's */
        if (x.size && Str8Match(x, Str8Skip(name, 1)))
            return Itself_Yes;
    }
    if (colons)
        return rust && x.size && Str8Match(x, impl_type(impl_head(defined.file))) ? Itself_Yes : Itself_Not;
    return Itself_Unknown;
}

/* a rename that would change only a part of what has to change isn't begun */
internal b32 renamed_whole(Edit *e, u32 at) {
    Node *n = node_of(e->ix, at);
    if (!is_function(n))
        return b_true;
    if (declared_unseen(e, at))
        return fail(e, "%.*s is declared in its class too; rename it in the editor", n->name);
    u32 boxes = overload_boxes(e, at);
    if (boxes > 1)
        return fail(e, "%.*s functions have this name; rename them in the editor", Str8U64(e->arena, boxes));
    return b_true;
}

internal b32 op_rename(Edit *e, Id id, String8 hash, String8 name) {
    Index *ix = e->ix;
    u32 at = node_checked(e, id, hash);
    if (at == NONE)
        return b_false;
    Node *n = node_of(ix, at);
    if (!name.size)
        return fail(e, "a name is needed%.*s", Str8Lit(""));
    b32 on_disk = is_kind(n, "file") || is_kind(n, "dir");
    for (usize i = 0; i < name.size; i++) {
        /* a file's name may have a space in it; at its ends it is a slip */
        b32 inside = i > 0 && i + 1 < name.size;
        if (name.str[i] < ' ' || name.str[i] == '/' || (name.str[i] == ' ' && !(on_disk && inside)))
            return fail(e, "%.*s is not a name", name);
    }
    if (Str8Match(name, n->name))
        return fail(e, "it is already called %.*s", name);

    if (on_disk) {
        if (n->parent == NONE)
            return fail(e, "the project itself cannot be renamed%.*s", Str8Lit(""));
        String8 up = path_up(path_node(n)).s;
        Path dest = path_read(up.size ? Str8Cat3(e->arena, up, Str8Lit("/"), name) : name);
        if (!dest.s.size)
            return fail(e, "%.*s is not a name", name);
        if (exists_on_disk(e, dest))
            return fail(e, "%.*s is already there", dest.s);
        e->now = id_path(dest);
        return move_tree(e, at, path_node(n), dest) && fix_imports(e, path_node(n), dest);
    }

    /* every place the name is written and was matched to this node */
    String8 old = n->name;
    if (!old.size)
        return fail(e, "%.*s has no name", id.s);
    if (!renamed_whole(e, at))
        return b_false;
    NodeArray files = { 0 };
    for (u32 i = 0; i < ix->ref_count; i++) {
        Ref *r = ref_of(ix, i);
        if (r->dst != at || !Str8Match(r->name, old))
            continue;
        u32 f = file_of(ix, r->src);
        u32 k = 0;
        while (k < files.count && files.v[k] != f)
            k++;
        if (k == files.count && f != NONE)
            NodeArrayPush(e->arena, &files, f);
    }
    if (!files.count)
        return fail(e, "the frontend did not say where %.*s is written", old);
    b32 at_definition = b_false;
    for (u32 k = 0; k < files.count; k++) {
        Sites sites = { 0 };
        for (u32 i = 0; i < ix->ref_count; i++) {
            Ref *r = ref_of(ix, i);
            if (r->dst != at || !Str8Match(r->name, old) || file_of(ix, r->src) != files.v[k])
                continue;
            Itself itself = named_inside(r) ? itself_at(e, at, r) : Itself_Yes;
            if (itself == Itself_Unknown && !e->unsure++)
                e->unsure_line = r->line;
            if (itself != Itself_Yes)
                continue;
            SitesPush(e->arena, &sites, (Site){ edit_line(r->line), r->col });
            if (own_name(r))
                at_definition = b_true;
        }
        SiteSliceSort(SitesView(sites), cmp_site);
        Path path = path_node(node_of(ix, files.v[k]));
        String8 text = text_of(e, path);
        for (u32 s = 0; s < sites.count; s++) {
            if (s && sites.v[s].line == sites.v[s - 1].line && sites.v[s].col == sites.v[s - 1].col)
                continue;
            Lines l = lines_of(e->arena, text);
            if (sites.v[s].line < 1 || sites.v[s].line > l.count)
                continue;
            usize pos = l.at.v[sites.v[s].line - 1] + sites.v[s].col - 1;
            if (pos + old.size > text.size || !Str8Match(Str8Substr(text, pos, pos + old.size), old))
                continue;
            if (pos + old.size < text.size && name_char(text.str[pos + old.size]) && name_char(old.str[old.size - 1]))
                continue;
            text = Str8Cat3(e->arena, Str8Prefix(text, pos), name, Str8Skip(text, pos + old.size));
        }
        if (!change(e, path, text, b_false, b_false))
            return b_false;
    }
    if (!at_definition)
        return fail(e, "the frontend did not say where %.*s is defined", old);
    /* the id it will have: the old one with its last name replaced */
    e->now.s = Str8Cat2(e->arena, Str8Chop(n->id, old.size), name);
    return b_true;
}

internal b32 op_new(Edit *e, String8 what, String8 said, String8 text) {
    Path path = path_read(said);
    if (!path.s.size)
        return fail(e, "%.*s is not a path inside the project", said);
    if (exists_on_disk(e, path))
        return fail(e, "%.*s is already there", path.s);
    e->now = id_path(path);
    if (Str8Match(what, Str8Lit("dir")))
        return change(e, path, (String8){ 0 }, b_false, b_true);
    return change(e, path, text, b_false, b_false);
}

/* ---- applying ---- */

internal void emit(Out *o, char const *op, Path a, String8 b, b32 has_b) {
    OutStr(o, Str8Literal(op));
    OutStr(o, Str8Lit("\t"));
    OutField(o, a.s);
    if (has_b) {
        OutStr(o, Str8Lit("\t"));
        OutField(o, b);
    }
    OutStr(o, Str8Lit("\n"));
}

/* What an operation leaves at a path, for the undo to be held against:
 * the hash of the file's bytes, or `-` where it leaves no file. An undo
 * is done only if that is still what is there: what someone else wrote
 * since is not written over. */
internal String8 left_there(Edit *e, Change *c) {
    if (c->remove)
        return Str8Lit("-");
    return HashToHex(e->arena, HashBytes(c->text));
}

/* put PATH TEXT MODE NOW [OTHER]: a file as it was, with who may read, write and
 * run it (octal, the nine bits), if what is there is still NOW. OTHER: the file in whose
 * place it comes back, if that was moved: whoever may read, write and run that by then */
internal void emit_put(Out *o, Path path, String8 text, u32 mode, String8 now, Path other) {
    OutStr(o, Str8Lit("put\t"));
    OutField(o, path.s);
    OutStr(o, Str8Lit("\t"));
    OutField(o, text);
    OutStr(o, Str8Lit("\t"));
    if (mode)
        OutF(o, "%o", mode & 0777);
    OutStr(o, Str8Lit("\t"));
    OutField(o, now);
    if (other.s.size) {
        OutStr(o, Str8Lit("\t"));
        OutField(o, other.s);
    }
    OutStr(o, Str8Lit("\n"));
}

/* op A B [OTHER] */
internal void emit_other(Out *o, char const *op, Path a, String8 b, Path other) {
    String8 fields[] = { Str8Literal(op), a.s, b, other.s };
    for (u32 i = 0; i < (other.s.size ? 4u : 3u); i++) {
        if (i)
            OutStr(o, Str8Lit("\t"));
        OutField(o, fields[i]);
    }
    OutStr(o, Str8Lit("\n"));
}

/* the mode a `put` or a `mkdir` names: the bits in `may`, and nothing of what else a mode can say (an undo is text,
 * and texts get edited) */
internal u32 mode_read(String8 field, u32 may) {
    u32 mode = 0;
    for (usize i = 0; i < field.size; i++) {
        if (field.str[i] < '0' || field.str[i] > '7')
            return 0;
        mode = mode * 8 + (u32)(field.str[i] - '0');
    }
    return mode & may;
}

/* A directory an operation may take away (one it removes, or whose last file goes), and who might enter it */
typedef struct {
    Path path;
    u32 mode;
} DirWas;

Slice(DirsWas, DirWas);
GrowingArray(DirsWasArray, DirsWas, DirWas);

internal int cmp_dir_was(void const *a, void const *b) {
    DirWas const *x = a, *y = b;
    return Str8Cmp(x->path.s, y->path.s);
}

/* those there are before the writing, each once, a directory before what is in it */
internal DirsWas dirs_before(Edit *e, Full root) {
    DirsWasArray dirs = { 0 };
    for (u32 i = 0; i < e->changes.count; i++) {
        Change *c = &e->changes.v[i];
        if (!c->remove)
            continue;
        for (Path up = c->is_dir ? c->path : path_up(c->path); up.s.size; up = path_up(up))
            DirsWasArrayPush(e->arena, &dirs, (DirWas){ .path = up });
    }
    DirsWasSort(DirsWasArrayView(dirs), cmp_dir_was);

    u32 kept = 0;
    for (u32 i = 0; i < dirs.count; i++) {
        Path path = dirs.v[i].path;
        if (kept && same_path(dirs.v[kept - 1].path, path))
            continue;
        OS_Stat st = disk_stat(full_of(e->arena, root, path));
        if (st.kind == OS_Kind_Dir)
            dirs.v[kept++] = (DirWas){ path, st.mode };
    }
    DirsWasArrayCut(&dirs, kept);
    return DirsWasArrayView(dirs);
}

/* The folder that has taken the place of one that is gone: a file of it was written as the same file of another, new
 * one. (In a folder that was there before, it only came to others.) Empty if there is none. */
internal Path dir_became(Edit *e, Full root, Path dir, b32 primitive) {
    for (u32 i = 0; i < e->changes.count; i++) {
        Change *c = &e->changes.v[i];
        if (!c->remove || c->to.s.size < c->path.s.size - dir.s.size || c->path.s.size <= dir.s.size ||
            !Str8Match(Str8Prefix(c->path.s, dir.s.size), dir.s) || c->path.s.str[dir.s.size] != '/')
            continue;
        String8 in = Str8Skip(c->path.s, dir.s.size);
        Path became = path_new(Str8Chop(c->to.s, in.size));
        if (!became.s.size || !Str8Match(Str8Skip(c->to.s, became.s.size), in))
            continue;
        Full full = full_of(e->arena, root, became);
        b32 made = primitive; /* (an undo makes its folders with a line of their own, before) */
        for (MadeDir *d = e->made; d && !made; d = d->next)
            made = Str8Match(d->full.s, full.s);
        if (made)
            return became;
    }
    return (Path){ 0 };
}

/* mkdir PATH MODE [OTHER] for each of them that is gone now: what makes them again as they were */
internal void emit_dirs_gone(Edit *e, Out *o, Full root, DirsWas dirs, b32 primitive) {
    for (u32 i = 0; i < dirs.count; i++) {
        if (disk_stat(full_of(e->arena, root, dirs.v[i].path)).kind == OS_Kind_None)
            emit_other(o, "mkdir", dirs.v[i].path, Str8F(e->arena, "%o", dirs.v[i].mode),
                       dir_became(e, root, dirs.v[i].path, primitive));
    }
}

/* The directories of a file to be written, those that aren't there. For a
 * file moved with its folder, each as the one it was in: a folder only its
 * owner may enter isn't opened to others by a rename. Its owner may write
 * in each until the end, or it couldn't be filled, nor be taken away again. */
internal void make_dirs_of(Edit *e, Full root, Path path, Path from) {
    Path dir = path_up(path), from_dir = path_up(from);
    Full full = full_of(e->arena, root, dir);
    if (!dir.s.size || disk_stat(full).kind != OS_Kind_None)
        return;
    make_dirs_of(e, root, dir, from_dir);
    disk_dirs(full);
    MadeDir *made = PushStruct(e->arena, MadeDir);
    *made = (MadeDir){ e->made, full, 0 };
    e->made = made;
    if (!from_dir.s.size)
        return;
    OS_Stat was = disk_stat(full_of(e->arena, root, from_dir));
    if (was.kind != OS_Kind_Dir)
        return;
    disk_mode(full, was.mode | 0700);
    if ((was.mode & 0700) != 0700)
        made->closed = was.mode;
}

internal void remove_empty_dirs(Edit *e, Path path) {
    /* a directory that lost its last file goes too, as git would have it */
    Arena *arena = e->arena;
    for (Path up = path_up(path); up.s.size; up = path_up(up)) {
        Full full = full_of(arena, root_of(e), up);
        if (OS_DirListKinds(arena, full.s).count)
            break;
        if (!disk_remove(full))
            break;
    }
}

/* The changes made on disk: directories, files, then removals (files
 * before their directories). False at the first that can't be made; those
 * made before it are marked (written), for changes_put_back. */
internal b32 changes_write(Edit *e, Full root) {
    for (u32 i = 0; i < e->changes.count; i++) {
        Change *c = &e->changes.v[i];
        b32 a_new_dir = c->is_dir && !c->remove;
        if (!a_new_dir)
            continue;
        make_dirs_of(e, root, c->path, (Path){ 0 });
        if (!disk_dirs(full_of(e->arena, root, c->path)))
            return fail(e, "cannot make %.*s", c->path.s);
        c->written = b_true;
        if (c->mode && c->was == OS_Kind_None)
            disk_mode(full_of(e->arena, root, c->path), c->mode);
    }
    for (u32 i = 0; i < e->changes.count; i++) {
        Change *c = &e->changes.v[i];
        if (c->is_dir || c->remove)
            continue;
        Full full = full_of(e->arena, root, c->path);
        make_dirs_of(e, root, c->path, c->from);
        if (!disk_write(full, c->text))
            return fail(e, "cannot write %.*s", c->path.s);
        c->written = b_true;
        if (c->mode)
            disk_mode(full, c->mode);
    }
    for (u32 i = 0; i < e->changes.count; i++) {
        Change *c = &e->changes.v[i];
        if (c->is_dir || !c->remove || c->was == OS_Kind_None)
            continue;
        if (!disk_remove(full_of(e->arena, root, c->path)))
            return fail(e, "cannot remove %.*s", c->path.s);
        c->written = b_true;
    }
    for (u32 i = 0; i < e->changes.count; i++) {
        Change *c = &e->changes.v[i];
        if (c->is_dir && c->remove && disk_remove(full_of(e->arena, root, c->path)))
            c->written = b_true; /* (one that still holds something stays, as before) */
    }
    for (u32 i = 0; i < e->changes.count; i++) {
        if (!e->changes.v[i].is_dir && e->changes.v[i].remove)
            remove_empty_dirs(e, e->changes.v[i].path);
    }
    for (MadeDir *d = e->made; d; d = d->next) /* the last made first: what is in one before it */
        if (d->closed)
            disk_mode(d->full, d->closed);
    return b_true;
}

/* An edit is all of its files or none. The writing failed part way: each
 * change that was made is taken back, the last first, from what was read
 * before the writing began. If that fails too, the message says which
 * files are not as they were, and `undo` has what makes them so. */
internal void changes_put_back(Edit *e, Full root, Out *undo) {
    Out stuck = OutMake();
    Out dirs_back = OutMake(), files_back = OutMake(), rm_back = OutMake();
    for (u32 i = e->changes.count; i-- > 0;) {
        Change *c = &e->changes.v[i];
        if (!c->written)
            continue;
        Full full = full_of(e->arena, root, c->path);
        b32 back = b_true;
        if (c->is_dir && c->remove) {
            back = disk_dirs(full);
            if (back && c->was_mode)
                disk_mode(full, c->was_mode);
        } else if (c->is_dir) {
            if (c->was == OS_Kind_None)
                disk_remove(full); /* (not empty by now: it stays, and holds what could not be put back) */
        } else if (c->was == OS_Kind_File) {
            OS_MakeDirs(Str8PathDir(full.s));
            back = disk_write(full, c->before); /* it was changed, or removed */
            if (back && c->was_mode)
                disk_mode(full, c->was_mode);
        } else {
            back = disk_remove(full); /* it was new */
        }
        if (back)
            continue;
        OutF(&stuck, "%s%.*s", OutString(&stuck).size ? ", " : "", Str8Expand(c->path.s));
        if (c->is_dir)
            emit(&dirs_back, "mkdir", c->path, Str8F(e->arena, "%o", c->was_mode), b_true);
        else if (c->was == OS_Kind_File)
            emit_put(&files_back, c->path, c->before, c->was_mode, left_there(e, c), (Path){ 0 });
        else
            emit(&rm_back, "del", c->path, left_there(e, c), b_true);
    }
    for (MadeDir *d = e->made; d; d = d->next)
        disk_remove(d->full); /* (one that holds what could not be put back stays) */
    if (undo) {
        OutStr(undo, OutString(&dirs_back));
        OutStr(undo, OutString(&files_back));
        OutStr(undo, OutString(&rm_back));
    }
    ArenaRelease(dirs_back.arena);
    ArenaRelease(files_back.arena);
    ArenaRelease(rm_back.arena);
    if (OutString(&stuck).size)
        e->error = Str8F(e->arena, "%.*s; and these could not be put back as they were: %.*s", Str8Expand(e->error),
                         Str8Expand(OutString(&stuck)));
    else
        e->error = Str8F(e->arena, "%.*s: nothing was changed", Str8Expand(e->error));
    ArenaRelease(stuck.arena);
}

/* Folders that were to go (renamed, moved, removed) and are still there, and
 * why, in words; empty if there are none. Mostly it is what the map doesn't
 * show that is still in them, as git ignores it; else the folder they are in
 * can't be written. */
internal String8 folders_left(Edit *e, Full root) {
    PathArray left = { 0 };
    for (u32 i = 0; i < e->changes.count; i++) {
        Change *c = &e->changes.v[i];
        if (c->is_dir && c->remove && !c->written && disk_stat(full_of(e->arena, root, c->path)).kind == OS_Kind_Dir)
            PathArrayPush(e->arena, &left, c->path);
    }
    if (!left.count)
        return (String8){ 0 };

    b32 unseen = b_false;
    for (u32 i = 0; i < left.count && !unseen; i++) {
        u32 known = 0; /* of what is in it: folders that were to go, too */
        for (u32 k = 0; k < left.count; k++)
            known += same_path(path_up(left.v[k]), left.v[i]);
        unseen = OS_DirListKinds(e->arena, full_of(e->arena, root, left.v[i]).s).count > known;
    }
    Path outermost = left.v[left.count - 1]; /* a folder's change comes after those of what is in it */
    if (unseen)
        return Str8F(e->arena, "what the map doesn't show stays in %.*s", Str8Expand(outermost.s));
    return Str8F(e->arena, "the empty folder %.*s could not be removed", Str8Expand(outermost.s));
}

/* what a line of an undo brings its file or folder back in the place of, as it is now: somebody may have closed it to
 * others since */
internal OS_Stat other_now(Edit *e, Path other) {
    if (!other.s.size)
        return (OS_Stat){ 0 };
    return disk_stat(full_of(e->arena, root_of(e), other));
}

internal b32 plain_verb(String8 verb) {
    return Str8Match(verb, Str8Lit("put")) || Str8Match(verb, Str8Lit("del")) || Str8Match(verb, Str8Lit("mkdir")) ||
           Str8Match(verb, Str8Lit("rmdir"));
}

/* a line's fields, unescaped, those missing empty; how many it has */
#define OP_FIELDS 6
typedef struct {
    String8 v[OP_FIELDS];
} OpFields;
internal u32 op_fields(Edit *e, String8 line, OpFields *f) {
    u32 nf = 0;
    if (line.size && line.str[line.size - 1] == '\r')
        line = Str8Chop(line, 1);
    while (nf < OP_FIELDS) {
        b32 last = Str8FindByte(line, '\t') == STR8_NOT_FOUND;
        f->v[nf++] = Str8Unescape(e->arena, Str8Eat(&line, '\t'));
        if (last)
            break;
    }
    for (u32 i = nf; i < OP_FIELDS; i++)
        f->v[i] = (String8){ 0 };
    return nf;
}

internal b32 change_of(Edit *e, Path path) {
    for (u32 i = 0; i < e->changes.count; i++)
        if (same_path(e->changes.v[i].path, path))
            return b_true;
    return b_false;
}

/* one of the plain file operations: a change to be written with the others */
internal b32 op_plain(Edit *e, OpFields *f) {
    String8 verb = f->v[0];
    Path path = path_read(f->v[1]);
    b32 ok = b_false;
    if (Str8Match(verb, Str8Lit("put"))) {
        ok = path.s.size ? change(e, path, f->v[2], b_false, b_false)
                         : fail(e, "%.*s is not a path inside the project", f->v[1]);
        if (ok) {
            Change *put = &e->changes.v[e->changes.count - 1]; /* put PATH TEXT [MODE [NOW [OTHER]]] */
            Path from = path_read(f->v[5]);
            OS_Stat other = other_now(e, from);
            put->mode = other.kind == OS_Kind_File ? other.mode & 0777 : mode_read(f->v[3], 0777);
            put->expect = f->v[4];
            put->from = from;
        }
    } else if (Str8Match(verb, Str8Lit("del"))) {
        ok = path.s.size ? change(e, path, (String8){ 0 }, b_true, b_false)
                         : fail(e, "%.*s is not a path inside the project", f->v[1]);
        if (ok) {
            Change *del = &e->changes.v[e->changes.count - 1]; /* del PATH [NOW [OTHER]] */
            del->expect = f->v[2];
            del->to = path_read(f->v[3]);
        }
    } else if (Str8Match(verb, Str8Lit("mkdir"))) {
        ok = path.s.size ? change(e, path, (String8){ 0 }, b_false, b_true)
                         : fail(e, "%.*s is not a path inside the project", f->v[1]);
        if (ok) { /* mkdir PATH [MODE [OTHER]] */
            OS_Stat other = other_now(e, path_read(f->v[3]));
            u32 mode = mode_read(f->v[2], 03777);
            e->changes.v[e->changes.count - 1].mode =
                other.kind == OS_Kind_Dir && (mode & other.mode) ? mode & other.mode : mode;
        }
    } else if (Str8Match(verb, Str8Lit("rmdir"))) {
        ok = path.s.size ? change(e, path, (String8){ 0 }, b_true, b_true)
                         : fail(e, "%.*s is not a path inside the project", f->v[1]);
    }
    return ok;
}

/* Several plain lines are written in the order of changes_write: files, then removals. If that was broken off (this program was
 * killed) and the same is asked again, the first of them are done and the others are not: those are not refused for being as
 * asked, or the texts of the others would never come back. One done out of that order is somebody else's doing */
internal void done_before(Edit *e, Full root) {
    for (b32 removals = 0; removals < 2; removals++) {
        for (u32 i = 0; i < e->changes.count; i++) {
            Change *c = &e->changes.v[i];
            if (c->is_dir || c->remove != removals)
                continue;
            Full full = full_of(e->arena, root, c->path);
            OS_Stat st = disk_stat(full);
            c->done = removals ? st.kind == OS_Kind_None
                               : st.kind == OS_Kind_File && st.size == c->text.size &&
                                     Str8Match(OS_FileRead(e->arena, full.s), c->text);
            if (!c->done)
                return;
        }
    }
}

#define CBELT_UNSAFE "the project and its index are the caller's, and there until the edit is over"
internal Edit edit_make(Project *p, Index *ix, Arena *arena) {
    return (Edit){ .p = p, .ix = ix, .arena = arena };
}
#undef CBELT_UNSAFE

b32 Code_Edit(Project *p, Index *ix, String8 op, Out *undo, Out *message, Out *now) {
    Arena *arena = ArenaAlloc(GB(8));
    Edit ed = edit_make(p, ix, arena);
    Edit *e = &ed;
    b32 ok = b_false;

    OpFields f = { 0 };
    while (op.size && (op.str[op.size - 1] == '\n' || op.str[op.size - 1] == '\r'))
        op = Str8Chop(op, 1);
    String8 more = op, line = Str8Eat(&more, '\n'); /* more: the lines after the first, of the plain ones alone */
    u32 nf = op_fields(e, line, &f);
    String8 verb = f.v[0];
    b32 primitive = b_false;

    if (Str8Match(verb, Str8Lit("move")) && nf >= 4)
        ok = op_move(e, (Id){ f.v[1] }, f.v[2], (Id){ f.v[3] }, (Id){ f.v[4] });
    else if (Str8Match(verb, Str8Lit("remove")) && nf >= 2)
        ok = op_remove(e, (Id){ f.v[1] }, f.v[2]);
    else if (Str8Match(verb, Str8Lit("rename")) && nf >= 4)
        ok = op_rename(e, (Id){ f.v[1] }, f.v[2], f.v[3]);
    else if (Str8Match(verb, Str8Lit("write")) && nf >= 4)
        ok = op_write(e, (Id){ f.v[1] }, f.v[2], f.v[3]);
    else if (Str8Match(verb, Str8Lit("insert")) && nf >= 4)
        ok = op_insert(e, (Id){ f.v[1] }, (Id){ f.v[2] }, f.v[3]);
    else if (Str8Match(verb, Str8Lit("new")) && nf >= 3)
        ok = op_new(e, f.v[1], f.v[2], f.v[3]);
    /* the plain file operations undo is written in */
    else if (plain_verb(verb) && nf >= 2) {
        primitive = b_true;
        ok = op_plain(e, &f);
        while (ok && more.size) { /* several of these are one operation: all of them are done, or none */
            nf = op_fields(e, Str8Eat(&more, '\n'), &f);
            ok = plain_verb(f.v[0]) && nf >= 2 && !change_of(e, (Path){ f.v[1] })
                     ? op_plain(e, &f)
                     : fail(e, "only file operations, each of another path, can be done together: %.*s", f.v[0]);
        }
    } else
        fail(e, "unknown operation, or too few fields: %.*s", verb);

    /* Before anything is written, every file is read again, as it is this
     * moment. One that can't be read is not taken for empty, and one that
     * is no longer what the map was made of is not written over: someone
     * else changed it since the last look. Then nothing is written at all.
     * (The plain operations an undo is written in say whole files, not
     * places in them: they are not held against the map.) */
    Full root = root_of(e);
    b32 half_known = b_false; /* what some of the files done before held is not known any more */
    if (ok && primitive && e->changes.count > 1)
        done_before(e, root);
    for (u32 i = 0; i < e->changes.count && ok; i++) {
        Change *c = &e->changes.v[i];
        Full full = full_of(e->arena, root, c->path);
        OS_Stat st = disk_stat(full);
        c->was = st.kind;
        c->was_mode = st.mode;
        if (c->is_dir)
            continue;

        /* an undo says what its edit left there: nothing, or a file of these bytes */
        b32 expects_nothing = Str8Match(c->expect, Str8Lit("-"));
        if (c->done) {
            c->before = c->text;
            if (expects_nothing)
                c->was = OS_Kind_None;
            half_known |= c->expect.size && !expects_nothing;
            continue;
        }
        if (expects_nothing && st.kind != OS_Kind_None) {
            ok = fail(e, "%.*s was put there by something else since: nothing was changed", c->path.s);
            continue;
        }
        if (c->expect.size && !expects_nothing && st.kind != OS_Kind_File) {
            ok = fail(e, "%.*s was taken away by something else since: nothing was changed", c->path.s);
            continue;
        }
        if (st.kind != OS_Kind_File)
            continue;

        c->before = OS_FileRead(e->arena, full.s);
        if (c->expect.size && !Str8Match(c->expect, HashToHex(e->arena, HashBytes(c->before)))) {
            ok = fail(e,
                      "%.*s was changed by something else since: nothing was changed. Save what is there, or look and "
                      "try again",
                      c->path.s);
            continue;
        }
        b32 unreadable = st.size > 0 && !c->before.size;
        if (unreadable) {
            ok = fail(e, "%.*s can't be read: nothing was changed", c->path.s);
        } else if (!primitive && !Code_FileAsMapped(p, c->path.s, c->before)) {
            ok = fail(e, "%.*s was changed by something else since the map last looked: nothing was changed. Ask again",
                      c->path.s);
            Code_Touch(p); /* the next look reads everything */
        }
    }

    if (ok) {
        /* what is there now, as the operations that bring it back; they are
         * read top to bottom, so directories are made before files are put in them */
        Out dirs_back = OutMake(), files_back = OutMake(), rm_back = OutMake();
        DirsWas dirs = dirs_before(e, root);
        for (u32 i = 0; i < e->changes.count; i++) {
            Change *c = &e->changes.v[i];
            Full full = full_of(e->arena, root, c->path);
            OS_Stat st = disk_stat(full);
            b32 unknown = c->done && c->expect.size && c->was == st.kind;
            if (unknown)
                continue;
            if (c->done)
                st.kind = c->was;
            if (c->is_dir) {
                if (!c->remove && st.kind == OS_Kind_None)
                    emit(&rm_back, "rmdir", c->path, (String8){ 0 }, b_false);
            } else if (st.kind == OS_Kind_File) {
                /* its mode only if this takes it away: one that stays keeps what somebody may give it meanwhile */
                b32 mode_goes = c->remove || (c->mode && c->mode != c->was_mode);
                emit_put(&files_back, c->path, c->before, mode_goes ? c->was_mode : 0, left_there(e, c), c->to);
            } else if (st.kind == OS_Kind_None) {
                emit_other(&rm_back, "del", c->path, left_there(e, c), c->from); /* del PATH NOW [OTHER] */
            } else {
                ok = fail(e, "%.*s is not a plain file", c->path.s);
            }
        }
        if (ok) {
            ok = changes_write(e, root);
            if (!ok)
                changes_put_back(e, root, undo);
        }
        if (ok && undo) {
            emit_dirs_gone(e, &dirs_back, root, dirs, primitive);
            OutStr(undo, OutString(&dirs_back));
            OutStr(undo, OutString(&files_back));
            if (!half_known) /* a way back that isn't whole brings texts, and takes no file away */
                OutStr(undo, OutString(&rm_back));
        }
        ArenaRelease(dirs_back.arena);
        ArenaRelease(files_back.arena);
        ArenaRelease(rm_back.arena);
    }
    if (!ok && message)
        OutStr(message, e->error.size ? e->error : Str8Lit("the operation could not be done"));
    if (ok && now)
        OutStr(now, e->now.s);
    /* done, and worth a word: what else was written besides what was asked, and what was left */
    if (ok && message && e->rewrites)
        OutStr(message, Str8F(e->arena, "%u import%s rewritten", e->rewrites, e->rewrites == 1 ? "" : "s and names"));
    if (ok && message && e->unsure)
        OutStr(message, Str8F(e->arena, "%u place%s inside it may mean it too and %s left: line %u", e->unsure,
                              e->unsure == 1 ? "" : "s", e->unsure == 1 ? "was" : "were", e->unsure_line));
    if (ok && message && e->stale.count) {
        b32 one = e->stale.count == 1;
        OutStr(message, Str8F(e->arena, "%s%llu file%s still import%s the old name", e->rewrites ? "; " : "",
                              (unsigned long long)e->stale.count, one ? "" : "s", one ? "s" : ""));
        if (e->unimportable.size)
            OutStr(message, Str8F(e->arena, ", as %.*s can't be imported", Str8Expand(e->unimportable)));
        OutStr(message, Str8Lit(": "));
        for (u32 k = 0; k < e->stale.count; k++)
            OutStr(message, Str8F(e->arena, "%s%.*s", k ? ", " : "", Str8Expand(e->stale.v[k])));
    }
    String8 left = ok && !primitive ? folders_left(e, root) : (String8){ 0 };
    if (message && left.size)
        OutStr(message, Str8F(e->arena, "%s%.*s", e->rewrites || e->stale.count ? "; " : "", Str8Expand(left)));
    ArenaRelease(arena);
    return ok;
}
