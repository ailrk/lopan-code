/*
 * Frontends: the table of them, running them, reading what they say, and keeping it between runs.
 *
 * Part of lopan_project.c: included there, in this place, and not
 * compiled by itself (it uses what comes before it in that file).
 */
#include "../third_party/lopan/third_party/cbelt/cbelt.h"

/* ---- the frontends table ---- */

/* a frontend that stays, started: it answers for a few files at a time (--serve) */
internal void front_serve(Project *p, FrontCmd *fc) {
    String8 argv[40];
    for (u32 k = 0; k < fc->argc; k++)
        argv[k] = fc->argv[k];
    argv[fc->argc] = Str8Lit("--serve");
    fc->proc = OS_ProcStart(argv, fc->argc + 1, p->root, p->quiet);
}

internal void load_frontends(Project *p) {
    Arena *arena = p->arena;
    String8 text = OS_FileRead(arena, Str8PathJoin(arena, p->home, Str8Lit("frontends")));
    FrontExtArray exts = { 0 };
    FrontCmdArray cmds = { 0 };
    String8 exe_dir = Str8PathDir(OS_ExePath(arena));
    while (text.size) {
        String8 line = Str8Trim(Str8Eat(&text, '\n'));
        if (!line.size || line.str[0] == '#')
            continue;
        usize sp = 0;
        while (sp < line.size && line.str[sp] != ' ' && line.str[sp] != '\t')
            sp++;
        String8 ext = Str8Prefix(line, sp);
        String8 cmd = Str8Trim(Str8Skip(line, sp));
        /* words before the command say how lopan treats it:
         *   serve          it can stay running (given --serve)
         *   names=X        the language its names belong to, when that is not
         *                  the command's last word (TypeScript, JavaScript)
         *   reach=project  a name may mean a definition in any file of the
         *                  language, not only in files reached by imports
         *                  (Swift: a file does not import the others of its module)
         *   reach=linked   the same, but a macro only where its text is included
         *                  (C: a header does not import the file that defines)
         *   cplusplus=EXT  a file whose own text is C++ is read as those with the extension EXT are (.h) */
        b32 serves = b_false;
        u32 reach = Reach_Imports;
        String8 space = { 0 }, if_cpp = { 0 };
        for (;;) {
            usize k = 0;
            while (k < cmd.size && cmd.str[k] != ' ' && cmd.str[k] != '\t')
                k++;
            String8 word = Str8Prefix(cmd, k);
            if (Str8Match(word, Str8Lit("serve")))
                serves = b_true;
            else if (Str8HasPrefix(word, Str8Lit("names=")))
                space = Str8Skip(word, 6);
            else if (Str8HasPrefix(word, Str8Lit("cplusplus=")))
                if_cpp = Str8Skip(word, 10);
            else if (Str8Match(word, Str8Lit("reach=project")))
                reach = Reach_Project;
            else if (Str8Match(word, Str8Lit("reach=linked")))
                reach = Reach_Linked;
            else if (Str8Match(word, Str8Lit("reach=directory")))
                reach = Reach_Directory;
            else if (Str8Match(word, Str8Lit("reach=imports")))
                reach = Reach_Imports;
            else
                break;
            cmd = Str8Trim(Str8Skip(cmd, k));
        }
        if (!cmd.size)
            continue;
        if (!space.size) {
            usize k = cmd.size;
            while (k > 0 && cmd.str[k - 1] != ' ' && cmd.str[k - 1] != '\t')
                k--;
            space = Str8Skip(cmd, k);
        }
        FrontAt c = 0;
        while (c < cmds.count && !Str8Match(cmds.v[c].line, cmd))
            c++;
        if (c == cmds.count) {
            FrontCmd fc = { .line = cmd, .serves = serves };
            StrList argv = { 0 };
            String8 rest = cmd;
            while (rest.size && argv.count < 30) {
                usize k = 0;
                while (k < rest.size && rest.str[k] != ' ' && rest.str[k] != '\t')
                    k++;
                StrListPush(arena, &argv, Str8Prefix(rest, k));
                rest = Str8Trim(Str8Skip(rest, k));
            }
            /* a plugin shipped next to lopan is found without PATH */
            if (Str8FindByte(argv.v[0], '/') == STR8_NOT_FOUND) {
                String8 near = Str8PathJoin(arena, exe_dir, Str8Cat2(arena, argv.v[0], Str8Lit(OS_EXE)));
                if (OS_StatPath(near).kind == OS_Kind_File)
                    argv.v[0] = near;
            }
            /* files only: the frontends still read definitions, for what names mean */
            if (p->grain.size && !Str8Match(p->grain, Str8Lit("def")) && !p->file_grain && !p->iface_grain) {
                StrListPush(arena, &argv, Str8Lit("--grain"));
                StrListPush(arena, &argv, p->grain);
            }
            SetCounted(fc.argv, fc.argc, argv);
            FrontCmdArrayPush(arena, &cmds, fc);
        }
        FrontExtArrayPush(arena, &exts,
                          (FrontExt){ .ext = ext, .space = space, .reach = reach, .cmd = c, .if_cpp = if_cpp });
    }
    SetCounted(p->exts, p->ext_count, exts);
    SetCounted(p->cmds, p->cmd_count, cmds);
}

/* ---- is a .h C++? Its own text says so, or it is taken for C ---- */

typedef enum {
    Word_Other,  /* a name, a number, anything not below */
    Word_Name,   /* a name that is none of these: */
    Word_Class,  /* class */
    Word_Space,  /* namespace */
    Word_Templ,  /* template */
    Word_Access, /* public, private, protected */
    Word_Verb,   /* using, virtual */
    Word_Enum,   /* enum */
    Word_Const,  /* const */
    Word_Begins, /* ; { } and the text's start: a declaration can begin after it */
    Word_Closes, /* ) */
    Word_Colon,  /* : (one can begin after it, too) */
} WordKind;

/* what is read of a header: where, and what came before */
typedef struct {
    String8 text;
    usize at;
    WordKind last[3]; /* the words before, the newest first */
    u32 depth;        /* of #if */
    u32 cpp_depth; /* the depth of an #if that asks for __cplusplus, 0: in none. What stands there is no sign: C headers have it */
    b32 guarded; /* the outermost #if is the header's guard against a second reading */
    b32 any_if;
} HeaderRead;

internal b32 has_text(String8 s, String8 what) {
    for (usize i = 0; i + what.size <= s.size; i++) {
        if (s.str[i] == what.str[0] && Str8HasPrefix(Str8Skip(s, i), what))
            return b_true;
    }
    return b_false;
}

