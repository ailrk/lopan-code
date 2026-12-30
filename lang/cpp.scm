; C++ for lopan-ts (c.scm plus classes, namespaces and methods). Capture names are explained in docs/frontends.md.

; ---- definitions ----

; (functions: below, under C++)

(type_definition
  type: (struct_specifier body: (_))
  declarator: (type_identifier) @name) @def.struct
(type_definition
  type: (union_specifier body: (_))
  declarator: (type_identifier) @name) @def.union
(type_definition
  type: (enum_specifier body: (_))
  declarator: (type_identifier) @name) @def.enum
(type_definition declarator: (type_identifier) @name) @def.type
(type_definition
  declarator: (function_declarator
    declarator: (parenthesized_declarator (pointer_declarator declarator: (type_identifier) @name)))) @def.type

(struct_specifier name: (type_identifier) @name body: (_)) @def.struct
(union_specifier  name: (type_identifier) @name body: (_)) @def.union
(enum_specifier   name: (type_identifier) @name body: (_)) @def.enum
(translation_unit (enum_specifier !name body: (_)) @def.enum)
(preproc_ifdef    (enum_specifier !name body: (_)) @def.enum)

(enumerator name: (identifier) @alias)
; enum class E { Red }: only as E::Red
(enum_specifier ["class" "struct"] body: (enumerator_list (enumerator name: (identifier) @alias.scoped)))

(preproc_def          name: (identifier) @name) @def.macro
(preproc_function_def name: (identifier) @name) @def.macro

; variables outside functions
(translation_unit (declaration declarator: [
  (identifier) @name
  (pointer_declarator declarator: (identifier) @name)
  (array_declarator declarator: (identifier) @name)
  (init_declarator declarator: [
    (identifier) @name
    (pointer_declarator declarator: (identifier) @name)
    (array_declarator declarator: (identifier) @name)])]) @def.var)

