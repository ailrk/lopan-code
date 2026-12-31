/*
 * From the project to the index: nodes, and every mention matched to what it means.
 *
 * Part of lopan_project.c: included there, in this place, and not
 * compiled by itself (it uses what comes before it in that file).
 */
#include "../third_party/lopan/third_party/cbelt/cbelt.h"

/* ---- the index ---- */

internal String8 dir_hash(Index *ix, u32 at) {
    Node *n = node_of(ix, at);
    if (n->kind_id != Kind_Dir)
        return n->hash;
    HashCtx ctx;
    HashBegin(&ctx);
    for (u32 c = n->first_child; c != NODE_NONE; c = node_of(ix, c)->next_sibling) {
        String8 h = dir_hash(ix, c);
        Node *child = node_of(ix, c);
        HashUpdate(&ctx, child->kind);
        HashUpdate(&ctx, Str8Lit(" "));
        HashUpdate(&ctx, h);
        HashUpdate(&ctx, Str8Lit(" "));
        HashUpdate(&ctx, child->name);
        HashUpdate(&ctx, Str8Lit("\n"));
    }
    n->hash = HashToHex(ix->arena, HashEnd(&ctx));
    return n->hash;
}

/* a definition by its name: atom is the name's number (atom()), what names are sorted and looked up by */
typedef struct {
    String8 name;
    Atom atom;
    FileAt file;
    PlaceAt node;
    b32 private, member;
    b32 owned;  /* written outside of its class, which the project has: no name by itself, only X::f, x.f, or in X */
    b32 scoped; /* only X::name */
} GName;
Slice(GNames, GName);
typedef u32 NameAt; /* one of them, in Matcher.names */
typedef struct {
    String8 key;
    FileAt file;
} GPath;
Slice(GPaths, GPath);

/* what an import may name, sorted by key */
typedef struct {
    GPaths by_base; /* every file, by its base name without its extension */
    GPaths mods;    /* the modules files say they are */
} Imported;

internal int cmp_gname(void const *a, void const *b, void *ctx) {
    (void)ctx;
    GName const *x = a, *y = b;
    if (x->atom != y->atom)
        return x->atom < y->atom ? -1 : 1; /* by number, not by letter: no order is needed but sameness */
    if (x->file != y->file)
        return x->file < y->file ? -1 : 1;
    return (x->node > y->node) - (x->node < y->node);
}

internal int cmp_gpath(void const *a, void const *b, void *ctx) {
    (void)ctx;
    GPath const *x = a, *y = b;
    int c = Str8Cmp(x->key, y->key);
    if (c)
        return c;
    return (x->file > y->file) - (x->file < y->file);
}