internal b32 word_byte(u8 c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

internal WordKind word_kind(String8 w) {
    switch (w.str[0]) {
    case 'c':
        return Str8Match(w, Str8Lit("class")) ? Word_Class : Str8Match(w, Str8Lit("const")) ? Word_Const : Word_Name;
    case 'n':
        return Str8Match(w, Str8Lit("namespace")) ? Word_Space : Word_Name;
    case 't':
        return Str8Match(w, Str8Lit("template")) ? Word_Templ : Word_Name;
    case 'e':
        return Str8Match(w, Str8Lit("enum")) ? Word_Enum : Word_Name;
    case 'u':
        return Str8Match(w, Str8Lit("using")) ? Word_Verb : Word_Name;
    case 'v':
        return Str8Match(w, Str8Lit("virtual")) ? Word_Verb : Word_Name;
    case 'p': {
        b32 access =
            Str8Match(w, Str8Lit("public")) || Str8Match(w, Str8Lit("private")) || Str8Match(w, Str8Lit("protected"));
        return access ? Word_Access : Word_Name;
    }
    default:
        return w.str[0] >= '0' && w.str[0] <= '9' ? Word_Other : Word_Name;
    }
}

/* past a comment, a string or a character that begins at `at`; `at` itself if none does */
internal usize past_quiet(String8 s, usize at) {
    u8 c = s.str[at];
    if (c == '/' && at + 1 < s.size && s.str[at + 1] == '/') {
        while (at < s.size && s.str[at] != '\n') {
            at++;
        }
    } else if (c == '/' && at + 1 < s.size && s.str[at + 1] == '*') {
        at += 3; /* (its end can't share the star of its beginning) */
        while (at < s.size && !(s.str[at] == '/' && s.str[at - 1] == '*')) {
            at++;
        }
        at = Min(at + 1, s.size);
    } else if (c == '"' || c == '\'') {
        at++;
        while (at < s.size && s.str[at] != c && s.str[at] != '\n') {
            at += s.str[at] == '\\' ? 2 : 1;
        }
        /* (one that isn't closed, as in #error don't, ends with its line, and the next line begins as one) */
        b32 closed = at < s.size && s.str[at] == c;
        at = Min(closed ? at + 1 : at, s.size);
    }
    return at;
}

/* a line that begins with #, and those it goes on in. True: it includes what only C++ has, <string> without a .h */
internal b32 header_directive(HeaderRead *h) {
    String8 s = h->text;
    usize first = h->at + 1;
    usize at = first;
    while (at < s.size && s.str[at] != '\n') {
        usize past = past_quiet(s, at);
        if (past != at) {
            at = past;
            continue;
        }
        b32 goes_on = s.str[at] == '\\' && at + 1 < s.size && (s.str[at + 1] == '\n' || s.str[at + 1] == '\r');
        at += goes_on ? 2 : 1;
        if (goes_on && at < s.size && s.str[at - 1] == '\r' && s.str[at] == '\n') {
            at++;
        }
    }
    h->at = Min(at, s.size);
    String8 line = Str8Trim(Str8Skip(Str8Prefix(s, h->at), Min(first, h->at)));

    b32 asks = Str8HasPrefix(line, Str8Lit("if")) || Str8HasPrefix(line, Str8Lit("elif"));
    asks = asks && has_text(line, Str8Lit("__cplusplus"));
    if (Str8HasPrefix(line, Str8Lit("if"))) { /* #if, #ifdef, #ifndef */
        h->depth++;
        b32 guard = Str8HasPrefix(line, Str8Lit("ifndef")) || has_text(line, Str8Lit("!defined"));
        if (!h->any_if) {
            h->guarded = guard && !asks;
        }
        h->any_if = b_true;
    } else if (Str8HasPrefix(line, Str8Lit("endif")) && h->depth) {
        if (h->cpp_depth == h->depth) {
            h->cpp_depth = 0;
        }
        h->depth--;
        if (!h->depth) {
            h->guarded = b_false;
        }
    } else if (Str8HasPrefix(line, Str8Lit("include")) && h->depth == (h->guarded ? 1u : 0u)) {
        String8 name = Str8Trim(Str8Skip(line, 7));
        usize k = 1;
        while (k < name.size && word_byte(name.str[k])) {
            k++;
        }
        return k > 1 && k < name.size && name.str[0] == '<' && name.str[k] == '>';
    }
    if (asks && !h->cpp_depth) {
        h->cpp_depth = h->depth;
    }
    return b_false;
}

/* does the word `w`, after the three before it, say that this is C++? */
internal b32 cpp_sign(HeaderRead *h, WordKind w, u8 c) {
    WordKind a = h->last[0], b = h->last[1], d = h->last[2];
    b32 opens = c == '{' || w == Word_Colon;
    if (c == '<' && a == Word_Templ) {
        return b_true;
    }
    if (c == '&' && a == Word_Name && b == Word_Const) {
        return b_true; /* const X &x */
    }
    b32 b_begins = b == Word_Begins || b == Word_Colon;
    b32 d_begins = d == Word_Begins || d == Word_Colon || d == Word_Closes; /* (a macro's: EXPORT(x) class Y) */
    if (a == Word_Name && b == Word_Class && (opens || c == ';') && (d_begins || d == Word_Enum)) {
        return b_true; /* class X {, class X;, enum class X { */
    }
    if (a == Word_Name && b == Word_Name && d == Word_Class && opens) {
        return b_true; /* class EXPORT X { */
    }
    if ((a == Word_Space && c == '{' && b_begins) || (a == Word_Name && b == Word_Space && c == '{' && d_begins)) {
        return b_true; /* namespace {, namespace X { */
    }
    if (a == Word_Access && w == Word_Colon && b_begins) {
        return b_true; /* public: (`int private : 1;` has a type before it) */
    }
    return a == Word_Verb && b_begins && (w == Word_Name || c == '~'); /* using X, virtual int */
}

internal b32 has_cpp_sign(String8 text) {
    HeaderRead h = { .text = text, .last = { Word_Begins, Word_Begins, Word_Begins } };
    b32 line_start = b_true;
    while (h.at < text.size) {
        u8 c = text.str[h.at];
        if (c == '\n' || c == ' ' || c == '\t' || c == '\r') {
            line_start = line_start || c == '\n';
            h.at++;
            continue;
        }
        if (c == '#' && line_start) {
            if (header_directive(&h))
                return b_true;
            continue;
        }
        usize past = past_quiet(text, h.at);
        b32 comment = past != h.at && c == '/';
        if (comment) {
            h.at = past;
            continue;
        }
        line_start = b_false;
        WordKind w = Word_Other;
        usize from = h.at;
        if (past != h.at) {
            h.at = past;
        } else if (word_byte(c)) {
            while (h.at < text.size && word_byte(text.str[h.at])) {
                h.at++;
            }
            w = word_kind(Str8Skip(Str8Prefix(text, h.at), from));
        } else if (c == ':' && from + 1 < text.size && text.str[from + 1] == ':') {
            /* X::y. (Written together: an asm statement of C has `: :` and `"" ::`) */
            h.at += 2;
            b32 after = from && (word_byte(text.str[from - 1]) || text.str[from - 1] == '>');
            b32 before = h.at < text.size && (word_byte(text.str[h.at]) || text.str[h.at] == '~');
            if (after && before && !h.cpp_depth && h.depth == (h.guarded ? 1u : 0u))
                return b_true;
        } else {
            h.at++;
            w = c == ';' || c == '{' || c == '}' ? Word_Begins
                : c == ')'                       ? Word_Closes
                : c == ':'                       ? Word_Colon
                                                 : Word_Other;
        }
        if (!h.cpp_depth && cpp_sign(&h, w, c))
            return b_true;
        h.last[2] = h.last[1];
        h.last[1] = h.last[0];
        h.last[0] = w;
    }
    return b_false;
}

internal b32 is_cplusplus(String8 text) {
    if (!has_cpp_sign(text))
        return b_false;
    /* Objective-C, whatever else stands in it: the C++ grammar has no @interface */
    return !has_text(text, Str8Lit("\n@interface")) && !has_text(text, Str8Lit("\n@protocol"));
}

/* the frontend for a file with that extension and text */
internal FrontAt front_for(Project *p, String8 ext, String8 text, String8 *space, u32 *reach) {
    *space = (String8){ 0 };
    *reach = Reach_Imports;
    if (!ext.size)
        return NONE;
    for (u32 i = 0; i < p->ext_count; i++)
        if (Str8Match(p->exts[i].ext, ext)) {
            String8 other = p->exts[i].if_cpp;
            if (other.size && !Str8Match(other, ext) && is_cplusplus(text))
                return front_for(p, other, (String8){ 0 }, space, reach);
            *space = p->exts[i].space;
            *reach = p->exts[i].reach;
            return p->exts[i].cmd;
        }
    return NONE;
}

/* ---- from a plugin's answer to nodes ---- */

internal int cmp_fdef(void const *a, void const *b, void *ctx) {
    (void)ctx;
    FDef const *x = a, *y = b;
    if (x->line0 != y->line0)
        return x->line0 < y->line0 ? -1 : 1;
    if (x->line1 != y->line1)
        return x->line1 > y->line1 ? -1 : 1;
    return 0;
}

internal int cmp_paint(void const *a, void const *b, void *ctx) {
    (void)ctx;
    Paint const *x = a, *y = b;
    if (x->line != y->line)
        return x->line < y->line ? -1 : 1;
    if (x->col != y->col)
        return x->col < y->col ? -1 : 1;
    return (x->len < y->len) - (x->len > y->len); /* the longer first: a comment over what is in it */
}

internal int cmp_pref(void const *a, void const *b, void *ctx) {
    (void)ctx;
    PRef const *x = a, *y = b;
    if (x->line != y->line)
        return x->line < y->line ? -1 : 1;
    return (x->col > y->col) - (x->col < y->col);
}

/* where each line of a text begins: line n at v[n - 1]; and past the last, where the text ends */
Slice(LineStarts, u32);

internal b32 blank_lines(String8 text, LineStarts line_at, u32 l0, u32 l1) {
    if (l0 > l1)
        return b_true;
    for (usize i = line_at.v[l0 - 1]; i < line_at.v[l1]; i++) {
        u8 c = text.str[i];
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r')
            return b_false;
    }
    return b_true;
}

/* A function's head, for the interface grain: the lines from its start
 * (its doc comment, its attributes) through its signature. The signature
 * ends where the body opens, outside any brackets: a `{`, an `=` or `:=`,
 * a `:` or a `do` at the end of the line, a `, do:`; and in a language
 * that has none of these (Ruby, Lua, Lisps), at a line whose brackets are
 * closed with the next line further in. Any language, no compiler asked.
 * The line the body opens on is cut there, so what shows is the
 * prototype alone: `void f(int x)`, not `void f(int x) {`. A type given
 * apart from its equations (Haskell, Agda) is the prototype; a docstring
 * right after it (Python) is its doc. Returns the head's lines, 0 when it
 * is all of it or not known; *cut_line (its own line, 1-based in the
 * file) is kept to *cut_byte bytes (0: whole). */
internal usize lead_of(String8 s) {
    usize i = 0;
    while (i < s.size && (s.str[i] == ' ' || s.str[i] == '\t'))
        i++;
    return i;
}

internal u32 head_lines(PNode *n, String8 text, LineStarts line_at, u32 *cut_line, u32 *cut_byte) {
    *cut_line = 0;
    *cut_byte = 0;
    if (!n->name_line || n->name_line < n->line0 || n->name_line > n->line1)
        return 0;
    u32 end = 0;
    String8 first = Str8Substr(text, line_at.v[n->name_line - 1], line_at.v[n->name_line]);
    usize lead = lead_of(first);
    /* a Lisp form: its own opening bracket is not one left open */
    b32 lisp = lead < first.size && first.str[lead] == '(';
    i32 depth = lisp ? -1 : 0;
    b32 typed = b_false; /* a line before was a type given apart (`f :: T`, `f : T`) */
    for (u32 l = n->name_line; l <= n->line1 && l < n->name_line + 8 && !end; l++) {
        String8 s = Str8Substr(text, line_at.v[l - 1], line_at.v[l]);
        while (s.size && (s.str[s.size - 1] == '\n' || s.str[s.size - 1] == '\r'))
            s = Str8Chop(s, 1);
        usize last = s.size;
        while (last && (s.str[last - 1] == ' ' || s.str[last - 1] == '\t'))
            last--;
        usize at = (usize)-1;
        b32 type_line = b_false;
        for (usize i = 0; i < last && at == (usize)-1; i++) {
            u8 ch = s.str[i], nx = i + 1 < last ? s.str[i + 1] : 0, pv = i ? s.str[i - 1] : 0;
            if (ch == '(' || ch == '[')
                depth++;
            else if (ch == ')' || ch == ']') {
                depth--;
                /* a Lisp form's parameters closed with its body still to come on the line: cut after them */
                if (lisp && l == n->name_line && depth == 0) {
                    usize rest = i + 1;
                    while (rest < last && (s.str[rest] == ' ' || s.str[rest] == '\t'))
                        rest++;
                    if (rest < last && s.str[rest] != ')')
                        at = i + 1;
                }
            } else if (depth <= 0) {
                if (ch == ':' && nx == ':')
                    type_line = b_true;
                if (ch == ':' && pv == ' ' && nx == ' ')
                    type_line = b_true;
                if (ch == '{')
                    at = i;
                else if (ch == ':' && nx == '=')
                    at = i;
                else if (ch == '=' && nx != '=' && nx != '>' && pv != '=' && pv != '!' && pv != '<' && pv != '>' &&
                         pv != ':' && pv != '+' && pv != '-' && pv != '*' && pv != '/')
                    at = i;
                else if (ch == ':' && i + 1 == last && pv != ':')
                    at = i;
                else if (ch == ',' && i + 4 < last && Str8HasPrefix(Str8Skip(Str8Prefix(s, last), i), Str8Lit(", do:")))
                    at = i;
                else if (ch == 'd' && nx == 'o' && i + 2 == last && (pv == ' ' || pv == ')'))
                    at = i;
            }
        }
        if (at != (usize)-1) {
            /* the equations after a type said apart: the type is the prototype */
            if (typed && l > n->name_line) {
                end = l - 1;
                break;
            }
            while (at && (s.str[at - 1] == ' ' || s.str[at - 1] == '\t'))
                at--;
            if (at <= lead_of(s)) {
                end = l > n->name_line ? l - 1 : l;
                break;
            } /* the brace on a line of its own */
            end = l;
            *cut_line = l;
            *cut_byte = (u32)at;
            break;
        }
        if (last && s.str[last - 1] == ';' && depth <= 0) {
            end = l;
            break;
        } /* a prototype already */
        if (type_line)
            typed = b_true;
        /* no opener: brackets closed, and the next line further in, not going on from this one */
        if (depth <= 0 && !typed && l < n->line1 && last) {
            u8 tail = s.str[last - 1];
            String8 next = Str8Substr(text, line_at.v[l], line_at.v[l + 1]);
            usize nl = lead_of(next);
            u8 head = nl < next.size ? next.str[nl] : 0;
            b32 goes_on = Str8FindByte(Str8Lit(",\\([|&+-*/<>=:."), tail) != STR8_NOT_FOUND ||
                          Str8FindByte(Str8Lit("-=|,.+*&:"), head) != STR8_NOT_FOUND;
            if (nl > lead && nl < next.size && !goes_on) {
                end = l;
                break;
            }
        }
    }
    if (!end)
        end = Min(n->line1, n->name_line + 7);
    /* a docstring that opens the body */
    if (end < n->line1) {
        String8 s = Str8Trim(Str8Substr(text, line_at.v[end], line_at.v[end + 1]));
        String8 q3 = Str8Lit("\"\"\""), q1 = Str8Lit("'''");
        b32 raw = s.size && s.str[0] == 'r';
        String8 body = raw ? Str8Skip(s, 1) : s;
        if (Str8HasPrefix(body, q3) || Str8HasPrefix(body, q1)) {
            String8 q = Str8HasPrefix(body, q1) ? q1 : q3;
            u32 l = end + 1;
            b32 closed = Str8FindSubstr(Str8Skip(body, 3), q) != STR8_NOT_FOUND;
            while (!closed && l < n->line1 && l < end + 40) {
                l++;
                closed = Str8FindSubstr(Str8Substr(text, line_at.v[l - 1], line_at.v[l]), q) != STR8_NOT_FOUND;
            }
            end = l;
        }
    }
    u32 span = n->line1 - n->line0 + 1, sig = end - n->line0 + 1;
    if (sig >= span && !*cut_byte)
        return 0;
    return Min(sig, span);
}

internal b32 callable_kind(String8 kind);

internal void node_finish(Arena *arena, PNode *n, String8 text, LineStarts line_at) {
    String8 own = Str8Substr(text, line_at.v[n->line0 - 1], line_at.v[n->line1]);
    u32 lines;
    n->hash = HashToHex(arena, HashBytes(own));
    Scan_TextMetrics(own, &lines, &n->cols);
    n->wraps = n->cols > LOPAN_WRAP ? Scan_TextWraps(own, LOPAN_WRAP) : 0;
    n->wraps_full = n->cols > LOPAN_FULL ? Scan_TextWraps(own, LOPAN_FULL) : 0;
    n->sig = callable_kind(n->kind) ? head_lines(n, text, line_at, &n->sig_line, &n->sig_byte) : 0;
}

/* nodes by parent, then by the name their id is made of (own) */
Slice(PNodes, PNode);
typedef struct {
    PNodes nodes;
    Strs own;
} SiblingNames;

internal int cmp_sibling_name(void const *a, void const *b, void *ctx) {
    SiblingNames *sn = ctx;
    PlaceAt const *pa = a, *pb = b;
    PlaceAt x = *pa, y = *pb;
    PlaceAt px = sn->nodes.v[x].parent, py = sn->nodes.v[y].parent;
    if (px != py)
        return px < py ? -1 : 1;
    int c = Str8Cmp(sn->own.v[x], sn->own.v[y]);
    if (c)
        return c;
    return (x > y) - (x < y); /* in source order */
}

/* the kinds of definition that have a body of code, where what is defined stays inside */
internal b32 callable_kind(String8 kind) {
    char const *k[] = { "fn", "method", "macro", "theorem", "instance", "label", "test" };
    for (u32 i = 0; i < ArrayCount(k); i++)
        if (Str8Match(kind, Str8Literal(k[i])))
            return b_true;
    return b_false;
}

/* a file's places being made from what its frontend said */
Slice(FDefs, FDef);
Slice(FAliases, FAlias);
Slice(PRefs, PRef);
Slice(FImps, FImp);
Slice(PNames, PName);
Slice(PSites, PSite);
Slice(Places, PlaceAt);
Slice(PlacesOrNone, PlaceAt);
Slice(Counts, u32);
typedef struct {
    PFile *f;
    FDefs defs; /* what its frontend said */
    FAliases aliases;
    Arena *arena; /* what the file keeps */
    String8 text;
    LineStarts line_at;
    PNodes nodes; /* room for as many as there can be, as in names and sites */
    u32 node_count;
    PlacesOrNone last_child; /* of each node, by node + 1; [0] is the file's */
    PNames names;            /* the names others can mean the nodes by */
    u32 name_count;
    PSites sites; /* where each definition's own name is written */
    u32 site_count;
    PlacesOrNone owner; /* the innermost node on each line */
} Assembly;

internal PName *name_add(Assembly *a, String8 name, PlaceAt node, b32 member, b32 private) {
    PName *n = &a->names.v[a->name_count++];
    n->name = name;
    n->node = node;
    n->member = member;
    n->private = private;
    return n;
}

/* where a definition's name is written, if the frontend said */
internal void site_add(Assembly *a, FDef *d, PlaceAt node) {
    if (!d->name_line) {
        return;
    }
    PSite *s = &a->sites.v[a->site_count++];
    s->name = d->name;
    s->line = d->name_line;
    s->col = d->name_col;
    s->node = node;
}

/* where each line starts, and past the last, the end of the text */
internal LineStarts line_starts(Arena *arena, String8 text, u32 lines) {
    LineStarts line_at = LineStartsMakeNoZero(arena, lines + 2);
    u32 l = 0;
    line_at.v[l++] = 0;
    for (usize i = 0; i < text.size && l <= lines; i++) {
        if (text.str[i] == '\n') {
            line_at.v[l++] = (u32)i + 1;
        }
    }
    while (l <= lines + 1) {
        line_at.v[l++] = (u32)text.size;
    }
    return line_at;
}

/* Each definition a node, inside the one around it (they come sorted, a
 * parent before its children). One with the same lines as the node around
 * it, or sharing a line with the node before it, is not a place of its own,
 * only another name; a signature and its clauses (one name, one kind,
 * nothing between) are one node. */
internal void place_defs(Assembly *a) {
    PFile *f = a->f;
    PNodes nodes = a->nodes;
    Places stack = PlacesMakeNoZero(a->arena, a->defs.count + 1);
    u32 depth = 0; /* the nodes around the next: no deeper than there are definitions */
    for (u32 i = 0; i < a->defs.count; i++) {
        FDef d = a->defs.v[i];
        if (d.line0 < 1) {
            d.line0 = 1;
        }
        if (d.line1 > f->lines) {
            d.line1 = f->lines;
        }
        if (!d.line1 || d.line1 < d.line0) {
            continue;
        }

        /* the node around it, and its last child so far */
        while (depth && nodes.v[stack.v[depth - 1]].line1 < d.line0) {
            depth--;
        }
        PlaceAt up = depth ? stack.v[depth - 1] : NONE;
        if (up != NONE && d.line1 > nodes.v[up].line1) {
            d.line1 = nodes.v[up].line1;
        }
        PlaceAt *last = &a->last_child.v[up == NONE ? 0 : up + 1];
        PlaceAt prev = *last;

        /* only another name of a node there is */
        PlaceAt merge = NONE;
        if (up != NONE && d.line0 == nodes.v[up].line0 && d.line1 == nodes.v[up].line1) {
            merge = up;
        } else if (prev != NONE && d.line0 <= nodes.v[prev].line1) {
            merge = prev;
        }
        if (merge != NONE) {
            site_add(a, &d, merge);
            if (!d.anon && d.name.size && !Str8Match(d.name, nodes.v[merge].name)) {
                name_add(a, d.name, merge, d.member, d.private);
            }
            continue;
        }

        /* another clause of the node before */
        PNode *pn = prev != NONE ? &nodes.v[prev] : 0;
        b32 clause = pn && !d.apart && !d.anon && !pn->anon && Str8Match(pn->name, d.name) &&
                     Str8Match(pn->kind, d.kind) && blank_lines(a->text, a->line_at, pn->line1 + 1, d.line0 - 1);
        if (clause) {
            pn->line1 = d.line1;
            site_add(a, &d, prev);
            stack.v[depth++] = prev;
            continue;
        }

        /* a node of its own */
        if (a->node_count == a->nodes.count) {
            continue;
        }
        PlaceAt at = a->node_count++;
        PNode *n = &nodes.v[at];
        n->kind = d.kind;
        n->name = d.name;
        n->line0 = d.line0;
        n->line1 = d.line1;
        n->parent = up;
        n->anon = d.anon;
        n->private = d.private;
        n->seq = d.seq;
        n->member = d.member;
        n->holder = d.holder;
        n->entry = d.entry;
        n->name_line = d.name_line;
        if (!d.anon && d.name.size) {
            name_add(a, d.name, at, d.member, d.private);
        }
        site_add(a, &d, at);
        *last = at;
        stack.v[depth++] = at;
    }
}

/* Other names a definition goes by, given to the node that owns their line.
 * An enumerator, a constructor, a constant in the body of a function is that
 * function's own: no name anyone else could mean (any language). */
internal void alias_names(Assembly *a) {
    PFile *f = a->f;
    for (u32 i = 0; i < a->aliases.count; i++) {
        FAlias *al = &a->aliases.v[i];
        PlaceAt at = al->line >= 1 && al->line <= f->lines ? a->owner.v[al->line] : NONE;
        if (at == NONE || Str8Match(a->nodes.v[at].name, al->name) || callable_kind(a->nodes.v[at].kind)) {
            continue;
        }
        name_add(a, al->name, at, a->nodes.v[at].member, a->nodes.v[at].private)->scoped = al->scoped;
    }
}

/* Ids: the file's path, #, then the names down to the node. A second of
 * the same name beside the first is ~2, and so on. */
internal void make_ids(Assembly *a, u32 def_nodes) {
    Arena *arena = a->arena;
    PNodes nodes = a->nodes;
    Strs own = StrsMake(arena, def_nodes);
    Places by_name = PlacesMakeNoZero(arena, def_nodes);
    Counts nth = CountsMake(arena, def_nodes);
    for (u32 i = 0; i < def_nodes; i++) {
        own.v[i] = nodes.v[i].name.size ? nodes.v[i].name : Str8Cat2(arena, Str8Lit("@"), nodes.v[i].kind);
        by_name.v[i] = i;
    }

    /* sorted by parent and name: a run of one name under one parent counts up */
    SiblingNames sn = { nodes, own };
    Sort(by_name.v, def_nodes, sizeof(u32), cmp_sibling_name, &sn);
    for (u32 k = 0; k < def_nodes; k++) {
        PlaceAt i = by_name.v[k];
        PlaceAt before = k ? by_name.v[k - 1] : NONE;
        b32 same = before != NONE && nodes.v[before].parent == nodes.v[i].parent && Str8Match(own.v[before], own.v[i]);
        nth.v[i] = same ? nth.v[before] + 1 : 1;
    }

    for (u32 i = 0; i < def_nodes; i++) { /* parents come before their children */
        PNode *n = &nodes.v[i];
        String8 up;
        if (n->parent == NONE) {
            up = Str8Cat2(arena, a->f->path, Str8Lit("#"));
        } else {
            up = Str8Cat2(arena, nodes.v[n->parent].id, Str8Lit("."));
        }
        if (nth.v[i] > 1) {
            n->id = Str8F(arena, "%.*s%.*s~%u", Str8Expand(up), Str8Expand(own.v[i]), nth.v[i]);
        } else {
            n->id = Str8Cat2(arena, up, own.v[i]);
        }
    }
}

internal b32 blank_line(Assembly *a, u32 line) {
    return blank_lines(a->text, a->line_at, line, line);
}

/* Text nodes for the lines of a container (NONE: the file) that no child
 * covers, without the blank lines at their ends: @head before the first
 * child, @after:CHILD after each. */
internal void text_gaps(Assembly *a, PlaceAt container, u32 def_nodes) {
    Arena *arena = a->arena;
    PNodes nodes = a->nodes;
    if (a->last_child.v[container == NONE ? 0 : container + 1] == NONE) {
        return; /* no children: its text is its own */
    }
    u32 from = container == NONE ? 1 : nodes.v[container].line0;
    u32 to = container == NONE ? a->f->lines : nodes.v[container].line1;
    String8 up;
    if (container == NONE) {
        up = Str8Cat2(arena, a->f->path, Str8Lit("#"));
    } else {
        up = Str8Cat2(arena, nodes.v[container].id, Str8Lit("."));
    }

    String8 after = { 0 };
    u32 line = from;
    b32 first = b_true;
    for (u32 k = 0; k <= def_nodes; k++) {
        b32 end = k == def_nodes;
        if (!end && nodes.v[k].parent != container) {
            continue;
        }
        /* the gap before child k (or before the end) */
        u32 g0 = line, g1 = end ? to : nodes.v[k].line0 - 1;
        while (g0 <= g1 && blank_line(a, g0)) {
            g0++;
        }
        while (g1 && g1 >= g0 && blank_line(a, g1)) {
            g1--;
        }
        if (g1 && g0 <= g1 && a->node_count < a->nodes.count) {
            PNode *n = &nodes.v[a->node_count++];
            n->kind = Str8Lit("text");
            n->line0 = g0;
            n->line1 = g1;
            n->parent = container;
            n->gap = b_true;
            n->anon = b_true;
            if (first) {
                n->id = Str8Cat2(arena, up, Str8Lit("@head"));
            } else {
                n->id = Str8F(arena, "%.*s@after:%.*s", Str8Expand(up), Str8Expand(after));
            }
            for (u32 l = g0; l <= g1; l++) {
                a->owner.v[l] = a->node_count - 1;
            }
        }
        if (end) {
            break;
        }
        first = b_false;
        after = Str8Skip(nodes.v[k].id, up.size);
        line = nodes.v[k].line1 + 1;
    }
}

/* What a file's frontend said (its definitions, aliases and mentions), made
 * into its places: nodes with ids, the names they go by, where those are
 * written, and the node each mention is in. */
internal void assemble(Project *p, PFile *f, FDefs defs, FAliases aliases) {
    SetCounted(f->nodes, f->node_count, (PNodes){ 0 });
    SetCounted(f->names, f->name_count, (PNames){ 0 });
    SetCounted(f->sites, f->site_count, (PSites){ 0 });
    if (!f->lines || !defs.count) {
        for (u32 i = 0; i < f->ref_count; i++) {
            f->refs[i].node = NONE;
        }
        return;
    }
    /* The text, read again for this: the project does not keep it (see
     * Code_Text). It may have changed since the file was listed; the next
     * refresh sees to that, and here the lines are counted again. */
    ArenaTemp tmp = ScratchGet(&p->arena, 1);
    String8 text = f->text.size ? f->text : OS_FileRead(tmp.arena, Str8PathJoin(tmp.arena, p->root, f->path));
    Scan_TextMetrics(text, &f->lines, &f->cols);

    Assembly a = { .f = f, .defs = defs, .aliases = aliases, .arena = p->arena, .text = text };
    a.line_at = line_starts(tmp.arena, text, f->lines);
    Sort(defs.v, defs.count, sizeof(FDef), cmp_fdef, 0);
    a.nodes = PNodesMake(p->arena, defs.count * 2 + 2);
    a.last_child = PlacesOrNoneMakeNoZero(tmp.arena, a.nodes.count + 1);
    a.names = PNamesMake(p->arena, defs.count + aliases.count + 1);
    a.sites = PSitesMake(p->arena, defs.count + 1);
    for (u32 i = 0; i < a.last_child.count; i++) {
        a.last_child.v[i] = NONE;
    }

    place_defs(&a);
    u32 def_nodes = a.node_count;

    /* the innermost definition on each line */
    a.owner = PlacesOrNoneMakeNoZero(tmp.arena, a.line_at.count); /* a place for each line, and for 0 */
    for (usize l = 0; l < a.owner.count; l++) {
        a.owner.v[l] = NONE;
    }
    for (u32 i = 0; i < def_nodes; i++) {
        for (u32 l = a.nodes.v[i].line0; l <= a.nodes.v[i].line1; l++) {
            a.owner.v[l] = i;
        }
    }

    alias_names(&a);
    make_ids(&a, def_nodes);
    for (u32 c = 0; c <= def_nodes; c++) {
        text_gaps(&a, c == def_nodes ? NONE : c, def_nodes);
    }
    for (u32 i = 0; i < a.node_count; i++) {
        node_finish(p->arena, &a.nodes.v[i], text, a.line_at);
    }

    /* each mention: the node its line is in */
    for (u32 i = 0; i < f->ref_count; i++) {
        PRef *r = &f->refs[i];
        r->node = r->line >= 1 && r->line <= f->lines ? a.owner.v[r->line] : NONE;
    }
    SetCounted(f->nodes, f->node_count, PNodesSub(a.nodes, 0, a.node_count));
    SetCounted(f->names, f->name_count, PNamesSub(a.names, 0, a.name_count));
    SetCounted(f->sites, f->site_count, PSitesSub(a.sites, 0, a.site_count));
    ScratchRelease(tmp);
}

/* ---- running the plugins ---- */

internal FileAt file_find(Project *p, InProject path) {
#define CBELT_UNSAFE "one past the last file"
    FileAt lo = 0, hi = p->file_count;
#undef CBELT_UNSAFE
    while (lo < hi) {
        FileAt mid = lo + (hi - lo) / 2;
        int c = Str8Cmp(p->files[mid].path, path);
        if (!c)
            return mid;
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return NONE;
}

/* where what an answer says of each file goes to be kept (kept_store), and the frontend's key; to: 0, it isn't kept */
typedef struct {
    Out *to;
    String8 cmd;
} Capture;

/* `said`: a file's lines in the answer */
#define CBELT_UNSAFE "it holds all it is given, and so nothing that points into it is lost"
internal void capture_file(Capture const *c, PFile const *f, String8 said) {
    if (!c->to || !said.size)
        return;
    b32 open_end = said.str[said.size - 1] != '\n';
    OutF(c->to, "F\t%.*s\t%.*s\t%llu\n", Str8Expand(f->hash), Str8Expand(c->cmd),
         (unsigned long long)(said.size + (open_end ? 1 : 0)));
    OutStr(c->to, said);
    if (open_end)
        OutStr(c->to, Str8Lit("\n"));
}
#undef CBELT_UNSAFE

/* the file of an answer being read: its records go into arrays whose room is known */
typedef struct {
    Project *p;
    Arena *tmp; /* fields with escapes, undone, until interned; and what assemble() uses up */
    Capture const *capture;
    PFile *f; /* 0: a file not wanted (not dirty, not known): its records are passed over */
    FDefs defs;
    FAliases aliases;
    PRefs refs;
    FImps imps;
    u32 def_count, alias_count, ref_count, imp_count; /* so many are read */
    usize seg;                                        /* where in the answer the file's lines began */
    usize paint_from, paint_to;                       /* and its colours; from 0 to 0: none yet */
} AnswerFile;

/* a line's fields, as they are (escapes not undone) */
typedef struct {
    String8 v[9];
    u32 count;
} Fields;

/* How many of each record the file that starts at `ahead` has, so each
 * array is made once at its size: grown by doubling in an arena, every
 * smaller copy would stay behind */
internal void answer_make_room(AnswerFile *a, String8 ahead) {
    u32 nd = 0, na = 0, nr = 0, ni = 0;
    while (ahead.size) {
        String8 l = Str8Eat(&ahead, '\n');
        if (l.size < 2 || l.str[1] != '\t')
            continue;
        u8 c = l.str[0];
        if (c == 'f')
            break;
        nd += c == 'd';
        na += c == 'a';
        nr += c == 'r';
        ni += c == 'i';
    }
    a->defs = FDefsMake(a->tmp, nd);
    a->aliases = FAliasesMake(a->tmp, na);
    a->refs = PRefsMakeNoZero(a->p->arena, nr);
    a->imps = FImpsMake(a->p->arena, ni);
}

/* A file whose answer is all read, up to `at`: its colours copied out of the answer (which goes once it is read), its nodes made
 * from its definitions. Those live in the answer's scratch, and are of no use after */
internal void answer_done(AnswerFile *a, String8 answer, usize at) {
    Project *p = a->p;
    PFile *f = a->f;
    if (!f)
        return;
    SetCounted(f->refs, f->ref_count, PRefsSub(a->refs, 0, a->ref_count));
    SetCounted(f->imps, f->imp_count, FImpsSub(a->imps, 0, a->imp_count));
    capture_file(a->capture, f, Str8Substr(answer, a->seg, at));
    f->paint_packed = paints_pack(p->arena, Str8Substr(answer, a->paint_from, a->paint_to));
    Sort(f->refs, f->ref_count, sizeof(PRef), cmp_pref, 0);
    assemble(p, f, FDefsSub(a->defs, 0, a->def_count), FAliasesSub(a->aliases, 0, a->alias_count));
    f->dirty = b_false;
}

/* f PATH, at `at` in the answer: the file before it is done, and this one begins, with the line at `next` */
internal void answer_file(AnswerFile *a, String8 path, String8 answer, usize at, usize next) {
    Project *p = a->p;
    answer_done(a, answer, at);
    a->seg = next;
    FileAt known = file_find(p, field(a->tmp, path));
    PFile *f = known != NONE && p->files[known].dirty ? &p->files[known] : 0;
    a->f = f;
    a->def_count = a->alias_count = a->ref_count = a->imp_count = 0;
    a->paint_from = a->paint_to = 0;
    if (!f)
        return;
    CutCounted(f->paints, f->paint_count, 0);
    f->mod_count = 0;
    answer_make_room(a, Str8Skip(answer, next));
}

#define CBELT_UNSAFE "a frontend says so: what comes from outside is what its place in the record says"
internal u32 line_read(String8 field) {
    return (u32)Str8ToU64(field, 10);
}
#undef CBELT_UNSAFE

/* d KIND LINE0 LINE1 NAME [FLAGS [NAME_LINE NAME_COL [HOLDER]]] */
internal void answer_def(AnswerFile *a, Fields *fld) {
    if (a->def_count == a->defs.count)
        return;
    FDef *d = &a->defs.v[a->def_count++];
    d->kind = interned(a->p, field(a->tmp, fld->v[1]));
    d->line0 = line_read(fld->v[2]);
    d->line1 = line_read(fld->v[3]);
    d->name = interned(a->p, field(a->tmp, fld->v[4]));
    String8 flags = fld->count > 5 ? fld->v[5] : (String8){ 0 };
    for (usize k = 0; k < flags.size; k++) {
        if (flags.str[k] == 'a')
            d->anon = b_true;
        if (flags.str[k] == 'p')
            d->private = b_true;
        if (flags.str[k] == 's')
            d->seq = b_true;
        if (flags.str[k] == 'm')
            d->member = b_true;
        if (flags.str[k] == 'e')
            d->entry = b_true;
        if (flags.str[k] == 'o')
            d->apart = b_true;
    }
    if (!d->name.size)
        d->anon = b_true;
    if (fld->count >= 8) {
        d->name_line = line_read(fld->v[6]);
        d->name_col = (u32)Str8ToU64(fld->v[7], 10);
    }
    if (fld->count >= 9)
        d->holder = interned(a->p, field(a->tmp, fld->v[8]));
}

/* a LINE NAME [FLAGS] */
internal void answer_alias(AnswerFile *a, Fields *fld) {
    if (a->alias_count == a->aliases.count)
        return;
    FAlias *al = &a->aliases.v[a->alias_count++];
    al->line = line_read(fld->v[1]);
    al->name = interned(a->p, field(a->tmp, fld->v[2]));
    al->scoped = fld->count > 3 && Str8FindByte(fld->v[3], 'n') != STR8_NOT_FOUND;
}

/* r TYPE LINE COL NAME [FLAGS [QUALIFIER]] */
internal void answer_ref(AnswerFile *a, Fields *fld) {
    if (a->ref_count == a->refs.count)
        return;
    PRef *x = &a->refs.v[a->ref_count++];
    x->type = atom(a->p, field(a->tmp, fld->v[1]));
    x->line = line_read(fld->v[2]);
    x->col = (u32)Str8ToU64(fld->v[3], 10);
    x->name = atom(a->p, field(a->tmp, fld->v[4]));
    x->node = NONE;
    x->member = fld->count > 5 && Str8FindByte(fld->v[5], 'm') != STR8_NOT_FOUND;
    x->common = fld->count > 5 && Str8FindByte(fld->v[5], 'c') != STR8_NOT_FOUND;
    x->scoped = fld->count > 5 && Str8FindByte(fld->v[5], 'n') != STR8_NOT_FOUND;
    x->qual = fld->count > 6 ? atom(a->p, field(a->tmp, fld->v[6])) : 0;
}

/* i LINE TARGET [FLAGS [ALIAS]] */
internal void answer_import(AnswerFile *a, Fields *fld) {
    if (a->imp_count == a->imps.count)
        return;
    FImp *im = &a->imps.v[a->imp_count++];
    String8 flags = fld->count > 3 ? fld->v[3] : (String8){ 0 };
    im->line = line_read(fld->v[1]);
    im->target = interned(a->p, field(a->tmp, fld->v[2]));
    im->passed = Str8FindByte(flags, 'x') != STR8_NOT_FOUND;
    im->qualified = Str8FindByte(flags, 'q') != STR8_NOT_FOUND;
    im->text = Str8FindByte(flags, 't') != STR8_NOT_FOUND;
    im->rooted = Str8FindByte(flags, 'r') != STR8_NOT_FOUND;
    im->alias = fld->count > 4 ? interned(a->p, field(a->tmp, fld->v[4])) : (String8){ 0 };
}

internal Fields answer_fields(String8 line) {
    Fields f = { 0 };
    while (f.count < ArrayCount(f.v)) {
        b32 last = Str8FindByte(line, '\t') == STR8_NOT_FOUND;
        f.v[f.count++] = Str8Eat(&line, '\t');
        if (last)
            break;
    }
    return f;
}

/* An answer, read where it is. What is kept is taken out of it: names
 * (interned, see atom()), numbers, and the lines of colour; nothing points
 * into it afterwards, so whoever holds it may let it go. */
internal void parse_answer(Project *p, String8 out, String8 who, b32 header_seen, Capture const *capture) {
    ArenaTemp tmp = ScratchGet(&p->arena, 1);
    AnswerFile a = { .p = p, .tmp = tmp.arena, .capture = capture };
    String8 whole = out;
    b32 header = header_seen;
    while (out.size) {
        usize at = whole.size - out.size;
        String8 line = Str8Eat(&out, '\n');
        if (!line.size)
            continue;
        /* A colour (most lines are). Colours are half of what a frontend
         * says, and only a file whose text is shown needs them: their lines
         * are noted where they are (copied out at the end of the file,
         * capture_file), and read when asked for (Code_Paint) */
        if (a.f && header && line.size > 2 && line.str[0] == 'p' && line.str[1] == '\t') {
            if (!p->colours)
                continue;
            if (!a.paint_to)
                a.paint_from = at;
            a.paint_to = at + line.size;
            continue;
        }
        Fields fld = answer_fields(line);
        u32 nf = fld.count;
        String8 r = fld.v[0];
        if (Str8Match(r, Str8Lit("lopan-front"))) {
            header = nf >= 2 && Str8ToU64(fld.v[1], 10) == 1;
            if (header)
                continue;
        }
        if (!header) {
            OS_EPrintF("warning: `%.*s` does not speak the frontend protocol; ignored\n", Str8Expand(who));
            ScratchRelease(tmp);
            return;
        }
        if (Str8Match(r, Str8Lit("f")) && nf >= 2) {
            answer_file(&a, fld.v[1], whole, at, whole.size - out.size);
            continue;
        }
        if (!a.f || r.size != 1)
            continue;
        switch (r.str[0]) {
        case 'd':
            if (nf >= 5)
                answer_def(&a, &fld);
            break;
        case 'a':
            if (nf >= 3)
                answer_alias(&a, &fld);
            break;
        case 'r':
            if (nf >= 5)
                answer_ref(&a, &fld);
            break;
        case 'i':
            if (nf >= 3)
                answer_import(&a, &fld);
            break;
        case 'm': /* m NAME */
            if (nf >= 2 && a.f->mod_count < ArrayCount(a.f->mods))
                a.f->mods[a.f->mod_count++] = interned(p, field(tmp.arena, fld.v[1]));
            break;
        default:
            break;
        }
    }
    answer_done(&a, whole, whole.size);
    ScratchRelease(tmp);
}

/* ---- what the frontends said, kept between runs ---- */

internal int cmp_kept(void const *a, void const *b, void *ctx) {
    (void)ctx;
    Kept const *x = a, *y = b;
    return Str8Cmp(x->key, y->key);
}

/* everything a frontend's answer depends on besides the file: the table,
 * the grammars and queries, the plugins beside this program */
internal String8 kept_stamp(Project *p, Arena *arena) {
    Out o = OutMake();
    OutStr(&o, p->grain);
    String8 dirs[2] = { p->home, Str8PathDir(OS_ExePath(arena)) };
    for (u32 d = 0; d < 2; d++) {
        if (!dirs[d].size)
            continue;
        /* where it is installed counts too: in a store every file has the same date */
        OutStr(&o, Str8Lit("\n"));
        OutStr(&o, dirs[d]);
        OS_DirEntries es = OS_DirListKinds(arena, dirs[d]);
        for (u32 i = 0; i < es.count; i++) {
#define CBELT_UNSAFE "there are es.count"
            String8 name = es.names[i];
#undef CBELT_UNSAFE
            OS_Stat st = OS_StatPath(Str8PathJoin(arena, dirs[d], name));
            if (st.kind != OS_Kind_File)
                continue;
            OutF(&o, "\n%.*s %llu %llu", Str8Expand(name), (unsigned long long)st.size, (unsigned long long)st.mtime);
        }
    }
    String8 stamp = HashToHex(arena, HashBytes(OutString(&o)));
    ArenaRelease(o.arena);
    return stamp;
}

internal void kept_load(Project *p) {
    p->kept_first = b_true;
    p->kept_stamp = kept_stamp(p, p->arena);
    String8 path = Code_CachePath(p, p->arena, "parsed");
    if (!path.size || p->kept_arena)
        return;
    p->kept_arena = ArenaAlloc(GB(8));
    String8 all = OS_FileRead(p->kept_arena, path);
    String8 head = Str8Eat(&all, '\n');
    String8 magic = Str8Eat(&head, '\t');
    if (!Str8Match(magic, Str8Lit("lopan-parsed 1")) || !Str8Match(head, p->kept_stamp))
        return;
    KeptArray kept = { 0 };
    while (all.size) {
        String8 line = Str8Eat(&all, '\n');
        String8 tag = Str8Eat(&line, '\t'), key = line; /* "hash<tab>cmd", as written */
        String8 hash = Str8Eat(&line, '\t'), cmd = Str8Eat(&line, '\t');
        usize n = (usize)Str8ToU64(line, 10);
        if (!Str8Match(tag, Str8Lit("F")) || n > all.size)
            break; /* cut short: what is whole is kept */
        KeptArrayPush(p->kept_arena, &kept,
                      (Kept){ .key = Str8Prefix(key, hash.size + 1 + cmd.size), .raw = Str8Prefix(all, n) });
        all = Str8Skip(all, n);
    }
    SetCounted(p->kept, p->kept_count, kept);
    Sort(p->kept, p->kept_count, sizeof(Kept), cmp_kept, 0);
}

internal Kept *kept_find(Project *p, String8 hash, String8 cmd) {
    if (!p->kept_count)
        return 0;
    u8 buf[160];
    if (hash.size + cmd.size + 1 > sizeof(buf))
        return 0;
    Buf b = BufOn(Str8Of(buf));
    BufStr(&b, hash);
    BufByte(&b, '	');
    BufStr(&b, cmd);
    String8 key = BufDone(&b);
    u32 lo = 0, hi = p->kept_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        int c = Str8Cmp(p->kept[mid].key, key);
        if (c == 0)
            return &p->kept[mid];
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return 0;
}

/* After the first refresh: the file is written again with what was of use
 * and what is new, so it does not keep every version a file ever had.
 * After later ones: what is new is added at its end. */
internal void kept_store(Project *p, Out *fresh) {
    Arena *arena = ArenaAlloc(MB(1));
    String8 path = Code_CachePath(p, arena, "parsed");
    if (path.size && p->kept_first) {
        u32 unused = 0;
        for (u32 i = 0; i < p->kept_count; i++)
            if (!p->kept[i].used)
                unused++;
        b32 there = p->kept_count != 0;
        if (!there || unused || OutString(fresh).size) {
            Out o = OutMake();
            OutF(&o, "lopan-parsed 1\t%.*s\n", Str8Expand(p->kept_stamp));
            for (u32 i = 0; i < p->kept_count; i++) {
                Kept *k = &p->kept[i];
                if (!k->used)
                    continue;
                OutF(&o, "F\t%.*s\t%llu\n", Str8Expand(k->key), (unsigned long long)k->raw.size);
                OutStr(&o, k->raw);
            }
            OutStr(&o, OutString(fresh));
            OS_MakeDirs(Str8PathDir(path));
            OS_FileWrite(path, OutString(&o));
            ArenaRelease(o.arena);
        }
    } else if (path.size && OutString(fresh).size) {
        OS_FileAppend(path, OutString(fresh));
    }
    if (p->kept_first) {
        SetCounted(p->kept, p->kept_count, (Kepts){ 0 });
        if (p->kept_arena)
            ArenaRelease(p->kept_arena);
        p->kept_arena = 0;
        p->kept_first = b_false;
    }
    ArenaRelease(arena);
}

Slice(FileAts, FileAt);

internal int cmp_file_size(void const *a, void const *b, void *ctx) {
    FileAt const *pa = a, *pb = b;
    Project *p = ctx;
    FileAt x = *pa, y = *pb;
    u64 sx = p->files[x].size, sy = p->files[y].size;
    if (sx != sy)
        return sx > sy ? -1 : 1;
    return (x > y) - (x < y);
}

/* The files frontend c is to read (changed, of its language, with lines),
 * their old answers cleared. A path with a newline in it cannot
 * be passed on a line. */
internal FileAts front_files(Project *p, FrontAt c, Arena *arena) {
    FileAts mine = FileAtsMakeNoZero(arena, p->file_count);
    u32 n = 0;
    for (u32 i = 0; i < p->file_count; i++) {
        PFile *f = &p->files[i];
        if (!f->dirty || f->front != c || !f->lines) {
            continue;
        }
        if (Str8FindByte(f->path, '\n') != STR8_NOT_FOUND) {
            continue;
        }
        SetCounted(f->refs, f->ref_count, (PRefs){ 0 });
        SetCounted(f->imps, f->imp_count, (FImps){ 0 });
        CutCounted(f->paints, f->paint_count, 0);
        mine.v[n++] = i;
    }
    return FileAtsSub(mine, 0, n);
}

/* Files read before, by this frontend as it is now: their kept answers are
 * taken. Those that are left. */
internal FileAts front_from_kept(Project *p, FrontCmd *fc, String8 cmd_key, FileAts mine) {
    Capture not_again = { 0 };
    Out again = OutMake();
    OutStr(&again, Str8Lit("lopan-front 1\n"));
    u32 left = 0;
    for (u32 k = 0; k < mine.count; k++) {
        PFile *f = &p->files[mine.v[k]];
        b32 keyable = Str8FindByte(f->path, '\t') == STR8_NOT_FOUND && Str8FindByte(f->path, '\\') == STR8_NOT_FOUND;
        Kept *kept = keyable ? kept_find(p, f->hash, cmd_key) : 0;
        if (!kept) {
            mine.v[left++] = mine.v[k];
            continue;
        }
        kept->used = b_true;
        OutStr(&again, Str8Lit("f\t"));
        OutStr(&again, f->path);
        OutStr(&again, Str8Lit("\n"));
        OutStr(&again, kept->raw);
    }
    if (left < mine.count) {
        parse_answer(p, OutString(&again), fc->line, b_true, &not_again);
    }
    ArenaRelease(again.arena);
    return FileAtsSub(mine, 0, left);
}

/* A few files, and a frontend that stays running: asked, with no start-up
 * to pay. False if it died (it is then run the usual way). */
internal b32 front_ask_server(Project *p, FrontCmd *fc, FileAts mine, Arena *scratch, Capture const *capture) {
    if (!fc->proc.pid) {
        front_serve(p, fc);
    }
    Out list = OutMake();
    for (u32 k = 0; k < mine.count; k++) {
        OutStr(&list, p->files[mine.v[k]].path);
        OutStr(&list, Str8Lit("\n"));
    }
    OutStr(&list, Str8Lit("\n"));
    String8 answer;
    fc->asked_ms = OS_NowMs();
    b32 answered = OS_ProcAsk(&fc->proc, scratch, OutString(&list), Str8Lit("."), &answer);
    if (answered) {
        parse_answer(p, answer, fc->line, b_true, capture);
    } else {
        OS_ProcStop(&fc->proc);
        fc->serves = b_false;
    }
    ArenaRelease(list.arena);
    return answered;
}

/* The files dealt out to as many runs as there are processors (its work is
 * all in reading code, file by file), by size, biggest first, each to the
 * run with the least so far, so the runs end together. */
#define CBELT_UNSAFE "each run owns two arenas, and cbelt follows no owner in an array"
internal void front_run_all(Project *p, FrontAt c, FileAts mine, Capture const *capture) {
    FrontCmd *fc = &p->cmds[c];
    u32 n = (u32)mine.count, runs = Min(OS_CpuCount(), (n + 15) / 16);
    runs = Clamp(1, runs, 32);
    Sort(mine.v, n, sizeof(FileAt), cmp_file_size, p);

    Out lists[32];
    u64 load[32] = { 0 };
    String8 inputs[32], outputs[32];
    Arena *arenas[32];
    i32 codes[32];
    for (u32 r = 0; r < runs; r++) {
        lists[r] = OutMake();
    }
    for (u32 k = 0; k < n; k++) {
        u32 least = 0;
        for (u32 r = 1; r < runs; r++) {
            if (load[r] < load[least]) {
                least = r;
            }
        }
        OutStr(&lists[least], p->files[mine.v[k]].path);
        OutStr(&lists[least], Str8Lit("\n"));
        load[least] += p->files[mine.v[k]].size + 2000;
    }
    for (u32 r = 0; r < runs; r++) {
        inputs[r] = OutString(&lists[r]);
    }
    u32 ok = OS_RunMany(fc->argv, fc->argc, p->root, p->quiet, runs, inputs, outputs, arenas, codes);

    /* exit 3 or not found: this frontend is not installed. Its files are
     * text, and it is not asked again. Anything else is said once. */
    for (u32 r = 0; r < runs && ok != runs; r++) {
        if (codes[r] == 3 || codes[r] == 127) {
            fc->missing = b_true;
        } else if (codes[r] != 0 && !fc->warned && !p->quiet) {
            fc->warned = b_true;
            OS_EPrintF("warning: frontend `%.*s` failed (exit %d); its files are shown as text\n", Str8Expand(fc->line),
                       codes[r]);
        }
    }
    for (u32 r = 0; r < runs; r++) {
        Capture none = { 0 }; /* an answer cut short is not kept */
        parse_answer(p, outputs[r], fc->line, b_false, codes[r] == 0 ? capture : &none);
        ArenaRelease(arenas[r]);
        ArenaRelease(lists[r].arena);
    }
}
#undef CBELT_UNSAFE

/* frontend c reads its files: from what was kept, from a frontend that
 * stays, or by running it. How many files it read. */
internal u32 front_read(Project *p, FrontAt c, Out *fresh) {
    FrontCmd *fc = &p->cmds[c];
    Arena *scratch = ArenaAlloc(GB(1));
    FileAts mine = front_files(p, c, scratch);
    if (fc->missing) {
        mine = (FileAts){ 0 };
    }
    String8 cmd_key = HashToHex(scratch, HashBytes(fc->line));
    if (mine.count && p->kept_count) {
        mine = front_from_kept(p, fc, cmd_key, mine);
    }
#define CBELT_UNSAFE "both are there until the answers are read, here"
    Capture capture = { p->keeps ? fresh : 0, cmd_key };
#undef CBELT_UNSAFE

    u32 parsed = 0;
    /* a few files changed in a project that is kept open: a frontend that
     * stays is asked, and started for it. Not at the first reading: that
     * one runs and ends, whatever the number of files */
    b32 a_change = p->read_once && p->keep_running;
    b32 few = mine.count && mine.count <= 8;
    if (few && fc->serves && a_change && front_ask_server(p, fc, mine, scratch, &capture)) {
        parsed = (u32)mine.count;
    } else if (mine.count) {
        front_run_all(p, c, mine, &capture);
        parsed = (u32)mine.count;
    }
    ArenaRelease(scratch);
    return parsed;
}

/* every changed file read by its frontend, then made into places; what was
 * read is kept for next time. How many files were read. */
internal u32 run_frontends(Project *p) {
    u32 parsed = 0;
    Out fresh = OutMake();
    OS_SetEnv("LOPAN_HOME", p->home);
    for (u32 c = 0; c < p->cmd_count; c++) {
        parsed += front_read(p, c, &fresh);
    }
    for (u32 i = 0; i < p->file_count; i++) {
        PFile *f = &p->files[i];
        if (!f->dirty) {
            continue;
        }
        Sort(f->refs, f->ref_count, sizeof(PRef), cmp_pref, 0);
        assemble(p, f, (FDefs){ 0 }, (FAliases){ 0 });
        f->dirty = b_false;
    }
    if (p->keeps) {
        kept_store(p, &fresh);
    }
    ArenaRelease(fresh.arena);
    p->read_once = b_true;
    return parsed;
}