; `extern int x;` declares, it does not define
(declaration (storage_class_specifier) @_s (#eq? @_s "extern")) @skip

; ---- visible in this file only ----

; (.fn: not a function of a class. `static` there says that it needs no object, not that other files can't call it)
(function_definition (storage_class_specifier) @_s (#eq? @_s "static")) @private.fn
(declaration         (storage_class_specifier) @_s (#eq? @_s "static")) @private
; the usual macro names for `static`; tree-sitter reads them as the type
(function_definition type: (type_identifier) @_t
  (#any-of? @_t "internal" "local" "local_fn" "function" "static_fn" "INTERNAL")) @private.fn
(declaration type: (type_identifier) @_t
  (#any-of? @_t "internal" "global" "local_persist" "global_variable")) @private

; ---- called from outside the code: at the start, at the end ----

(function_definition (attribute_specifier (argument_list (identifier) @_a))
  (#any-of? @_a "constructor" "destructor")) @entry
(function_definition (attribute_specifier (argument_list (call_expression function: (identifier) @_a)))
  (#any-of? @_a "constructor" "destructor")) @entry

; ---- mentions ----

; a prototype: the header says the function exists; it does not use it
; and so does a name declared at the top of a file with nothing given to it (extern int x; CmdFn Cmd_Init, Cmd_Add;)
(declaration declarator: [
  (identifier) @ref.declare
  (function_declarator declarator: (identifier) @ref.declare)
  (pointer_declarator declarator: (function_declarator declarator: (identifier) @ref.declare))
  (pointer_declarator declarator: (pointer_declarator declarator: (function_declarator declarator: (identifier) @ref.declare)))
  (reference_declarator (function_declarator declarator: (identifier) @ref.declare))])
; a type only named here, its body elsewhere (typedef struct PackFile PackFile;)
(type_definition type: (struct_specifier name: (type_identifier) @ref.declare !body) declarator: (type_identifier) @ref.declare)
(type_definition type: (union_specifier name: (type_identifier) @ref.declare !body) declarator: (type_identifier) @ref.declare)
(type_definition type: (enum_specifier name: (type_identifier) @ref.declare !body) declarator: (type_identifier) @ref.declare)
; f(), f<int>(), a.f(), a.f<int>(), a.template f<int>(), a.X::f(), ::f(), and A::f() up to A::B::C::D::f() or ::A::B::C::f(): the last name before f
; says whose it is. Before `use`: of two on one name the first counts
; x.begin(), x.size(): what every container of the standard library has. Before the calls, for the same reason
((call_expression function: (field_expression field: (field_identifier) @ref.call.common))
  (#any-of? @ref.call.common "at" "back" "begin" "c_str" "cbegin" "cend" "clear" "count" "data" "empty" "end" "erase" "front" "get"
    "length" "pop_back" "pop_front" "push_back" "push_front" "rbegin" "rend" "resize" "size" "swap"))
(call_expression function: [
  (identifier) @ref.call (template_function name: (identifier) @ref.call)
  (field_expression field: [
    (field_identifier) @ref.call.member (template_method name: (field_identifier) @ref.call.member)
    (dependent_name (template_method name: (field_identifier) @ref.call.member))
    (qualified_identifier scope: [(namespace_identifier) @object (template_type name: (type_identifier) @object)]
      name: [(field_identifier) @ref.call.scoped (template_method name: (field_identifier) @ref.call.scoped)])])
  (qualified_identifier !scope name: [(identifier) @ref.call.scoped (template_function name: (identifier) @ref.call.scoped)])
  (qualified_identifier scope: [(namespace_identifier) @object (template_type name: (type_identifier) @object)]
    name: [(identifier) @ref.call.scoped (template_function name: (identifier) @ref.call.scoped)
      (dependent_name (template_function name: (identifier) @ref.call.scoped))])
  (qualified_identifier name: [
    (qualified_identifier scope: [(namespace_identifier) @object (template_type name: (type_identifier) @object)]
      name: [(identifier) @ref.call.scoped (template_function name: (identifier) @ref.call.scoped)
        (dependent_name (template_function name: (identifier) @ref.call.scoped))])
    (qualified_identifier name: [
      (qualified_identifier scope: [(namespace_identifier) @object (template_type name: (type_identifier) @object)]
        name: [(identifier) @ref.call.scoped (template_function name: (identifier) @ref.call.scoped)
          (dependent_name (template_function name: (identifier) @ref.call.scoped))])
      (qualified_identifier name: [
        (qualified_identifier scope: [(namespace_identifier) @object (template_type name: (type_identifier) @object)]
          name: [(identifier) @ref.call.scoped (template_function name: (identifier) @ref.call.scoped)
            (dependent_name (template_function name: (identifier) @ref.call.scoped))])])])])])
; X::f only spoken of: &X::f, X::Red; and X::Type
(qualified_identifier scope: [(namespace_identifier) @object (template_type name: (type_identifier) @object)]
  name: [(identifier) @ref.use.scoped (type_identifier) @ref.use.scoped (template_type name: (type_identifier) @ref.use.scoped)
    (qualified_identifier scope: [(namespace_identifier) @ref.use.scoped (template_type name: (type_identifier) @ref.use.scoped)])])
; the language's own library: std::max is no max of the project
(qualified_identifier scope: (namespace_identifier) @_n name: [
  (identifier) @skip (type_identifier) @skip (template_function name: (identifier) @skip) (template_type name: (type_identifier) @skip)
  (qualified_identifier name: [
    (identifier) @skip (type_identifier) @skip (template_function name: (identifier) @skip) (template_type name: (type_identifier) @skip)])]
  (#eq? @_n "std"))
(type_identifier) @ref.use
(identifier) @ref.use
(preproc_arg) @scan.use

(preproc_include path: (string_literal) @import.text)
; #include CONFIG_H: which one isn't known here, but that there is one is
(preproc_include path: [(identifier) (call_expression)] @import.text)
; <x.h>: the C library's and the system's own names are not of the project, whatever it calls so; nor is a config.h, which
; configure makes
((preproc_include path: (system_lib_string) @import.rooted)
  (#not-any-of? @import.rooted
    "<assert.h>" "<complex.h>" "<ctype.h>" "<errno.h>" "<fenv.h>" "<float.h>" "<inttypes.h>" "<iso646.h>" "<limits.h>"
    "<locale.h>" "<math.h>" "<setjmp.h>" "<signal.h>" "<stdalign.h>" "<stdarg.h>" "<stdatomic.h>" "<stdbit.h>" "<stdbool.h>"
    "<stdckdint.h>" "<stddef.h>" "<stdint.h>" "<stdio.h>" "<stdlib.h>" "<stdnoreturn.h>" "<string.h>" "<tgmath.h>"
    "<threads.h>" "<time.h>" "<uchar.h>" "<wchar.h>" "<wctype.h>"
    "<aio.h>" "<cpio.h>" "<dirent.h>" "<dlfcn.h>" "<fcntl.h>" "<fmtmsg.h>" "<fnmatch.h>" "<ftw.h>" "<glob.h>" "<grp.h>"
    "<iconv.h>" "<langinfo.h>" "<libgen.h>" "<monetary.h>" "<mqueue.h>" "<ndbm.h>" "<netdb.h>" "<nl_types.h>" "<poll.h>"
    "<pthread.h>" "<pwd.h>" "<regex.h>" "<sched.h>" "<search.h>" "<semaphore.h>" "<spawn.h>" "<strings.h>" "<syslog.h>"
    "<tar.h>" "<termios.h>" "<ulimit.h>" "<unistd.h>" "<utime.h>" "<utmpx.h>" "<wordexp.h>"
    "<alloca.h>" "<byteswap.h>" "<elf.h>" "<endian.h>" "<err.h>" "<error.h>" "<execinfo.h>" "<features.h>" "<getopt.h>"
    "<libintl.h>" "<link.h>" "<malloc.h>" "<memory.h>" "<paths.h>" "<sysexits.h>"
    "<fts.h>" "<ifaddrs.h>" "<mntent.h>" "<net/ethernet.h>" "<net/if.h>" "<net/if_arp.h>" "<obstack.h>" "<printf.h>" "<pty.h>"
    "<resolv.h>" "<shadow.h>" "<syscall.h>" "<ucontext.h>" "<utmp.h>" "<values.h>" "<wait.h>"
    "<config.h>")
  (#not-match? @import.rooted "^<(sys|arpa|netinet)/"))

; ---- names that stay inside a function ----

(parameter_declaration declarator: [
  (identifier) @local
  (pointer_declarator declarator: (identifier) @local)
  (pointer_declarator (pointer_declarator declarator: (identifier) @local))
  (reference_declarator (identifier) @local)
  (array_declarator declarator: (identifier) @local)])
(compound_statement (declaration declarator: [
  (identifier) @local
  (pointer_declarator declarator: (identifier) @local)
  (array_declarator declarator: (identifier) @local)
  (reference_declarator (identifier) @local)
  (init_declarator declarator: [
    (identifier) @local
    (pointer_declarator declarator: (identifier) @local)
    (reference_declarator (identifier) @local)
    (array_declarator declarator: (identifier) @local)])]))
(for_statement initializer: (declaration declarator: (init_declarator declarator: [
  (identifier) @local (pointer_declarator declarator: (identifier) @local) (reference_declarator (identifier) @local)])))
; for (auto &x : list), auto [x, y] = ..., if (int x = f()), if (int x = f(); x > 1), [x = f()] {}
(for_range_loop declarator: [
  (identifier) @local (pointer_declarator declarator: (identifier) @local) (reference_declarator (identifier) @local)])
(structured_binding_declarator (identifier) @local)
(if_statement condition: (condition_clause initializer: (init_statement (declaration declarator: (init_declarator declarator: [
  (identifier) @local (pointer_declarator declarator: (identifier) @local) (reference_declarator (identifier) @local)])))))
(lambda_capture_initializer left: (identifier) @local)
(condition_clause value: (declaration declarator: [
  (identifier) @local (pointer_declarator declarator: (identifier) @local) (reference_declarator (identifier) @local)]))
(preproc_params (identifier) @local)

(comment) @doc

; `typedef struct Foo Foo;` announces a type, the body is elsewhere
(type_definition type: (struct_specifier !body)) @skip
(type_definition type: (union_specifier !body)) @skip
(type_definition type: (enum_specifier !body)) @skip

; ---- colours ----

(comment) @paint.comment
(string_literal) @paint.string
(char_literal) @paint.string
(system_lib_string) @paint.string
(number_literal) @paint.number
(primitive_type) @paint.type
(sized_type_specifier) @paint.type
"if" @paint.keyword
"else" @paint.keyword
"for" @paint.keyword
"while" @paint.keyword
"do" @paint.keyword
"switch" @paint.keyword
"case" @paint.keyword
"default" @paint.keyword
"return" @paint.keyword
"break" @paint.keyword
"continue" @paint.keyword
"goto" @paint.keyword
"struct" @paint.keyword
"union" @paint.keyword
"enum" @paint.keyword
"typedef" @paint.keyword
"sizeof" @paint.keyword
"static" @paint.keyword
"extern" @paint.keyword
"const" @paint.keyword
"inline" @paint.keyword
"volatile" @paint.keyword
"#include" @paint.keyword
"#define" @paint.keyword
"#if" @paint.keyword
"#ifdef" @paint.keyword
"#ifndef" @paint.keyword
"#else" @paint.keyword
"#elif" @paint.keyword
"#endif" @paint.keyword

; ---- C++ ----

(class_specifier name: (type_identifier) @name body: (_)) @def.class
; (a namespace is not a place of its own: what is in it belongs to the file)
; Functions. What one gives back stands around its name: `T f()` is a function_declarator, `T *f()` and `T &f()` have one more
; around it, `T **f()` and `T *&f()` two. So the name is looked for in three places. (Not at any depth: a parameter can be a
; function, too.) Every pattern here costs lopan-ts 10 to 30 ms at its start, however little it catches: so one takes as many kinds
; of names as it can, and what a name tells is marked on the name.
; @entry: called by the language itself. `a + b` names no function, and who uses an operator can't be seen
(field_declaration_list [
  (function_definition declarator: [
    (function_declarator declarator: (operator_name) @name @entry)
    (_ (function_declarator declarator: (operator_name) @name @entry))
    (_ (_ (function_declarator declarator: (operator_name) @name @entry)))]) @def.method
  (template_declaration (function_definition declarator: [
    (function_declarator declarator: (operator_name) @name @entry)
    (_ (function_declarator declarator: (operator_name) @name @entry))
    (_ (_ (function_declarator declarator: (operator_name) @name @entry)))]) @def.method)])
(function_definition declarator: [
  (function_declarator declarator: [(field_identifier) @name (destructor_name) @name @entry])
  (_ (function_declarator declarator: [(field_identifier) @name (destructor_name) @name @entry]))
  (_ (_ (function_declarator declarator: [(field_identifier) @name (destructor_name) @name @entry])))]) @def.method
; f, operator+, f<int>, and outside their class A::f, A::B::f, A::B::C::f
(function_definition declarator: [
  (function_declarator declarator: [(identifier) @name (operator_name) @name @entry (template_function name: (identifier) @name)
    (qualified_identifier scope: [(namespace_identifier) @object (template_type name: (type_identifier) @object)]? name: [(identifier) @name @member (operator_name) @name @member @entry (destructor_name) @name @member @entry
      (qualified_identifier scope: [(namespace_identifier) @object (template_type name: (type_identifier) @object)]? name: [(identifier) @name @member (operator_name) @name @member @entry (destructor_name) @name @member @entry
        (qualified_identifier scope: [(namespace_identifier) @object (template_type name: (type_identifier) @object)]? name: [(identifier) @name @member (operator_name) @name @member @entry (destructor_name) @name @member @entry])])])])
  (_ (function_declarator declarator: [(identifier) @name (operator_name) @name @entry (template_function name: (identifier) @name)
    (qualified_identifier scope: [(namespace_identifier) @object (template_type name: (type_identifier) @object)]? name: [(identifier) @name @member (operator_name) @name @member @entry (destructor_name) @name @member @entry
      (qualified_identifier scope: [(namespace_identifier) @object (template_type name: (type_identifier) @object)]? name: [(identifier) @name @member (operator_name) @name @member @entry (destructor_name) @name @member @entry
        (qualified_identifier scope: [(namespace_identifier) @object (template_type name: (type_identifier) @object)]? name: [(identifier) @name @member (operator_name) @name @member @entry (destructor_name) @name @member @entry])])])]))
  (_ (_ (function_declarator declarator: [(identifier) @name (operator_name) @name @entry (template_function name: (identifier) @name)
    (qualified_identifier scope: [(namespace_identifier) @object (template_type name: (type_identifier) @object)]? name: [(identifier) @name @member (operator_name) @name @member @entry (destructor_name) @name @member @entry
      (qualified_identifier scope: [(namespace_identifier) @object (template_type name: (type_identifier) @object)]? name: [(identifier) @name @member (operator_name) @name @member @entry (destructor_name) @name @member @entry
        (qualified_identifier scope: [(namespace_identifier) @object (template_type name: (type_identifier) @object)]? name: [(identifier) @name @member (operator_name) @name @member @entry (destructor_name) @name @member @entry])])])])))]) @def.fn
; ... and the rare ones: `T ***f()`, `T (*f())(int)`, `T (&f())[3]`
(function_definition declarator: [
  (pointer_declarator (_ (_ (function_declarator declarator: [(identifier) (field_identifier)] @name))))
  (_ declarator: (parenthesized_declarator (_ (function_declarator declarator: [(identifier) (field_identifier)] @name))))]) @def.fn
; operator bool(): its type is its name, and it has no function_declarator
(field_declaration_list (function_definition declarator: (operator_cast) @name @entry) @def.method)
(function_definition declarator: (qualified_identifier scope: [(namespace_identifier) @object (template_type name: (type_identifier) @object)]?
  name: (operator_cast) @name @member @entry)) @def.fn

(alias_declaration name: (type_identifier) @name) @def.type
(field_declaration_list (function_definition) @member)
(field_declaration_list (template_declaration (function_definition) @member))
(template_declaration) @outer

(namespace_identifier) @ref.use

(optional_parameter_declaration declarator: (identifier) @local)
(template_declaration parameters: (template_parameter_list [
  (type_parameter_declaration (type_identifier) @local) (variadic_type_parameter_declaration (type_identifier) @local)
  (optional_type_parameter_declaration name: (type_identifier) @local)])) @local.in
; a local ends with its block, or with what it is declared in the head of
[(lambda_expression) (compound_statement) (for_statement) (for_range_loop) (if_statement) (while_statement) (switch_statement)
  (catch_clause)] @scope

(raw_string_literal) @paint.string
[(true) (false) (null) (this)] @paint.number
"class" @paint.keyword
"namespace" @paint.keyword
"template" @paint.keyword
"typename" @paint.keyword
"public" @paint.keyword
"private" @paint.keyword
"protected" @paint.keyword
"virtual" @paint.keyword
"override" @paint.keyword
"new" @paint.keyword
"delete" @paint.keyword
"try" @paint.keyword
"catch" @paint.keyword
"throw" @paint.keyword
"using" @paint.keyword
"constexpr" @paint.keyword
"auto" @paint.keyword
"operator" @paint.keyword
"friend" @paint.keyword
"explicit" @paint.keyword
"noexcept" @paint.keyword
"nullptr" @paint.keyword