internal usize gpath_first(GPaths all, String8 key) {
    usize lo = 0, hi = all.count;
    while (lo < hi) {
        usize mid = lo + (hi - lo) / 2;
        if (Str8Cmp(all.v[mid].key, key) < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

internal usize common_prefix(String8 a, String8 b) {
    usize n = 0;
    while (n < a.size && n < b.size && a.str[n] == b.str[n])
        n++;
    return n;
}

internal Imported imported_make(Project *p, Arena *arena) {
    u32 mods = 0;
    for (u32 i = 0; i < p->file_count; i++)
        mods += p->files[i].mod_count;
    Imported all = { GPathsMake(arena, p->file_count), GPathsMake(arena, mods) };
    u32 n = 0;
    for (u32 i = 0; i < p->file_count; i++) {
        PFile *f = &p->files[i];
        all.by_base.v[i] = (GPath){ no_ext(Str8PathBase(f->path)), i };
        for (u32 k = 0; k < f->mod_count; k++)
            all.mods.v[n++] = (GPath){ f->mods[k], i };
    }
    Sort(all.by_base.v, all.by_base.count, sizeof(GPath), cmp_gpath, 0);
    Sort(all.mods.v, all.mods.count, sizeof(GPath), cmp_gpath, 0);
    return all;
}

/* the one file of the importer's language that says it is this module; NONE
 * for none, or for several (a package of many files) */
internal FileAt mod_file(Project *p, GPaths mods, FileAt file, String8 target) {
    FileAt found = NONE;
    for (usize i = gpath_first(mods, target); i < mods.count && Str8Match(mods.v[i].key, target); i++) {
        FileAt c = mods.v[i].file;
        if (c == file || !Str8Match(p->files[c].space, p->files[file].space) || c == found)
            continue;
        if (found != NONE)
            return NONE;
        found = c;
    }
    return found;
}

internal FileAt resolve_path(Project *p, Arena *arena, GPaths by_base, FileAt file, String8 target);

internal b32 is_python(String8 path) {
    String8 ext = ext_of(path);
    return Str8Match(ext, Str8Lit("py")) || Str8Match(ext, Str8Lit("pyi"));
}

/* How likely Python means the file whose path without its type is `stem` by an import of `target` without dots. That
 * is named from a folder Python looks in, not from inside a package: lib/sub/model.py is no `import model` where
 * lib/sub has an __init__.py (0). Among the others one from a folder the importer is in comes
 * before one from elsewhere */
internal usize python_likely(Project *p, Arena *arena, String8 importer, String8 stem, String8 target) {
    String8 from =
        Str8Prefix(stem, stem.size - Min(stem.size, target.size)); /* with its slash; empty: the project's own */
    if (!from.size)
        return (usize)1 << 21;
    if (file_find(p, Str8Cat2(arena, from, Str8Lit("__init__.py"))) != NONE)
        return 0;
    return Str8HasPrefix(importer, from) ? (usize)1 << 21 : 1;
}

/* Python's from ..core.util import f, its dots slashes by now (//core/util): the first is the importer's folder, each
 * further one the folder above. As a path: ../core/util */
internal String8 python_relative(Arena *arena, String8 path, String8 target) {
    if (!is_python(path) || !target.size || target.str[0] != '/')
        return Str8Copy(arena, target);
    String8 up = Str8Lit("./");
    target = Str8Skip(target, 1);
    for (; target.size && target.str[0] == '/'; target = Str8Skip(target, 1))
        up = Str8Match(up, Str8Lit("./")) ? Str8Lit("../") : Str8Cat2(arena, up, Str8Lit("../"));
    return Str8Cat2(arena, up, target);
}

/* is the file at `path` somewhere in `dir`? (Everything is in the project's own folder, "") */
internal b32 in_folder(String8 path, String8 dir) {
    return !dir.size || (path.size > dir.size && path.str[dir.size] == '/' && Str8HasPrefix(path, dir));
}

/* How clearly #include <a/b.h> in the file at `importer` means a file found from the folder `root` (its path is root/a/b.h):
 * most if the importer is in that folder too, less if it is in the one that folder stands in (tools/perf/x.c, and
 * tools/include), least if in neither; and of two folders with the importer in both, the inner one says more. */
internal usize root_likely(String8 importer, String8 root) {
    if (in_folder(importer, root))
        return ((usize)1 << 20) + root.size;
    String8 above = Str8PathDir(root);
    return in_folder(importer, above) ? 2 + above.size : 1;
}

/* the file #include <a/b.h> means, or NONE: also where several fit, and the folders don't say which (*unclear) */
internal FileAt resolve_rooted(Project *p, GPaths by_base, FileAt file, String8 target, b32 *unclear) {
    PFile *f = &p->files[file];
    String8 key = no_ext(Str8PathBase(target));
    FileAt best = NONE;
    usize best_likely = 0;
    for (usize i = gpath_first(by_base, key); i < by_base.count && Str8Match(by_base.v[i].key, key); i++) {
        FileAt c = by_base.v[i].file;
        String8 path = p->files[c].path;
        b32 other_language = p->files[c].space.size && !Str8Match(p->files[c].space, f->space);
        b32 fits =
            Str8Match(path, target) || (path.size > target.size && Str8Match(Str8Suffix(path, target.size), target) &&
                                        path.str[path.size - target.size - 1] == '/');
        if (c == file || other_language || !fits)
            continue;
        String8 root = Str8Prefix(path, path.size > target.size ? path.size - target.size - 1 : 0);
        usize likely = root_likely(f->path, root);
        if (likely == best_likely)
            best = NONE;
        if (likely > best_likely) {
            best = c;
            best_likely = likely;
        }
    }
    *unclear = best == NONE && best_likely;
    return best;
}

/* An import, to the file it means: by its path, as most languages write it;
 * else the module a file says it is (defmodule App.U, package app.util),
 * or the module a name is imported from (import app.util.twice). */
internal FileAt resolve_import(Project *p, Arena *arena, Imported all, FileAt file, FImp *im, b32 *unclear) {
    *unclear = b_false;
    if (im->rooted)
        return resolve_rooted(p, all.by_base, file, im->target, unclear);
    String8 target = im->target;
    FileAt at = resolve_path(p, arena, all.by_base, file, target);
    if (at != NONE || !all.mods.count)
        return at;
    at = mod_file(p, all.mods, file, target);
    if (at != NONE)
        return at;
    String8 up = Str8PathDir(target);
    return up.size ? mod_file(p, all.mods, file, up) : NONE;
}

/* the file an import names, or NONE.
 *   ./x, ../x    from the importing file's directory
 *   anything     from that directory, else any file whose path ends with it
 * A target without an extension also matches x.<any> and x/index.<any>. */
internal FileAt resolve_path(Project *p, Arena *arena, GPaths by_base, FileAt file, String8 written) {
    PFile *f = &p->files[file];
    String8 target = python_relative(arena, f->path, written);
    b32 relative = Str8HasPrefix(target, Str8Lit("./")) || Str8HasPrefix(target, Str8Lit("../"));
    b32 has_ext = ext_of(target).size != 0;
    String8 near = Str8PathResolve(arena, Str8PathDir(f->path), target);
    if (near.size) {
        FileAt at = file_find(p, near);
        if (at != NONE)
            return at;
    }
    String8 base = Str8PathBase(target);
    String8 key = has_ext ? no_ext(base) : base;
    FileAt best = NONE;
    usize best_score = 0;
    for (u32 pass = 0; pass < 4; pass++) {
        /* pass 0: files named like the target; then: the file that speaks for a directory named like it */
        if (pass >= 1 && has_ext)
            break;
        /* a directory stands for the file in it that speaks for it */
        char const *speakers[] = { "", "index", "__init__", "mod" };
        String8 look = pass == 0 ? key : Str8Literal(speakers[pass]);
        for (usize i = gpath_first(by_base, look); i < by_base.count && Str8Match(by_base.v[i].key, look); i++) {
            FileAt c = by_base.v[i].file;
            if (c == file)
                continue;
            /* a file of another language is not what an import means (an
             * OCaml U is not an Agda U.agda); a file no frontend reads may be */
            if (f->space.size && p->files[c].space.size && !Str8Match(p->files[c].space, f->space))
                continue;
            String8 cand = p->files[c].path;
            String8 stem = has_ext ? cand : no_ext(cand);
            if (pass >= 1)
                stem = Str8PathDir(cand);
            /* beside the importer, as written: nothing is nearer */
            b32 beside = near.size && Str8Match(stem, near);
            b32 hit = beside;
            if (!hit && !relative) {
                hit = Str8Match(stem, target) ||
                      (stem.size > target.size && stem.str[stem.size - target.size - 1] == '/' &&
                       Str8Match(Str8Suffix(stem, target.size), target));
            }
            if (!hit)
                continue;
            usize likely = 1;
            if (!relative && is_python(f->path)) {
                likely = python_likely(p, arena, f->path, stem, target);
                if (!likely)
                    continue;
            }
            usize score = common_prefix(cand, f->path) + likely;
            if (beside)
                score += (usize)1 << 20;
            /* a module named without its file type is one of the importer's
             * own language before anything else (nat.ml, not nat.h) */
            if (!has_ext && Str8Match(p->files[c].space, f->space))
                score += (usize)1 << 24;
            if (score > best_score) {
                best = c;
                best_score = score;
            }
        }
        if (best != NONE)
            break;
    }
    /* TypeScript names the file it will become: ./x.js is ./x.ts (or .tsx)
     * when there is no x.js; likewise .mjs .mts, .cjs .cts, .jsx .tsx */
    if (best == NONE && has_ext) {
        String8 ext = ext_of(target);
        char const *alts[3] = { 0 };
        if (Str8Match(ext, Str8Lit("js"))) {
            alts[0] = "ts";
            alts[1] = "tsx";
            alts[2] = "d.ts";
        } else if (Str8Match(ext, Str8Lit("jsx"))) {
            alts[0] = "tsx";
        } else if (Str8Match(ext, Str8Lit("mjs"))) {
            alts[0] = "mts";
        } else if (Str8Match(ext, Str8Lit("cjs"))) {
            alts[0] = "cts";
        }
        for (u32 k = 0; k < 3 && alts[k]; k++) {
            FileAt at = resolve_path(p, arena, by_base, file,
                                     Str8Cat3(arena, no_ext(target), Str8Lit("."), Str8Literal(alts[k])));
            if (at != NONE)
                return at;
        }
    }
    /* a module written Util may be the file util.* (OCaml) */
    if (best == NONE && base.size && base.str[0] >= 'A' && base.str[0] <= 'Z') {
        String8 lower = Str8Copy(arena, target);
        usize at = target.size - base.size;
        lower.str[at] = (u8)(lower.str[at] + 32);
        return resolve_path(p, arena, by_base, file, lower);
    }
    return best;
}

Slice(ProjImports, ProjImport);

ProjImport *Code_Imports(Project *p, Arena *arena, u32 *count) {
    Imported all = imported_make(p, arena);
    u32 total = 0;
    for (u32 i = 0; i < p->file_count; i++)
        total += p->files[i].imp_count;
    ProjImports out = ProjImportsMake(arena, total);
    u32 n = 0;
    for (u32 i = 0; i < p->file_count; i++) {
        PFile *f = &p->files[i];
        for (u32 k = 0; k < f->imp_count; k++) {
            FImp *im = &f->imps[k];
            b32 unclear;
            FileAt to = resolve_import(p, arena, all, i, im, &unclear);
            if (to == NONE || to == i)
                continue;
            out.v[n++] = (ProjImport){ .from = Str8Copy(arena, f->path),
                                       .target = Str8Copy(arena, im->target),
                                       .to = Str8Copy(arena, p->files[to].path),
                                       .line = im->line,
                                       .rooted = im->rooted };
        }
    }
    *count = n;
    return out.v;
}

internal b32 top_of_file(PFile *f, PlaceAt node) {
    u32 up = f->nodes[node].parent;
    if (up == NONE)
        return b_true;
    return f->nodes[up].parent == NONE && Str8Match(f->nodes[up].kind, Str8Lit("namespace"));
}

/* is the definition inside something called `name`, or written as its (int Util::f() {})? App.Util holds for
 * Util, and Util for App.Util */
internal b32 held_by(PFile *f, PlaceAt node, String8 name) {
    if (name.size && Str8Match(f->nodes[node].holder, name))
        return b_true;
    u32 up = f->nodes[node].parent;
    if (up == NONE)
        return b_false;
    String8 holder = f->nodes[up].name;
    if (Str8Match(holder, name))
        return b_true;
    String8 a = holder.size > name.size ? holder : name, b = holder.size > name.size ? name : holder;
    if (!b.size || a.size == b.size)
        return b_false;
    u8 sep = a.str[a.size - b.size - 1];
    return (sep == '.' || sep == ':') && Str8Match(Str8Suffix(a, b.size), b);
}

/* the place a node of a file is on the map: itself, or at the grain of
 * files the file (nothing inside a file is shown then) */
internal String8 place_id(Project *p, PFile *f, PlaceAt node) {
    return node == NONE || p->file_grain ? f->path : f->nodes[node].id;
}

/* an edge between two places, unless both are one (at the grain of files, inside a file) */
internal void add_edge(Index *ix, String8 type, String8 src, String8 dst, u32 count, String8 how) {
    if (Str8Match(src, dst)) {
        return;
    }
    Idx_AddEdge(ix, type, src, dst, count, how);
}

/* ---- the boxes: files, what is in them, and the directories ---- */

internal void add_file_nodes(Project *p, Index *ix, Arena *arena, PFile *f) {
    String8 path = f->path;
    String8 dir = Str8PathDir(path);
    String8 up = dir.size ? dir : Str8Lit(".");
    Idx_AddNode(ix, path, up, Str8Lit("file"), Str8PathBase(path), f->hash, f->lines ? 1 : 0, f->lines);

    Idx_AddAttr(ix, path, Str8Lit("bytes"), Str8U64(arena, f->size));
    if (f->lines) {
        Idx_AddAttr(ix, path, Str8Lit("cols"), Str8U64(arena, f->cols));
        if (f->wraps) {
            Idx_AddAttr(ix, path, Str8Lit("wraps"), Str8U64(arena, f->wraps));
        }
        if (f->wraps_full) {
            Idx_AddAttr(ix, path, Str8Lit("wraps_full"), Str8U64(arena, f->wraps_full));
        }
        if (f->head.size) {
            Idx_AddAttr(ix, path, Str8Lit("head"), f->head);
        }
    }

    /* at the grain of files, a file is one box */
    if (p->file_grain) {
        return;
    }
    for (u32 k = 0; k < f->node_count; k++) {
        PNode *n = &f->nodes[k];
        String8 parent = n->parent == NONE ? path : f->nodes[n->parent].id;
        String8 name = n->name.size ? n->name : (n->gap ? (String8){ 0 } : n->kind);
        Idx_AddNode(ix, n->id, parent, n->kind, name, n->hash, n->line0, n->line1);

        Idx_AddAttr(ix, n->id, Str8Lit("cols"), Str8U64(arena, n->cols));
        if (n->wraps) {
            Idx_AddAttr(ix, n->id, Str8Lit("wraps"), Str8U64(arena, n->wraps));
        }
        if (n->wraps_full) {
            Idx_AddAttr(ix, n->id, Str8Lit("wraps_full"), Str8U64(arena, n->wraps_full));
        }
        /* lines of the head; the line the body opens on, from the node's first; how much of it is the prototype */
        if (n->sig && p->iface_grain) {
            u32 body_line = n->sig_byte ? n->sig_line - n->line0 + 1 : 0;
            Idx_AddAttr(ix, n->id, Str8Lit("sig"), Str8F(arena, "%u %u %u", n->sig, body_line, n->sig_byte));
        }
        /* what is inside a definition is read top to bottom */
        if (n->parent != NONE) {
            Idx_AddAttr(ix, f->nodes[n->parent].id, Str8Lit("flow"), Str8Lit("seq"));
        }
        if (n->private) {
            Idx_AddAttr(ix, n->id, Str8Lit("scope"), Str8Lit("file"));
        }
        if (n->entry) {
            Idx_AddAttr(ix, n->id, Str8Lit("called"), Str8Lit("outside"));
        }
    }
}

/* every file, with what is in it, and every directory above them */
internal void add_files_and_dirs(Project *p, Index *ix, Arena *arena) {
    StrList dirs = { 0 };
    for (u32 i = 0; i < p->file_count; i++) {
        PFile *f = &p->files[i];
        add_file_nodes(p, ix, arena, f);
        for (usize k = 0; k < f->path.size; k++) {
            if (f->path.str[k] == '/') {
                list_push(arena, &dirs, Str8Prefix(f->path, k));
            }
        }
    }

    Sort(dirs.v, dirs.count, sizeof(String8), cmp_str, 0);
    for (u32 i = 0; i < dirs.count; i++) {
        String8 d = dirs.v[i];
        if (i && Str8Match(d, dirs.v[i - 1])) {
            continue;
        }
        String8 up = Str8PathDir(d);
        Idx_AddNode(ix, d, up.size ? up : Str8Lit("."), Str8Lit("dir"), Str8PathBase(d), (String8){ 0 }, 0, 0);
    }
}

/* ---- matching names ----
 *
 * Every mention a frontend found is matched to the definition it means, by
 * name alone: first in its own file, then in the files it imports, then
 * among what is within its reach. */

/* a definition that such mentions could mean: how many, and where the first are */
enum {
    UNCLEAR_PLACES = 100
};
typedef struct UnclearAt UnclearAt;
struct UnclearAt {
    UnclearAt *next;
    FileAt file;
    u32 line, col;
};
typedef struct {
    u32 count;
    UnclearAt last;            /* the last one counted */
    UnclearAt *first, *newest; /* those kept */
} UnclearDef;
Slice(UnclearDefs, UnclearDef);
Slice(UnclearFiles, UnclearDefs);

Slice(NameAts, NameAt);
/* A file takes in a text that isn't found, or not which one (a header that is made by the build). #include CONFIG_H says that of
 * the file alone: if it counted for all who include the file, nothing would be known of them */
enum {
    Lost_Here = 1,
    Lost_All,
};
Slice(FilesOrNone, FileAt);
Slice(Bytes, u8);

/* what matching needs of the whole project, worked out once */
typedef struct {
    Project *p;
    Index *ix;
    Arena *arena;

    GNames names;    /* every name defined anywhere, sorted (by name, file, node) */
    NameAts name_at; /* where each name's run in `names` starts: name_at[a] .. name_at[a + 1] */
    u32 atoms;       /* how many names there are at all */
    Imported imported;

    /* file i's imports are imp_list[imp_first[i] .. imp_first[i + 1]]: the file each means, or NONE */
    Counts imp_first;
    FilesOrNone imp_list;
    Bytes imp_passed; /* ... and whether the file passes it on (exports it again) */
    Bytes
        lost; /* by file: it takes in a text that isn't found, or not which one (a header that is made by the build) */

    /* file t is taken in as text (#include "part.c") by tby_list[tby_first[t] .. tby_first[t + 1]] */
    Counts tby_first;
    FileAts tby_list;

    /* Marks for the file being matched: == i + 1 when set for file i, so
     * nothing needs clearing between one file and the next. */
    Counts unit_seen; /* in file i's unit of text */
    Counts imp_seen;  /* file i sees its names: its unit, and its imports */
    Counts reached;   /* reached from file i through imports */
    Counts around;    /* in one text with file i somewhere: what includes it, and all that those include */
    FileAts queue;

    /* mentions that could mean one of several definitions, and nothing says which (say_unclear) */
    UnclearFiles
        unclear; /* by file, then by node (its own, or the file's at the grain of files); empty: none of the file's */
    Arena *unclear_arena;

    /* by definition (node_base[file] + node): its name is mentioned where it isn't known what is meant (note_unsure) */
    Counts node_base;
    Bytes unsure;
} Matcher;

/* what a mention was matched to */
typedef struct {
    FileAt file;
    PlaceAt node;
    b32 guess;
    b32 told; /* none, but those that it could mean have been told of it (note_unclear) */
} Match;

/* the file whose mentions are being matched */
typedef struct {
    u32 count, line;
} SelfCalls;
Slice(SelfCallsOf, SelfCalls);
typedef struct {
    FileAt i;
    PFile *f;
    Arena *tmp;        /* let go of after the file */
    u32 seen_count;    /* how many files it sees names of */
    b32 reach_done;    /* `reached` is filled for it */
    b32 lost;          /* its unit takes in a text that isn't found */
    b32 around_done;   /* `around` is filled for it */
    b32 around_all;    /* ... or it could be in one text with anything */
    SelfCallsOf selfs; /* by node: how often it calls itself, and where first */
    PRef *last;        /* the last mention that was matched, and to what: X, of X::name */
    Match last_match;
} Matching;

/* the mention being matched, and the names it could mean: names[first .. end] */
typedef struct {
    PRef *r;
    String8 name, qual, type;
    NameAt first, end;
    b32 typed; /* Name.member, Name written like a type or a module; Name::x, and some Name holds an x */
    b32 not_inside; /* X::name, no X holds it, and something at the top of a file is called so: no other class's member is meant */
    u32 candidates; /* how many definitions it could mean by name alone (2: two or more) */
    b32 of_a_base;  /* a plain call in a class: maybe of a function that a class it is made from has */
} Mention;

/* the interface beside a file (u.mli for u.ml), which says what of it is public; 0 if none */
internal PFile *interface_beside(Project *p, Arena *arena, FileAt i) {
    PFile *f = &p->files[i];
    ArenaTemp tmp = ScratchGet(&arena, 1);
    FileAt fi = file_find(p, Str8Cat2(tmp.arena, f->path, Str8Lit("i")));
    ScratchRelease(tmp);
    if (fi == NONE || fi == i || !Str8Match(p->files[fi].space, f->space)) {
        return 0;
    }
    return &p->files[fi];
}

internal b32 names_it(PFile *face, String8 name) {
    for (u32 q = 0; q < face->name_count; q++) {
        if (Str8Match(face->names[q].name, name)) {
            return b_true;
        }
    }
    return b_false;
}

/* a class called so, or anything else that isn't a function (its constructor, written outside of it, has the same name) */
internal b32 is_class(PNode *n, String8 name) {
    b32 function = Str8Match(n->kind, Str8Lit("fn")) || Str8Match(n->kind, Str8Lit("method"));
    return !function && Str8Match(n->name, name);
}

/* does the project have a class called so? A namespace is no box: `void Space::f() {}` is as good as f */
internal b32 has_class(Matcher *m, String8 name) {
    Atom a = atom(m->p, name);
    if (a >= m->atoms)
        return b_false;
    for (u32 q = m->name_at.v[a]; q < m->name_at.v[a + 1]; q++) {
        if (is_class(&m->p->files[m->names.v[q].file].nodes[m->names.v[q].node], name))
            return b_true;
    }
    return b_false;
}

/* every name defined anywhere, and every file by its base name */
internal void gather_names(Matcher *m) {
    Project *p = m->p;
    Arena *arena = m->arena;

    u32 total = 0;
    for (u32 i = 0; i < p->file_count; i++) {
        total += p->files[i].name_count;
    }
    m->names = GNamesMake(arena, total);

    u32 nn = 0;
    for (u32 i = 0; i < p->file_count; i++) {
        PFile *f = &p->files[i];
        PFile *face = interface_beside(p, arena, i);
        for (u32 k = 0; k < f->name_count; k++) {
            PName *fn = &f->names[k];
            GName *g = &m->names.v[nn++];
            g->name = fn->name;
            g->atom = atom(p, fn->name);
            g->file = i;
            g->node = fn->node;
            g->member = fn->member;
            g->scoped = fn->scoped;
            g->private = fn->private;
            /* not in the interface: private */
            b32 top = f->nodes[fn->node].parent == NONE;
            if (face && top && !names_it(face, fn->name)) {
                g->private = b_true;
            }
        }
    }
    m->imported = imported_make(p, arena);
    Sort(m->names.v, nn, sizeof(GName), cmp_gname, 0);

    /* where each name's run starts (a mention is looked up in it hundreds of thousands of times) */
    m->atoms = p->names.count;
    m->name_at = NameAtsMake(arena, m->atoms + 2);
    for (u32 q = 0; q < nn; q++) {
        m->name_at.v[m->names.v[q].atom + 1]++;
    }
#define CBELT_UNSAFE "until here they are counts"
    for (u32 a = 0; a <= m->atoms; a++) {
        m->name_at.v[a + 1] += m->name_at.v[a];
    }
#undef CBELT_UNSAFE
    for (u32 q = 0; q < nn; q++) {
        GName *g = &m->names.v[q];
        String8 holder = p->files[g->file].nodes[g->node].holder;
        g->owned = holder.size && has_class(m, holder);
    }
}

/* what every file imports, first: a name is looked for along these */
internal void resolve_imports(Matcher *m) {
    Project *p = m->p;
    Arena *arena = m->arena;

    u32 total = 0;
    for (u32 i = 0; i < p->file_count; i++) {
        total += p->files[i].imp_count;
    }
    m->imp_first = CountsMakeNoZero(arena, p->file_count + 1);
    m->imp_list = FilesOrNoneMakeNoZero(arena, total);
    m->imp_passed = BytesMake(arena, total);
    m->lost = BytesMake(arena, p->file_count);

    u32 n = 0;
    for (u32 i = 0; i < p->file_count; i++) {
        PFile *f = &p->files[i];
        m->imp_first.v[i] = n;
        for (u32 k = 0; k < f->imp_count; k++) {
            ArenaTemp t = ScratchGet(&arena, 1);
            b32 unclear;
            FileAt to = resolve_import(p, t.arena, m->imported, i, &f->imps[k], &unclear);
            ScratchRelease(t);
            m->imp_passed.v[n] = f->imps[k].passed ? 1 : 0;
            m->imp_list.v[n++] = to == i ? NONE : to;
            /* (<a/b.h> that fits no file is a header of the system: that is no loss) */
            FImp *im = &f->imps[k];
            if (to == NONE && im->text && (!im->rooted || unclear)) {
                b32 by_macro = Str8FindByte(im->target, '.') == STR8_NOT_FOUND;
                m->lost.v[i] = Max(m->lost.v[i], by_macro ? Lost_Here : Lost_All);
            }
        }
    }
    m->imp_first.v[p->file_count] = n;
}

/* the file the k-th import of file i means, or NONE */
internal FileAt import_of(Matcher *m, FileAt i, u32 k) {
    return m->imp_list.v[m->imp_first.v[i] + k];
}

/* for each file, the files that take its text in as their own (#include "part.c") */
internal void find_includers(Matcher *m) {
    Project *p = m->p;
    u32 files = p->file_count, n = 0;
    FileAts included = FileAtsMakeNoZero(m->arena, m->imp_first.v[files]);
    FileAts by = FileAtsMakeNoZero(m->arena, m->imp_first.v[files]);
    for (u32 i = 0; i < files; i++) {
        for (u32 k = 0; k < p->files[i].imp_count; k++) {
            FileAt to = import_of(m, i, k);
            if (to != NONE && p->files[i].imps[k].text) {
                included.v[n] = to;
                by.v[n++] = i;
            }
        }
    }
    Buckets b = Bucket(m->arena, included.v, by.v, n, files);
#define CBELT_UNSAFE "one first for each file, and where the last one ends; as many in the list as were given"
    m->tby_first = (Counts){ .count = files + 1, .v = b.first };
    m->tby_list = (FileAts){ .count = n, .v = b.list };
#undef CBELT_UNSAFE
}

/* ---- one file's view of the project ---- */

GrowingArray(FileList, FileAts, FileAt);

/* x into file i's unit, once */
internal void unit_add(Matcher *m, Matching *mt, FileList *unit, FileAt x) {
    if (x == NONE || m->unit_seen.v[x] == mt->i + 1) {
        return;
    }
    m->unit_seen.v[x] = mt->i + 1;
    mt->lost |= m->lost.v[x] == Lost_All;
    FileListPush(mt->tmp, unit, x);
}

/* and what those of it from `next` on include as text, all the way down */
internal void unit_down(Matcher *m, Matching *mt, FileList *unit, u32 next) {
    for (; next < unit->count; next++) {
        PFile *f = &m->p->files[unit->v[next]];
        for (u32 k = 0; k < f->imp_count; k++) {
            if (f->imps[k].text) {
                unit_add(m, mt, unit, import_of(m, unit->v[next], k));
            }
        }
    }
}

/* One unit of text: text included into a file is part of it, both ways.
 *  - down: what the file includes as text, and what that includes (a
 *    static helper in a header is the includer's own);
 *  - up: a file included by exactly one other is a part of it (a unity
 *    build: view_focus.c inside view.c), and sees what that one defines and
 *    includes. A header included by many is part of none of them: walking
 *    up from it would take in the whole project. */
internal FileList unit_of(Matcher *m, Matching *mt) {
    Project *p = m->p;
    FileAt i = mt->i;
    FileList unit = { 0 };
    m->unit_seen.v[i] = i + 1;
    mt->lost = m->lost.v[i] != 0;

    /* down */
    for (u32 k = 0; k < p->files[i].imp_count; k++) {
        if (p->files[i].imps[k].text) {
            unit_add(m, mt, &unit, import_of(m, i, k));
        }
    }
    unit_down(m, mt, &unit, 0);

    /* up, while one file alone takes this one in */
    FileAt at = i;
    for (u32 steps = 0; steps < 16; steps++) {
        b32 one_includer = m->tby_first.v[at + 1] - m->tby_first.v[at] == 1;
        if (!one_includer) {
            break;
        }
        FileAt whole = m->tby_list.v[m->tby_first.v[at]];
        if (m->unit_seen.v[whole] == i + 1 && whole != at) {
            break; /* round again */
        }
        u32 had = (u32)unit.count;
        unit_add(m, mt, &unit, whole);
        /* the other parts and headers of the whole, and what those include */
        for (u32 k = 0; k < p->files[whole].imp_count; k++) {
            unit_add(m, mt, &unit, import_of(m, whole, k));
        }
        unit_down(m, mt, &unit, had);
        at = whole;
    }
    return unit;
}

/* the smallest node of f whose lines hold `line` (NONE: the file itself) */
internal PlaceAt node_at_line(PFile *f, u32 line) {
    PlaceAt best = NONE;
    for (u32 q = 0; q < f->node_count; q++) {
        PNode *n = &f->nodes[q];
        if (n->line0 > line || line > n->line1) {
            continue;
        }
        b32 smaller = best == NONE || n->line1 - n->line0 <= f->nodes[best].line1 - f->nodes[best].line0;
        if (smaller) {
            best = q;
        }
    }
    return best;
}

/* What file i can see names of, marked for a quick look: its unit, and
 * what it imports (except what it imports under a name only, whose names
 * are not seen bare). Each import is also an edge, from the node it is
 * written in to the file. */
internal void see_unit_and_imports(Matcher *m, Matching *mt, FileList unit) {
    Project *p = m->p;
    PFile *f = mt->f;
    FileAt i = mt->i;

    for (u32 k = 0; k < unit.count; k++) {
        m->imp_seen.v[unit.v[k]] = i + 1;
        mt->seen_count++;
    }
    for (u32 k = 0; k < f->imp_count; k++) {
        FileAt to = import_of(m, i, k);
        if (to == NONE) {
            continue;
        }
        if (!f->imps[k].qualified) {
            m->imp_seen.v[to] = i + 1;
            mt->seen_count++;
        }
        PlaceAt written_in = node_at_line(f, f->imps[k].line);
        add_edge(m->ix, Str8Lit("import"), place_id(p, f, written_in), p->files[to].path, 1, Str8Lit("path"));
    }
}

/* Where each definition's own name is written: a mention of itself, of
 * type `def`, which is not an edge but is what a rename needs. */
internal void add_def_sites(Project *p, Index *ix, PFile *f) {
    for (u32 k = 0; k < f->site_count; k++) {
        PSite *st = &f->sites[k];
        String8 id = place_id(p, f, st->node);
        Idx_AddRef(ix, Str8Lit("def"), id, st->line, st->col, st->name, id, b_false);
    }
}

/* the files reached from file i through imports: its own (not those under a
 * name only), and of those only what they pass on */
internal void find_reach(Matcher *m, Matching *mt) {
    FileAt i = mt->i;
    u32 head = 0, tail = 0;
    m->reached.v[i] = i + 1;
    m->queue.v[tail++] = i;
    while (head < tail) {
        FileAt at = m->queue.v[head++];
        for (u32 e = m->imp_first.v[at]; e < m->imp_first.v[at + 1]; e++) {
            FileAt to = m->imp_list.v[e];
            if (to == NONE || m->reached.v[to] == i + 1) {
                continue;
            }
            b32 follows = at == i ? !mt->f->imps[e - m->imp_first.v[i]].qualified : m->imp_passed.v[e];
            if (!follows) {
                continue;
            }
            m->reached.v[to] = i + 1;
            m->queue.v[tail++] = to;
        }
    }
    mt->reach_done = b_true;
}

/* .h, .hh, .hpp: a text that is only compiled in another one */
internal b32 is_header(String8 path) {
    String8 ext = ext_of(path);
    return ext.size && ext.str[0] == 'h';
}

/* What can stand in one text with file i, for a header: it uses what those who include it have included before it. That is
 * all that includes it, over any number of files, and all that those include. Anything could be there if an include isn't
 * found, if there are too many files to walk to the end, or if none of them is compiled by itself: then the one that is isn't
 * in the project (a library's headers, include/ of the kernel alone). */
internal void find_around(Matcher *m, Matching *mt) {
    enum {
        MOST_STEPS = 20000
    };
    FileAt i = mt->i;
    u32 head = 0, tail = 0, steps = 0;
    b32 compiled = b_false, lost = b_false;
    m->around.v[i] = i + 1;
    m->queue.v[tail++] = i;
    for (; head < tail && steps < MOST_STEPS; head++) {
        FileAt at = m->queue.v[head];
        compiled |= !is_header(m->p->files[at].path);
        for (u32 e = m->tby_first.v[at]; e < m->tby_first.v[at + 1]; e++, steps++) {
            FileAt by = m->tby_list.v[e];
            if (m->around.v[by] != i + 1) {
                m->around.v[by] = i + 1;
                m->queue.v[tail++] = by;
            }
        }
    }
    for (head = 0; head < tail && steps < MOST_STEPS && compiled && !lost; head++) {
        FileAt at = m->queue.v[head];
        lost = m->lost.v[at] == Lost_All;
        for (u32 k = 0; k < m->p->files[at].imp_count; k++, steps++) {
            FileAt to = m->p->files[at].imps[k].text ? import_of(m, at, k) : NONE;
            if (to != NONE && m->around.v[to] != i + 1) {
                m->around.v[to] = i + 1;
                m->queue.v[tail++] = to;
            }
        }
    }
    mt->around_all = lost || !compiled || steps >= MOST_STEPS;
    mt->around_done = b_true;
}

/* Can a macro of that file be meant here? It is one only where its #define has been read, unlike a function, which is found by
 * linking. True also where that can't be told */
internal b32 macro_reaches(Matcher *m, Matching *mt, FileAt file) {
    if (mt->lost || m->unit_seen.v[file] == mt->i + 1)
        return b_true;
    b32 alone = m->tby_first.v[mt->i + 1] == m->tby_first.v[mt->i] && !is_header(mt->f->path);
    if (alone)
        return b_false;
    if (!mt->around_done)
        find_around(m, mt);
    return mt->around_all || m->around.v[file] == mt->i + 1;
}

/* ---- what a name can mean ---- */

/* q is in the same language as the file: a Haskell `render` is not what a JavaScript `render` mentions */
internal b32 same_space(Matcher *m, Matching *mt, NameAt q) {
    return Str8Match(m->p->files[m->names.v[q].file].space, mt->f->space);
}

internal PNode *name_node(Matcher *m, NameAt q) {
    return &m->p->files[m->names.v[q].file].nodes[m->names.v[q].node];
}

/* a definition not inside another */
internal b32 outermost(Matcher *m, NameAt q) {
    return name_node(m, q)->parent == NONE;
}

/* at the top of its file, or directly inside a namespace that is (defmodule
 * App.U do ... end): what importing the file gives */
internal b32 topmost(Matcher *m, NameAt q) {
    return !m->names.v[q].owned && !m->names.v[q].scoped &&
           top_of_file(&m->p->files[m->names.v[q].file], m->names.v[q].node);
}

/* is q in X, for X::name? In its box, or written as X's; or it is another name of that box itself, as a value is of its enum */
internal b32 is_of(Matcher *m, Mention *mn, NameAt q, String8 x) {
    PNode *n = name_node(m, q);
    b32 another_name = Str8Match(n->name, x) && !Str8Match(n->name, mn->name);
    /* (what an enum class in X has is not X's) */
    return another_name || (!m->names.v[q].scoped && held_by(&m->p->files[m->names.v[q].file], m->names.v[q].node, x));
}

internal b32 belongs_to(Matcher *m, Mention *mn, NameAt q) {
    return is_of(m, mn, q, mn->qual);
}

/* Name.member, with Name written like a type or a module: only a member of
 * something called Name can be meant (Math.max is then nobody's here) */
internal b32 held(Matcher *m, Mention *mn, NameAt q) {
    if (!mn->typed)
        return b_true;
    return mn->r->scoped ? belongs_to(m, mn, q)
                         : held_by(&m->p->files[m->names.v[q].file], m->names.v[q].node, mn->qual);
}

/* is the mention inside this definition of its file? */
internal b32 inside(PFile *f, PRef *r, PlaceAt node) {
    for (PlaceAt up = r->node; up != NONE; up = f->nodes[up].parent) {
        if (up == node)
            return b_true;
    }
    return b_false;
}

/* `::name`, with nothing before it: no member of anything is meant. X::name: not what stands in a class that isn't X, if there is
 * anything else */
internal b32 barred(Matcher *m, Mention *mn, NameAt q) {
    if (!mn->r->scoped || !m->names.v[q].member)
        return b_false;
    return !mn->qual.size || (mn->not_inside && !topmost(m, q));
}

/* X::name, and the project has an X with that name in it: that is meant, and no other */
internal b32 has_holder(Matcher *m, Matching *mt, Mention *mn) {
    for (u32 q = mn->first; q < mn->end && mn->r->scoped && mn->qual.size; q++) {
        if (same_space(m, mt, q) && belongs_to(m, mn, q))
            return b_true;
    }
    return b_false;
}

/* X::name, and X has it: nothing hides it */
internal b32 by_whole_name(Mention *mn) {
    return mn->r->scoped && mn->typed;
}

/* is anything at the top of a file called so, that this file may see and the mention isn't in? */
internal b32 has_topmost(Matcher *m, Matching *mt, Mention *mn) {
    for (u32 q = mn->first; q < mn->end; q++) {
        GName *g = &m->names.v[q];
        b32 here = g->file == mt->i;
        b32 seen = here ? !inside(mt->f, mn->r, g->node) : !g->private || m->unit_seen.v[g->file] == mt->i + 1;
        if (seen && same_space(m, mt, q) && topmost(m, q))
            return b_true;
    }
    return b_false;
}

/* a plain name doesn't mean q: it is only known as X::name, or in X */
internal b32 no_plain_name(Matcher *m, Mention *mn, NameAt q) {
    GName *g = &m->names.v[q];
    return !mn->r->member && !mn->r->scoped && (g->scoped || (g->owned && !mn->of_a_base));
}

/* from another file: what is outermost in it, or a member when the name is written after a dot */
internal b32 seen_from_outside(Matcher *m, Mention *mn, NameAt q) {
    if (barred(m, mn, q))
        return b_false;
    if (by_whole_name(mn))
        return held(m, mn, q);
    return mn->r->member ? m->names.v[q].member : outermost(m, q) && !no_plain_name(m, mn, q);
}

/* How many definitions the mention could mean by name alone (counting to
 * two): the public ones outermost in a file of its language, or members for
 * x.name. A match picked out of several is a guess. */
internal u32 count_candidates(Matcher *m, Matching *mt, Mention *mn) {
    u32 count = 0;
    FileAt last_file = NONE;
    PlaceAt last_node = NONE;
    for (u32 q = mn->first; q < mn->end && count < 2; q++) {
        GName *g = &m->names.v[q];
        b32 hidden = g->private && g->file != mt->i && !by_whole_name(mn);
        if (!same_space(m, mt, q) || hidden || !seen_from_outside(m, mn, q)) {
            continue;
        }
        b32 same_as_last = g->file == last_file && g->node == last_node;
        if (same_as_last) {
            continue;
        }
        last_file = g->file;
        last_node = g->node;
        count++;
    }
    return count;
}

/* X.name where X is what this file calls an import: the name is looked for
 * at the top of that file, and nowhere else. False if X is no import. */
internal b32 match_through_import(Matcher *m, Matching *mt, Mention *mn) {
    Project *p = m->p;
    PFile *f = mt->f;
    b32 is_import = b_false;
    NameAt found = NONE;
    for (u32 k = 0; k < f->imp_count && found == NONE; k++) {
        if (!Str8Match(f->imps[k].alias, mn->qual)) {
            continue;
        }
        is_import = b_true;
        FileAt to = import_of(m, mt->i, k);
        if (to == NONE) {
            continue;
        }
        for (u32 q = mn->first; q < mn->end && found == NONE; q++) {
            GName *g = &m->names.v[q];
            if (g->file == to && !g->private && top_of_file(&p->files[to], g->node)) {
                found = q;
            }
        }
    }
    if (is_import && found != NONE) {
        String8 src = place_id(p, f, mn->r->node);
        String8 dst = place_id(p, &p->files[m->names.v[found].file], m->names.v[found].node);
        add_edge(m->ix, mn->type, src, dst, 1, Str8Lit("name"));
        Idx_AddRef(m->ix, mn->type, src, mn->r->line, mn->r->col, mn->name, dst, b_false);
    }
    return is_import;
}

typedef enum {
    Found_None,
    Found_It,
    Found_Self, /* the definition the mention is in: says nothing */
} Found;

/* whose the function around the mention is, where it stands outside of its class; empty if nobody's */
internal String8 holder_around(Matching *mt, PRef *r) {
    for (PlaceAt up = r->node; up != NONE; up = mt->f->nodes[up].parent) {
        if (mt->f->nodes[up].holder.size)
            return mt->f->nodes[up].holder;
    }
    return (String8){ 0 };
}

/* is the mention in a class, or in a function of one that stands outside of it? */
internal b32 in_a_class(Matching *mt, PRef *r) {
    for (PlaceAt up = r->node; up != NONE; up = mt->f->nodes[up].parent) {
        PNode *n = &mt->f->nodes[up];
        if (n->holder.size || Str8Match(n->kind, Str8Lit("struct")) || Str8Match(n->kind, Str8Lit("class")))
            return b_true;
    }
    return b_false;
}

/* 0. X::name, and the X before it was matched: what that X has comes first, for there can be other X with such a name, in this file
 * too (Meta::Kind::None and Other::Kind::None) */
internal Found in_the_last(Matcher *m, Matching *mt, Mention *mn, Match *out) {
    PRef *r = mn->r, *x = mt->last;
    b32 right_after = x && r->scoped && mn->qual.size && x->name == r->qual && x->line == r->line &&
                      x->col + mn->qual.size + 2 == r->col;
    if (!right_after)
        return Found_None;
    PFile *f = &m->p->files[mt->last_match.file];
    for (u32 q = mn->first; q < mn->end; q++) {
        GName *g = &m->names.v[q];
        if (g->file != mt->last_match.file)
            continue;
        b32 its_value = g->node == mt->last_match.node && r->name != r->qual;
        b32 in_it = !g->scoped && f->nodes[g->node].parent == mt->last_match.node;
        if (!its_value && !in_it)
            continue;
        out->file = g->file;
        out->node = g->node;
        out->guess = mt->last_match.guess;
        return g->file == mt->i && inside(mt->f, r, g->node) ? Found_Self : Found_It;
    }
    return Found_None;
}

/* 0. a plain name in `int X::f() { ... }`: what X has comes before what is outside of it, as it does in X's own box. The first of
 * this file; or else the only one, first of what this file sees and then of all. If several, nothing here says which X */
internal Found in_own_class(Matcher *m, Matching *mt, Mention *mn, Match *out) {
    PRef *r = mn->r;
    String8 x = r->member || r->scoped ? (String8){ 0 } : holder_around(mt, r);
    if (!x.size)
        return Found_None;
    b32 itself =
        Str8Match(x, mn->name); /* X in X's own function is the class, not its constructor, nor a value X of an enum */
    NameAt best = NONE;
    u32 best_near = 0, ties = 0;
    for (u32 q = mn->first; q < mn->end; q++) {
        GName *g = &m->names.v[q];
        b32 hidden = g->private && m->unit_seen.v[g->file] != mt->i + 1;
        b32 meant = itself ? is_class(name_node(m, q), x) : is_of(m, mn, q, x);
        if (hidden || !same_space(m, mt, q) || !meant)
            continue;
        u32 near = g->file == mt->i ? 3 : m->imp_seen.v[g->file] == mt->i + 1 ? 2 : 1;
        b32 same = best != NONE && g->file == m->names.v[best].file && g->node == m->names.v[best].node;
        if (near > best_near) {
            best = q;
            best_near = near;
            ties = 0;
        } else if (near == best_near && near < 3 && !same) {
            ties++;
        }
    }
    if (best == NONE || ties)
        return Found_None;
    out->file = m->names.v[best].file;
    out->node = m->names.v[best].node;
    return out->file == mt->i && inside(mt->f, r, out->node) ? Found_Self : Found_It;
}

/* 1. this file: the nearest scope around the mention that defines the name */
internal Found in_this_file(Matcher *m, Matching *mt, Mention *mn, Match *out) {
    PFile *f = mt->f;
    PRef *r = mn->r;

    /* the names of this file: names[a .. b] */
    NameAt a = mn->first;
    while (a < mn->end && m->names.v[a].file < mt->i) {
        a++;
    }
    NameAt b = a;
    while (b < mn->end && m->names.v[b].file == mt->i) {
        b++;
    }
    if (a == b) {
        return Found_None;
    }

    /* outwards from the mention's own scope */
    PlaceAt scope = r->node == NONE ? NONE : f->nodes[r->node].parent;
    PlaceAt found = NONE;
    for (;;) {
        for (u32 q = a; q < b && found == NONE; q++) {
            /* X::name in a function of that name, and that function isn't X's: another is meant (std::begin in begin) */
            if (barred(m, mn, q) || (r->scoped && !by_whole_name(mn) && inside(f, r, m->names.v[q].node))) {
                continue;
            }
            /* x.name is a member of something: only what the frontend says is one */
            if (r->member && !m->names.v[q].member) {
                continue;
            }
            if (no_plain_name(m, mn, q)) {
                continue;
            }
            if (held(m, mn, q) && f->nodes[m->names.v[q].node].parent == scope) {
                found = m->names.v[q].node;
            }
        }
        if (found != NONE || scope == NONE) {
            break;
        }
        scope = f->nodes[scope].parent;
    }

    /* x.name can be a member of anything in the file, X::name what an X has; a plain name cannot
     * see a definition nested inside something else */
    b32 nested = r->member || by_whole_name(mn);
    for (u32 q = a; q < b && found == NONE && nested; q++) {
        if ((!r->member || m->names.v[q].member) && held(m, mn, q)) {
            found = m->names.v[q].node;
            out->guess = mn->candidates > 1;
        }
    }
    if (found == NONE) {
        return Found_None;
    }

    if (inside(f, r, found)) {
        out->node = found;
        return Found_Self;
    }
    out->file = mt->i;
    out->node = found;
    return Found_It;
}

/* 2. the files this one imports: the one definition of the name they have */
internal b32 in_imports(Matcher *m, Matching *mt, Mention *mn, Match *out) {
    FileAt i = mt->i;
    u32 hits = 0;
    for (u32 q = mn->first; q < mn->end; q++) {
        GName *g = &m->names.v[q];
        if (!same_space(m, mt, q)) {
            continue;
        }
        /* private to its file: seen only by text that is part of that file (#include) */
        if (g->private && m->unit_seen.v[g->file] != i + 1 && !by_whole_name(mn)) {
            continue;
        }
        b32 importable = mn->r->member ? g->member : by_whole_name(mn) || (topmost(m, q) && !barred(m, mn, q));
        if (!importable || !held(m, mn, q) || m->imp_seen.v[g->file] != i + 1) {
            continue;
        }
        if (!hits) {
            out->file = g->file;
            out->node = g->node;
        }
        hits++;
    }
    if (hits != 1) {
        out->file = NONE;
        return b_false;
    }
    /* x.name: which x's, an import does not say */
    out->guess = mn->r->member && mn->candidates > 1;
    return b_true;
}

/* how many directories two directories share, from the top (+1, so 0 is
 * "none yet"); one more when one is inside the other, two more when they are one */
internal u32 shared_depth(String8 dir, String8 other) {
    u32 depth = 1;
    usize k = 0;
    while (k < dir.size && k < other.size && dir.str[k] == other.str[k]) {
        if (dir.str[k] == '/') {
            depth++;
        }
        k++;
    }
    b32 same = k == dir.size && k == other.size;
    if (same) {
        depth += dir.size ? 2 : 1;
        return depth;
    }
    b32 nested = (k == dir.size && other.str[k] == '/') || (k == other.size && dir.str[k] == '/');
    if (nested) {
        depth++;
    }
    return depth;
}

/* one mention that could mean q or another definition of the name */
internal void note_unclear(Matcher *m, Matching *mt, Mention *mn, NameAt q) {
    if (Str8Match(mn->type, Str8Lit("declare")))
        return; /* (that it is declared is no use of it) */
    PFile *f = &m->p->files[m->names.v[q].file];
    UnclearDefs *of = &m->unclear.v[m->names.v[q].file];
    if (!of->count)
        *of = UnclearDefsMake(m->unclear_arena, f->node_count + 1);
    UnclearDef *d = &of->v[m->p->file_grain ? 0 : m->names.v[q].node];
    UnclearAt at = { 0, mt->i, mn->r->line, mn->r->col };
    b32 again = d->count && d->last.file == at.file && d->last.line == at.line && d->last.col == at.col;
    if (again)
        return; /* (it has the name twice, or its file has two of the name) */
    d->last = at;
    if (++d->count > UNCLEAR_PLACES)
        return;
    UnclearAt *kept = PushStruct(m->unclear_arena, UnclearAt);
    *kept = at;
    if (d->newest)
        d->newest->next = kept;
    else
        d->first = kept;
    d->newest = kept;
}

/* `unclear` of each such definition: how many mentions, its language, and a line for each file they are in, with LINE:COL
 * of each (docs/format.md). No edge: which definition is meant isn't known, and a line on the map would say it is */
internal void say_unclear(Matcher *m) {
    Project *p = m->p;
    for (u32 i = 0; i < p->file_count; i++) {
        PFile *f = &p->files[i];
        for (u32 k = 0; k < Min(m->unclear.v[i].count, Max(f->node_count, 1u)); k++) {
            UnclearDef *d = &m->unclear.v[i].v[k];
            if (!d->count)
                continue;
            Out o = OutMake();
            OutF(&o, "%u %.*s", d->count, Str8Expand(f->space));
            FileAt file = NONE;
            for (UnclearAt *a = d->first; a; a = a->next) {
                if (a->file != file)
                    OutF(&o, "\n%.*s\t", Str8Expand(p->files[a->file].path));
                OutF(&o, "%s%u:%u", a->file == file ? " " : "", a->line, a->col);
                file = a->file;
            }
            Idx_AddAttr(m->ix, place_id(p, f, k), Str8Lit("unclear"), OutString(&o));
            ArenaRelease(o.arena);
        }
    }
}

/* a name may mean what any file of the language defines */
internal b32 anywhere(u32 reach) {
    return reach == Reach_Project || reach == Reach_Linked;
}

/* could the mention mean q, in another file? One within this file's reach (3, 4) */
internal b32 can_mean(Matcher *m, Matching *mt, Mention *mn, NameAt q, String8 dir) {
    GName *g = &m->names.v[q];
    u32 reach = mt->f->reach;
    if ((g->private && !by_whole_name(mn)) || g->file == mt->i || !same_space(m, mt, q)) {
        return b_false;
    }
    b32 reachable = anywhere(reach) || m->reached.v[g->file] == mt->i + 1 ||
                    (reach == Reach_Directory && Str8Match(Str8PathDir(m->p->files[g->file].path), dir));
    return reachable && seen_from_outside(m, mn, q) && held(m, mn, q);
}

/* 3. the only public one within reach, 4. or in this directory. Within
 * reach: what this file imports, and what those pass on. For a language
 * marked reach=project: any file. Of several, the nearest: the one sharing
 * the deepest directory with this file (its own project, in a folder of
 * many; its own package, in a project). Two as near, and all of them are
 * told of it instead (say_unclear). */
internal b32 within_reach(Matcher *m, Matching *mt, Mention *mn, Match *out) {
    Project *p = m->p;
    PFile *f = mt->f;
    if (!anywhere(f->reach) && !mt->reach_done) {
        find_reach(m, mt);
    }

    String8 dir = Str8PathDir(f->path);
    NameAt best = NONE;
    u32 best_depth = 0, ties = 0;
    for (u32 q = mn->first; q < mn->end; q++) {
        GName *g = &m->names.v[q];
        if (!can_mean(m, mt, mn, q, dir)) {
            continue;
        }
        u32 depth = shared_depth(dir, Str8PathDir(p->files[g->file].path));
        b32 same_as_best = best != NONE && g->file == m->names.v[best].file && g->node == m->names.v[best].node;
        if (same_as_best) {
            continue;
        }
        if (depth > best_depth) {
            best = q;
            best_depth = depth;
            ties = 0;
        } else if (depth == best_depth) {
            ties++;
        }
    }
    if (best == NONE) {
        return b_false;
    }
    if (ties) {
        for (u32 q = mn->first; q < mn->end; q++) {
            if (can_mean(m, mt, mn, q, dir)) {
                note_unclear(m, mt, mn, q);
            }
        }
        out->told = b_true;
        return b_false;
    }
    /* a macro that isn't read here isn't meant. What is less near isn't either, then: it was no better before */
    b32 macro = f->reach == Reach_Linked && Str8Match(name_node(m, best)->kind, Str8Lit("macro"));
    if (macro && !macro_reaches(m, mt, m->names.v[best].file)) {
        return b_false;
    }
    out->file = m->names.v[best].file;
    out->node = m->names.v[best].node;
    /* reached through imports, it is what the file sees; picked by nearness
     * out of the project or its directory, it is a guess */
    out->guess = mn->candidates > 1 && (f->reach != Reach_Imports || mn->r->member);
    return b_true;
}

/* A mention that led nowhere, or to one of several by a guess: every definition of the name that this file could see may be the one
 * meant. (No list of them, as in note_unclear: `x.close()` may be any of hundreds, or a library's) */
internal void note_unsure(Matcher *m, Matching *mt, PRef *r) {
    if (Str8Match(atom_str(m->p, r->type), Str8Lit("declare")))
        return;
    for (u32 q = m->name_at.v[r->name]; q < m->name_at.v[r->name + 1]; q++) {
        GName *g = &m->names.v[q];
        b32 hidden = g->private && !g->member && g->file != mt->i && m->unit_seen.v[g->file] != mt->i + 1;
        if (hidden || !same_space(m, mt, q)) {
            continue;
        }
        b32 within = b_false; /* (what only calls itself isn't used by that) */
        for (u32 up = r->node; g->file == mt->i && up != NONE && !within; up = mt->f->nodes[up].parent) {
            within = up == g->node;
        }
        if (!within) {
            m->unsure.v[m->node_base.v[g->file] + g->node] = 1;
        }
    }
}

internal void say_unsure(Matcher *m) {
    Project *p = m->p;
    for (u32 i = 0; i < p->file_count && !p->file_grain; i++) {
        for (u32 k = 0; k < p->files[i].node_count; k++) {
            if (m->unsure.v[m->node_base.v[i] + k]) {
                Idx_AddAttr(m->ix, p->files[i].nodes[k].id, Str8Lit("named"), Str8Lit("unsure"));
            }
        }
    }
}

/* x.size() is as likely of the language's own library. It is the project's where the class that has the definition is around it,
 * or named by the function it is in: as the type of x, or what x is made from */
internal b32 class_is_near(Matcher *m, Matching *mt, PRef *r, Match *match) {
    PFile *f = mt->f, *g = &m->p->files[match->file];
    PlaceAt class = g->nodes[match->node].parent, at = r->node;
    String8 name = g->nodes[match->node].holder;
    /* (a class on one line has no boxes in it: the match is the class itself, by another name) */
    if (!name.size && !Str8Match(g->nodes[match->node].name, atom_str(m->p, r->name)))
        name = g->nodes[match->node].name;
    if (!name.size && class != NONE)
        name = g->nodes[class].name;
    if (!name.size || at == NONE)
        return b_false;
    b32 in_it = class != NONE && match->file == mt->i && inside(f, r, class);
    if (in_it || Str8Match(holder_around(mt, r), name))
        return b_true;
    /* the mentions stand by line: from the function's first */
    PNode *box = &f->nodes[at];
    u32 lo = 0, hi = f->ref_count;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        if (f->refs[mid].line < box->line0)
            lo = mid + 1;
        else
            hi = mid;
    }
    for (u32 k = lo; k < f->ref_count && f->refs[k].line <= box->line1; k++) {
        if (Str8Match(atom_str(m->p, f->refs[k].name), name))
            return b_true;
    }
    return b_false;
}

/* Where a definition is named inside itself: no edge, as for its own name (add_def_sites), but a rename needs it. A guess: of
 * `x.f()` in f it isn't known whose f it is, and only the edit looks at the text (a name that a library's things have isn't it) */
internal void add_self_site(Matcher *m, Matching *mt, PRef *r, PlaceAt node) {
    PNode *n = &mt->f->nodes[node];
    if (r->common || !Str8Match(atom_str(m->p, r->name), n->name) || !Str8Match(place_id(m->p, mt->f, node), n->id))
        return;
    Idx_AddRef(m->ix, Str8Lit("def"), n->id, r->line, r->col, n->name, n->id, b_true);
}

/* one mention: matched, and if it means something, an edge and a mention in the index. False: it isn't sure that it means that, and
 * nothing else */
internal b32 match_mention(Matcher *m, Matching *mt, PRef *r) {
    Project *p = m->p;
    if (r->name >= m->atoms) {
        return b_true; /* no name is defined so */
    }
    Mention mn = { .r = r };
    mn.name = atom_str(p, r->name);
    mn.qual = atom_str(p, r->qual);
    mn.type = atom_str(p, r->type);
    mn.first = m->name_at.v[r->name];
    mn.end = m->name_at.v[r->name + 1];
    if (mn.first == mn.end) {
        return b_true;
    }

    if (mn.qual.size) {
        if (match_through_import(m, mt, &mn)) {
            return b_true;
        }
        if (!r->member && !r->scoped) {
            return b_false; /* after a name we know nothing of */
        }
    }
    mn.typed = r->member ? mn.qual.size && mn.qual.str[0] >= 'A' && mn.qual.str[0] <= 'Z' : has_holder(m, mt, &mn);
    mn.not_inside = r->scoped && mn.qual.size && !mn.typed && has_topmost(m, mt, &mn);
    mn.of_a_base = !r->member && !r->scoped && Str8Match(mn.type, Str8Lit("call")) && in_a_class(mt, r);
    mn.candidates = count_candidates(m, mt, &mn);

    Match match = { NONE, NONE, b_false, b_false };
    Found here = in_the_last(m, mt, &mn, &match);
    if (here == Found_None)
        here = in_own_class(m, mt, &mn, &match);
    if (here == Found_None)
        here = in_this_file(m, mt, &mn, &match);
    if (here == Found_Self) {
        SelfCalls *s = &mt->selfs.v[match.node];
        if (Str8Match(mn.type, Str8Lit("call"))) {
            s->line = s->count++ ? Min(s->line, r->line) : r->line;
        }
        add_self_site(m, mt, r, match.node);
        return !r->member || mn.candidates < 2;
    }
    b32 found = here == Found_It;
    if (!found && mt->seen_count) {
        found = in_imports(m, mt, &mn, &match);
    }
    if (!found) {
        found = within_reach(m, mt, &mn, &match);
    }
    if (!found) {
        return match.told;
    }
    if (r->common && !class_is_near(m, mt, r, &match)) {
        return b_false;
    }

    mt->last = r;
    mt->last_match = match;

    String8 src = place_id(p, mt->f, r->node);
    String8 dst = place_id(p, &p->files[match.file], match.node);
    add_edge(m->ix, mn.type, src, dst, 1, Str8Lit("name"));
    Idx_AddRef(m->ix, mn.type, src, r->line, r->col, mn.name, dst, match.guess);
    return !match.guess;
}

/* What calls itself: no mention and no edge, as it says nothing of how things hang together; but whoever changes a function's
 * arguments wants to know. The line is counted from its first, so that it stays when the definition moves */
internal void say_selfs(Matcher *m, Matching *mt) {
    PFile *f = mt->f;
    for (u32 k = 0; k < f->node_count; k++) {
        SelfCalls *s = &mt->selfs.v[k];
        if (!s->count || !Str8Match(place_id(m->p, f, k), f->nodes[k].id)) /* (at the grain of files it has no node) */
            continue;
        ArenaTemp t = ScratchGet(&mt->tmp, 1);
        String8 text = Str8F(t.arena, "%u %u", s->line - f->nodes[k].line0, s->count);
        Idx_AddAttr(m->ix, f->nodes[k].id, Str8Lit("itself"), text);
        ScratchRelease(t);
    }
}

internal void match_file(Matcher *m, FileAt i) {
    Project *p = m->p;
    ArenaTemp scratch = ScratchGet(&m->arena, 1);
    Matching mt = { .i = i, .f = &p->files[i], .tmp = scratch.arena };

    FileList unit = unit_of(m, &mt);
    see_unit_and_imports(m, &mt, unit);
    add_def_sites(p, m->ix, mt.f);
    if (mt.f->node_count || m->names.count) {
        mt.selfs = SelfCallsOfMake(mt.tmp, mt.f->node_count);
        for (u32 k = 0; k < mt.f->ref_count; k++) {
            if (!match_mention(m, &mt, &mt.f->refs[k])) {
                note_unsure(m, &mt, &mt.f->refs[k]);
            }
        }
        say_selfs(m, &mt);
    }
    ScratchRelease(scratch);
}

/* ---- the rest ---- */

/* a node of f with no other node of f inside it */
internal b32 is_leaf(PFile *f, PlaceAt k) {
    for (u32 q = 0; q < f->node_count; q++) {
        if (f->nodes[q].parent == k) {
            return b_false;
        }
    }
    return b_true;
}

/* what is not committed: on the smallest nodes over the changed lines, else on the file */
internal void mark_uncommitted(Project *p, Index *ix) {
    for (u32 i = 0; i < p->hunk_count; i++) {
        Hunk *h = &p->hunks[i];
        u32 at = file_find(p, h->path);
        if (at == NONE) {
            continue;
        }
        PFile *f = &p->files[at];
        String8 how = h->line0 ? Str8Lit("lines") : Str8Lit("new");
        b32 marked = b_false;
        if (h->line0) {
            for (u32 k = 0; k < f->node_count; k++) {
                PNode *n = &f->nodes[k];
                b32 over = n->line1 >= h->line0 && n->line0 <= h->line1;
                if (over && is_leaf(f, k)) {
                    Idx_AddAttr(ix, n->id, Str8Lit("changed"), how);
                    marked = b_true;
                }
            }
        }
        if (!marked) {
            Idx_AddAttr(ix, f->path, Str8Lit("changed"), how);
        }
    }
}

/* files changed in the same commits */
internal void add_cochanges(Project *p, Index *ix) {
    for (u32 i = 0; i < p->pairs.count; i++) {
        CoPair *cp = &p->pairs.v[i];
        if (file_find(p, cp->a) == NONE || file_find(p, cp->b) == NONE) {
            continue;
        }
        Idx_AddEdge(ix, Str8Lit("cochange"), cp->a, cp->b, cp->count, Str8Lit("git"));
    }
}

internal f64 peak_mb(Arena *a) {
    return a ? (f64)a->peak / (1 << 20) : 0.0;
}

/* LOPAN_MEM=1: where the memory went, for chasing big projects */
#define CBELT_UNSAFE "printf"
internal void report_memory(Project *p, Index *ix, Arena *matching) {
    u64 text = 0, refs = 0, nodes = 0, names = 0, paint_raw = 0, sites = 0, paints = 0;
    for (u32 i = 0; i < p->file_count; i++) {
        PFile *f = &p->files[i];
        text += f->size;
        refs += f->ref_count;
        nodes += f->node_count;
        names += f->name_count;
        paint_raw += f->paint_packed.size;
        sites += f->site_count;
        paints += f->paint_count;
    }
    f64 mb = 1048576.0;
    fprintf(stderr, "mem: %u files, text %.0f MB; %llu nodes, %llu names, %llu mentions\n", p->file_count, text / mb,
            (unsigned long long)nodes, (unsigned long long)names, (unsigned long long)refs);
    fprintf(stderr,
            "mem: project %.0f MB, files %.0f MB, kept %.0f MB, matching %.0f MB, names kept once %.0f MB (%u)\n",
            peak_mb(p->arena), peak_mb(p->file_arena), peak_mb(p->kept_arena), peak_mb(matching),
            Intern_Bytes(&p->names) / mb, p->names.count);
    fprintf(stderr,
            "mem: in it: mentions %.0f MB (%u B each), nodes %.0f MB, names %.0f MB, sites %.0f MB, "
            "colours kept packed %.0f MB, colours read %.0f MB\n",
            refs * sizeof(PRef) / mb, (unsigned)sizeof(PRef), nodes * sizeof(PNode) / mb, names * sizeof(PName) / mb,
            sites * sizeof(PSite) / mb, paint_raw / mb, paints * sizeof(Paint) / mb);
    fprintf(stderr, "mem: index strings kept once %.0f MB (%u)\n", Intern_Bytes(&ix->strings) / mb, ix->strings.count);
    fprintf(stderr, "mem: index strings %.0f MB, nodes %.0f MB, edges %.0f MB (%u), attrs %.0f MB, refs %.0f MB (%u)\n",
            peak_mb(ix->arena), peak_mb(ix->node_arena), peak_mb(ix->edge_arena), ix->edge_count,
            peak_mb(ix->attr_arena), peak_mb(ix->ref_arena), ix->ref_count);
}
#undef CBELT_UNSAFE

void Code_Index(Project *p, Index *ix) {
    Arena *arena = ArenaAlloc(GB(8));

    Idx_AddNode(ix, Str8Lit("."), (String8){ 0 }, Str8Lit("dir"), p->name, (String8){ 0 }, 0, 0);
    /* drawn as interfaces: a function as its head alone (the layout and the window read it) */
    if (p->iface_grain) {
        Idx_AddAttr(ix, Str8Lit("."), Str8Lit("view"), Str8Lit("interface"));
    }
    add_files_and_dirs(p, ix, arena);
    time_note("matching: nodes");

    Arena *unclear_arena = ArenaAlloc(GB(8));
    Matcher m = { .p = p, .ix = ix, .arena = arena, .unclear_arena = unclear_arena };
    gather_names(&m);
    time_note("matching: names sorted");
    resolve_imports(&m);
    find_includers(&m);
    m.unit_seen = CountsMake(arena, p->file_count);
    m.imp_seen = CountsMake(arena, p->file_count);
    m.reached = CountsMake(arena, p->file_count);
    m.around = CountsMake(arena, p->file_count);
    m.queue = FileAtsMakeNoZero(arena, p->file_count);
    m.unclear = UnclearFilesMake(arena, p->file_count);
    m.node_base = CountsMakeNoZero(arena, p->file_count);
    u32 nodes = 0;
    for (u32 i = 0; i < p->file_count; i++) {
        m.node_base.v[i] = nodes;
        nodes += p->files[i].node_count;
    }
    m.unsure = BytesMake(arena, nodes);
    time_note("matching: imports");
    for (u32 i = 0; i < p->file_count; i++) {
        match_file(&m, i);
    }
    say_unclear(&m);
    say_unsure(&m);
    ArenaRelease(unclear_arena);

    mark_uncommitted(p, ix);
    add_cochanges(p, ix);
    time_note("matching");

    Idx_Link(ix);
    time_note("linking");
    if (ix->root != NONE)
        dir_hash(ix, ix->root);
    /* labels were matched against hashes before the directories had theirs */
    Idx_LinkLabels(ix);
    time_note("hashes, labels");

    if (OS_Env("LOPAN_MEM").size) {
        report_memory(p, ix, arena);
    }
    ArenaRelease(arena);
}

/* What can be made again (what the frontends said, what the layers found)
 * goes to the user's cache, never into the project: deleting it costs
 * time and nothing else. */
OnDisk Code_CachePath(Project *p, Arena *arena, char const *name) {
    return Lopan_CachePath(arena, p->root, p->name, p->grain, name);
}
