/* -*- Mode: C; indent-tabs-mode: nil; c-basic-offset: 4 -*- */

/* Badly Coded BASIC (BCBASIC), a product of Badly Coded, Inc. */

/* This is an example insecure program for CSci 4271 only: don't copy
   code from here to any program that is supposed to work
   correctly! */

/* This disables some defense mechanisms. */
#undef _FORTIFY_SOURCE

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* These are the include files needed for Unicode string support. */
#include <locale.h>
#include <wchar.h>

/* BCBASIC standardizes on 64-bit signed integers for integer values
   in the language, and unsigned 64-bit integers for line numbers, so
   it depends on the int64_t and uint64_t types. At the moment the
   code also asssumes in the standard library interfaces it uses that
   "long" and "unsigned long" are sufficient to hold these. */
#include <stdint.h>

/* This header file is from C11, but it only affects compiler warnings
   so you could remove "noreturn" it if it's a portability problem. */
#include <stdnoreturn.h>

/* Most of this program would be portable to non-Unix C environments,
   but we use the stat() system call to check the size of the input
   program before reading it. */
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>

/* Compute the smaller (resp., larger) of two values */
#define MIN(x, y) ((x) < (y) ? (x) : (y))
#define MAX(x, y) ((x) > (y) ? (x) : (y))

/* Print an error message, and then exit. We typically use this
   function if there is no extra information in the error, and an
   analogous combination of fprintf and exit directly, otherwise. */
noreturn void fatal(const char *msg) {
    fprintf(stderr, "%s\n", msg);
    exit(1);
}

/* To reduce the need for error checking code elsewhere in the
   program, this wrapper around malloc() will print an error message
   and then exit the program if an allocation fails. */
void *xmalloc(size_t size) {
    void *p = malloc(size);
    if (!p) {
        fprintf(stderr, "Out of memory in allocation of %zu bytes\n", size);
        exit(1);
    }
    return p;
}

/* xstrndup wraps strndup similarly to xmalloc with malloc. */
char *xstrndup(const char *s, size_t size) {
    char *p = strndup(s, size);
    if (!p) {
        fprintf(stderr, "Out of memory in allocation of up to %zu bytes\n",
                size);
        exit(1);
    }
    return p;
}

/* These functions with names ending in _c are analogous to the
   similarly-named functions from ctype.h, except that they are
   designed to work on plain "char" values, rather than "unsigned char
   or EOF". These definitions are all based on ASCII, because BCBASIC
   is ASCII-based except for string constants. */
/* Decimal digit */
int isdigit_c(char c) {
    return c >= '0' && c <= '9';
}

/* Upper or lower-case letter. */
int isalpha_c(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

/* As in C, the first character of an identifier is either a letter or
   an underscore. */
int isident_first_c(char c) {
    return isalpha_c(c) || c == '_';
}

/* After the first character, identifiers can also contain digits. */
int isident_rest_c(char c) {
    return isalpha_c(c) || c == '_' || isdigit_c(c);
}

/* Pre-declare structures that are pointed to by the global
   interpreter struct. The contents of these structures will be given
   later in the appropriate sections. */
struct var; /* a variable */
struct stmt; /* a statement */

/* This structure is the root of all the mutable state that we
   maintain for the parsing and execution of a single program. At the
   moment we only ever execute one program, so these could have also
   been globals. But encapsulating them in a structure will make it
   easier to support multiple programs in the future. */
struct interp {
    /* As we parse the program, we maintain all the variables in an
       unordered singly-linked list with "vars_head" as the starting
       point. */
    struct var *vars_head;

    /* Statements are kept in a singly-linked list sorted by line
       number: we use these links for normal control flow (other than
       goto), and to look up statements by their line number.  Note
       that though it is a good practice, it is not required that the
       statements appear in order in the file. */

    /* This pointer is the root of the linked list of statements. */
    struct stmt *first_stmt;

    /* Because the most common place to insert new statements into the
       linked list is at the end, we maintain a pointer to a position
       near the end of the list to accelerate insertions near the
       end. Specifically we keep a pointer to the next pointer of the
       last statement that came before the statement we most recently
       inserted. */
    struct stmt **last_prev_stmt;
};

/* Create a new, empty interpreter structure. A program starts with no
   variables and no statements. */
struct interp *new_interp(void) {
    struct interp *interp_p = xmalloc(sizeof(struct interp));
    interp_p->vars_head = 0;
    interp_p->first_stmt = 0;
    interp_p->last_prev_stmt = 0;
    return interp_p;
}

/* Section: variables */

/* Variables in BCBASIC have a simple dynamic type system. They start
   out as uninitialized, and it is an error to read from an
   uninitialized variable before it has been written to. The first
   operation that writes to a variable establishes it as an integer
   or a string, and subsequent operations have to match. */
enum var_type {
    UNINIT,
    INT,
    STRING
};

/* To allow strings to contain internal null characters, they are
   represented with a special value larger than any Unicode codepoint,
   while a wchar_t value of 0 is reserved as a string terminator. */
#define WNULL_CHR 0x110000

/* This structure contains all the information about one
   variable. Variables are stored in a singly-linked list by the
   "next" field, and each variable records its name, but these are
   only used during translation and for error messages. In execution,
   statements link directly to the relevant variables. If the type is
   INT, then the int_val field is relevant; if the type is STRING,
   then str_val and length are relevant. */
struct var {
    /* This could almost be a const char *, since we don't modify
       the string except to free it. */
    char *name;
    struct var *next;
    enum var_type type;
    union {
        int64_t int_val;
        /* str_val points at a null-terminated string of wchar_t
           values (ints), each of which is a Unicode code point or
           WNULL_CHR.  */
        wchar_t *str_val;
    };
    /* The length of a string is the number of characters, and should
       always equal wcslen(str_val). */
    int64_t length;
};

/* Look up a variable based on its name. Note that the name pointer p
   may not be null-terminated; instead the separate length argument
   determines where it ends. We do it this way to reduce the number of
   times the name has to be copied, since it isn't null-terminated in
   the program text. Returns NULL if no variable with that name
   exists. */
struct var *lookup_var(struct interp *interp_p, const char *p, size_t len) {
    struct var *vp;
    for (vp = interp_p->vars_head; vp; vp = vp->next) {
        if (strlen(vp->name) == len && memcmp(p, vp->name, len) == 0)
            return vp;
    }
    return 0;
}

/* Return the variable for a name, creating it as an uninitialized
   variable if it does not already exist. */
struct var *intern_var(struct interp *interp_p, const char *p, size_t len) {
    struct var *vp = lookup_var(interp_p, p, len);
    if (vp)
        return vp;
    vp = xmalloc(sizeof(struct var));
    vp->name = xstrndup(p, len);
    vp->type = UNINIT;
    vp->next = interp_p->vars_head;
    interp_p->vars_head = vp;
    return vp;
}

/* Release the memory used for storage of variables, including the
   string storage for string variables. */
void free_vars(struct interp *interp_p) {
    struct var *next_var, *vp;
    for (vp = interp_p->vars_head; vp; vp = next_var) {
        free(vp->name);
        if (vp->type == STRING)
            free(vp->str_val);
        next_var = vp->next;
        free(vp);
    }
}

/* Section: parsing */

/* BCBASIC doesn't have a complex expression syntax: there's only one
   operation per code line. Because of this, most places where an
   integer value would go there can only be a constant integer, a
   constant string, or the name of a variable. Collectively we call
   these "simple expressions", or "simple" for short. Because the
   varying parts of statements are mostly simple expressions, they are
   also used as the return values for parsing functions. */
enum simple_type {
    INT_CONST,
    STR_CONST,
    VAR
};

/* A simple expression is represented by either a 64-bit integer
   constant, a wide character pointer for a string constant, or a
   pointer to a variable. The choice between these is based on the
   "type" field. */
struct simple {
    enum simple_type type;
    union {
        int64_t int_const;
        /* This could almost be a const *, since we don't modify the
           string except to free it. */
        wchar_t *str_const;
        struct var *var_ref;
    };
};

/* Parser for an integer constant, which can only be a positive or
   negative decimal. Input P points to a point in the source code. If
   it contains an integer constant, RES is updated to hold the
   constant, and an advanced source code pointer is returned. If the P
   does not point to a valid integer constant, returns 0. */
const char *scan_int(const char *p, struct simple *res) {
    long parsed;
    char *end;
    if (*p != '-' && !isdigit_c(*p))
        return 0;
    parsed = strtol(p, &end, 10);
    if (p == end) {
        return 0;
    }
    res->type = INT_CONST;
    res->int_const = (int64_t)parsed;
    return end;
}

/* Parser for a variable. This follows an analogous calling convention
   as scan_int. */
const char *scan_var(struct interp *interp_p, const char *p,
                     struct simple *res) {
    const char *start = p;
    if (!isident_first_c(*p))
        return 0;
    p++;
    while (isident_rest_c(*p))
        p++;
    res->type = VAR;
    res->var_ref = intern_var(interp_p, start, p - start);
    return p;
}

/* Process a UTF-8-encoded string, converting it to our incremented
   wide character internal representation. For instance, this is done
   for string constants. */
wchar_t *convert_from_utf8(const char *s, size_t size) {
    /* We conservatively allocate one wide character for each byte in
       the input, plus one for the terminator. This is tight in the
       common case of an ASCII string. */
    wchar_t *wstr = xmalloc((size + 1) * sizeof(wchar_t));
    wchar_t *wp = wstr;
    mbstate_t mbs;
    int i;
    memset(&mbs, 0, sizeof(mbs));
    for (i = 0; i < size; ) {
        if (s[i] == 0) {
            /* A character value of zero needs to be a special case
               because for us it is not a terminator, but for mbrtowc
               it would be. */
            *wp++ = WNULL_CHR;
            i++;
        } else {
            wchar_t wc;
            size_t res;
            res = mbrtowc(&wc, s + i, size - i, &mbs);
            if (res == -1 || res == -2) {
                fatal("Illegal UTF-8 sequence");
            } else {
                *wp++ = wc;
                i += res;
            }
        }
    }
    *wp++ = 0;
    return wstr;
}

/* This function is roughly the inverse of convert_from_utf8: it takes
   a string in our wide character internal representation, and prints
   the corresponding UTF-8 encoded string on the supplied
   stream. Except for special cases, it is similar to fprintf(stream,
   "%ls", wstr). */
void print_to_utf8(FILE *stream, const wchar_t *wstr) {
    const wchar_t *wp;
    size_t len;
    mbstate_t mbs;
    char buf[24];
    memset(&mbs, 0, sizeof(mbs));
    for (wp = wstr; *wp; wp++) {
        wchar_t wc = *wp;
        if (wc == WNULL_CHR) {
            /* Special case for a null character, to treat it just the
               same as any other 1-byte character. */
            putc(0, stream);
        } else {
            len = wcrtomb(buf, wc, &mbs);
            if (len == -1) {
                /* This failure shouldn't happen if we keep all our
                   wide characters in the correct Unicode range. */
                fatal("Unexpected failure of UTF-8 conversion");
            } else {
                assert(len >= 1 && len <= 4);
                fwrite(buf, sizeof(char), len, stream);
            }
        }
    }
}

/* Parser for a string constant. This follows an analogous calling
   convention as scan_int. */
const char *scan_str(const char *p, struct simple *res) {
    /* String constants may contain arbitrary characters other than
       double quote or newline (encoded in UTF-8), but there is no
       escape syntax. */
    const char *start;
    if (*p != '"')
        return 0;
    p++;
    start = p;
    while (*p != '"') {
        if (*p == '\n' || !*p)
            return 0;
        p++;
    }
    assert(*p == '"');
    res->type = STR_CONST;
    res->str_const = convert_from_utf8(start, p - start);
    p++;
    return p;
}

/*
  This function matches one line of the source code against a syntax
  pattern somewhat like the C standard library function "scanf". LINE
  should be a null-terminated string, not including the
  newline. FORMAT is the format string. RES and ERR_POS are output
  parameters. If the line matches the format, then data corresponding
  to the format specifiers and digits are written into up to 4
  positions in RES, and the number of entries written is returned. If
  the line does not match, the return value is 0, and ERR_POS is
  updated to the furthest point the parsing reached before failing.

  The following syntaxes are special in the format:

  %d = integer
  %v = variable identifier
  %e = simple (integer) expression, i.e. either %d or %v
  %s = string constant
  %E = any of %d, %v, or %s
  %% = a literal percent sign
  " " = 1 or more whitespace characters (space, tab)
  _ = 0 or more whitespace characters
  0-9 = write a constant integer (to distinguish cases)

  Whitespace before the format should already have been skipped, while
  every line implicitly ends with optional whitespace.
*/
int scan_line(struct interp *interp_p, const char *line, const char *format,
              struct simple *res, int *err_pos) {
    const char *p = line;
    const char *f;
    int j = 0;
    for (f = format; *f; f++) {
        if (*f == '_') {
            while (*p == ' ' || *p == '\t')
                p++;
        } else if (*f == ' ') {
            if (*p != ' ' && *p != '\t')
                goto fail;
            while (*p == ' ' || *p == '\t')
                p++;
        } else if (*f >= '0' && *f <= '9') {
            int num = *f - '0';
            res[j].type = INT_CONST;
            res[j++].int_const = num;
        } else if (*f == '%') {
            f++;
            if (*f == 'd') {
                p = scan_int(p, &res[j]);
                if (p) j++; else goto fail;
            } else if (*f == 'v') {
                p = scan_var(interp_p, p, &res[j]);
                if (p) j++; else goto fail;
            } else if (*f == 'e') {
                if (*p == '-' || isdigit_c(*p)) {
                    p = scan_int(p, &res[j]);
                } else if (isident_first_c(*p)) {
                    p = scan_var(interp_p, p, &res[j]);
                } else {
                    goto fail;
                }
                if (p) j++; else goto fail;
            } else if (*f == 's') {
                p = scan_str(p, &res[j]);
                if (p) j++; else goto fail;
            } else if (*f == 'E') {
                if (*p == '-' || isdigit_c(*p)) {
                    p = scan_int(p, &res[j]);
                } else if (isident_first_c(*p)) {
                    p = scan_var(interp_p, p, &res[j]);
                } else if (*p == '"') {
                    p = scan_str(p, &res[j]);
                } else {
                    goto fail;
                }
                if (p) j++; else goto fail;
            } else if (*f == '%') {
                /* %% matches a literal percent sign */
                if (*p == *f) {
                    p++;
                } else {
                    goto fail;
                }
            } else {
                assert(0);
            }
        } else {
            if (*p == *f) {
                p++;
            } else {
                goto fail;
            }
        }
    }
    while (*p == ' ' || *p == '\t')
        p++;
    if (*p != '\0') {
    fail:;
        /* Free any string constants that were allocated before the failure */
        for (int k = 0; k < j; k++) {
            if (res[k].type == STR_CONST) {
                free(res[k].str_const);
                res[k].type = INT_CONST;  /* Reset to avoid double-free */
                res[k].int_const = 0;
            }
        }
        int pos = p - line;
        if (p && pos > *err_pos)
            *err_pos = pos;
        return 0;
    }
    assert(j <= 4);
    return j;
}

/* Each line of a BCBASIC program is one of 10 statement types: */
enum stmt_type {
    LET,
    PRINT,
    PRINTLN,
    BINOP,
    SLOAD,
    SSTORE,
    CLEAR,
    LENGTH,
    IFGOTO,
    GOTO
};

/* BCBASIC supports 6 arithmetic operators on integers: */
enum binop_type {
    PLUS,
    MINUS,
    TIMES,
    DIVIDE,
    MOD,
    POW
};

/* BCBASIC supports all 6 standard ways of comparing two integers (or
   strings): */
enum compare_type {
    LT,
    GT,
    LE,
    GE,
    EQ,
    NE
};

/* The stmt struct contains all the information about a single line of
   code (statement): it is both the translation-time and the runtime
   representation. Every statement is one of 10 basic types (type),
   has a line number (line_num), and is part of a linked list
   (next). The remaining fields are relevant or not based on the
   type. b_type and c_type represent a more specific operation type
   for arithmetic and comparison operations. If the statement is
   assigning to a variable, this variable is lhs (from "left-hand
   side" of the assignment). For statements that use bracket indexing
   on strings, str_var is the string variable. For statements that
   take one or two simple expressions (recall these are variables or
   constants), they are arg1 and arg2. Goto statements have a target
   different from the next instruction: targ_line is the target's
   line number and targ_stmt is a pointer to the statement. */
struct stmt {
    uint64_t line_num;
    struct stmt *next;
    enum stmt_type type;
    union {
        enum binop_type b_type;
        enum compare_type c_type;
    };
    struct var *lhs;
    struct var *str_var;
    struct simple arg1;
    struct simple arg2;
    uint64_t targ_line;
    struct stmt *targ_stmt;
};

/* Insert a new statement into the sorted list of statements. Recall
   that the way insertion into a singly-linked list works, we need to
   keep track of a previous next pointer as well as a current node,
   because we need to change the previous next pointer when we insert
   a new node, and there are no backwards pointers in the list. */
void insert_stmt(struct interp *ip, struct stmt *new_sp) {
    struct stmt **prev;
    struct stmt *sp;
    if (ip->last_prev_stmt
        && (*ip->last_prev_stmt)->line_num < new_sp->line_num) {
        /* If the new statement would go after last_prev_stmt, start
           from there */
        prev = ip->last_prev_stmt;
        sp = *prev;
    } else {
        /* Otherwise, start from the beginning. We treat the global
           variable first_stmt as a fake first next pointer. */
        prev = &ip->first_stmt;
        sp = ip->first_stmt;
    }
    for (; sp; prev = &sp->next, sp = sp->next) {
        if (sp->line_num > new_sp->line_num) {
            /* sp is now pointing at the first statement with a higher
               line number, so we want to insert in front of sp. */
            *prev = new_sp;
            new_sp->next = sp;
            ip->last_prev_stmt = prev;
            return;
        } else if (sp->line_num < new_sp->line_num) {
            /* Still too low, keep going */
        } else {
            fprintf(stderr, "Multiple statements with line number %lu\n",
                    (unsigned long)sp->line_num);
            exit(1);
        }
    }
    /* No statements with higher numbers, so insert at the end */
    *prev = new_sp;
    new_sp->next = 0;
    ip->last_prev_stmt = prev;
}

/* Search for a statement with the given line number, and return it or
   NULL if there is no statement with that line number. */
struct stmt *lookup_stmt(struct interp *interp_p, uint64_t line) {
    struct stmt *sp;
    for (sp = interp_p->first_stmt; sp; sp = sp->next) {
        if (sp->line_num == line) {
            return sp;
        } else if (sp->line_num > line) {
            return 0;
        }
    }
    return 0;
}

/* Free the memory used by all of the statements in a program. Though
   statements are a complex-looking structure, most of their contents
   are inlined in the structure, or separately owned for deallocation
   purposes. For instance we don't follow the pointers to variables or
   target statements when freeing. The only separate allocation
   owned by the statement that needs to be freed is string constants
   in various statements. */
void free_stmts(struct interp *interp_p) {
    struct stmt *next_stmt, *sp;
    for (sp = interp_p->first_stmt; sp; sp = next_stmt) {
        enum stmt_type ty = sp->type;
        if (ty == LET || ty == PRINT || ty == PRINTLN || ty == BINOP ||
            ty == SLOAD || ty == SSTORE || ty == IFGOTO) {
            if (sp->arg1.type == STR_CONST) {
                free(sp->arg1.str_const);
            }
        }
        if (ty == BINOP || ty == SSTORE || ty == IFGOTO) {
            if (sp->arg2.type == STR_CONST) {
                free(sp->arg2.str_const);
            }
        }
        next_stmt = sp->next;
        free(sp);
    }
}

/* This is 10**19-1, where 10**19 is the largest power of ten that
   fits in a uint64_t. */
#define MAX_LINE_NUM 9999999999999999999UL

/* Parse one line of the input file into a statement, and return it;
   or return NULL for a comment line. Syntax errors are fatal. */
struct stmt *parse_line(struct interp *interp_p, const char *p,
                        uint64_t *next_line_num_ptr) {
    uint64_t line_num;
    struct stmt *sp;
    struct simple res[4];
    while (*p == ' ' || *p == '\t')
        p++;
    if (*p == '#' ||
        (p[0] == 'r' && p[1] == 'e' && p[2] == 'm' && !isalpha_c(p[3]))) {
        /* A line starting with # or rem is a comment */
        return 0;
    } else if (!*p) {
        /* A line that is blank or consists only of spaces and tabs is
           also ignored like a comment. */
        return 0;
    }
    if (isdigit_c(*p)) {
        /* Try to parse an explicit line number */
        unsigned long parsed;
        char *num_end;
        parsed = strtoul(p, &num_end, 10);
        if (p == num_end) {
            return 0;
        }
        assert(parsed >= 0);
        line_num = (uint64_t)parsed;
        p = num_end;
        while (*p == ' ' || *p == '\t')
            p++;
    } else {
        line_num = *next_line_num_ptr;
    }
    if (line_num > MAX_LINE_NUM) {
        fprintf(stderr, "Line number %lu too large\n", line_num);
        exit(1);
    }
    if (*p == '#' || !*p ||
        (p[0] == 'r' && p[1] == 'e' && p[2] == 'm' && !isalpha_c(p[3]))) {
        /* A numbered blank or comment line doesn't create a
           statement, but it still affects the next line number. */
        *next_line_num_ptr = line_num + 1;
        return 0;
    }
    sp = xmalloc(sizeof(struct stmt));
    sp->line_num = line_num;
    /* err_pos ("error position") represents the location of a syntax
       error in the line, by recording the longest distance into the
       line we got before matching one of the statement patterns
       failed. */
    int err_pos = 0;
    /* To parse a statement, we attempt to match it against patterns
       for all the possible statement types with calls to
       scan_line. If one succeeds we use the scanned results to fill
       in the fields of the statement. The only relevant side-effect
       of a failed call to scan_line is possibly updating err_pos. To
       reduce code duplication, similar patterns are distinguished with
       digits in them. */
    if (scan_line(interp_p, p, "%v_=_%E", res, &err_pos)) {
        sp->type = LET;
        sp->lhs = res[0].var_ref;
        sp->arg1 = res[1];
    } else if (scan_line(interp_p, p, "print0 %E", res, &err_pos) ||
               scan_line(interp_p, p, "println1 %E", res, &err_pos)) {
        if (res[0].int_const == 0) {
            sp->type = PRINT;
        } else if (res[0].int_const == 1) {
            sp->type = PRINTLN;
        } else {
            assert(0);
        }
        sp->arg1 = res[1];
    } else if (scan_line(interp_p, p, "%v_=_%E_+0_%E", res, &err_pos) ||
               scan_line(interp_p, p, "%v_=_%e_-1_%e", res, &err_pos) ||
               scan_line(interp_p, p, "%v_=_%E_*2_%E", res, &err_pos) ||
               scan_line(interp_p, p, "%v_=_%e_/3_%e", res, &err_pos) ||
               scan_line(interp_p, p, "%v_=_%E_%%4_%E", res, &err_pos) ||
               scan_line(interp_p, p, "%v_=_%e_**5_%e", res, &err_pos)) {
        enum binop_type types[6] = {PLUS, MINUS, TIMES, DIVIDE, MOD, POW};
        sp->type = BINOP;
        sp->lhs = res[0].var_ref;
        sp->arg1 = res[1];
        sp->b_type = types[res[2].int_const];
        sp->arg2 = res[3];
    } else if (scan_line(interp_p, p, "%v_=_%v_[_%e_]", res, &err_pos)) {
        sp->type = SLOAD;
        sp->lhs = res[0].var_ref;
        sp->str_var = res[1].var_ref;
        sp->arg1 = res[2];
    } else if (scan_line(interp_p, p, "%v_[_%e_]_=_%e", res, &err_pos)) {
        sp->type = SSTORE;
        sp->str_var = res[0].var_ref;
        sp->arg1 = res[1];
        sp->arg2 = res[2];
    } else if (scan_line(interp_p, p, "clear %v", res, &err_pos)) {
        sp->type = CLEAR;
        sp->str_var = res[0].var_ref;
    } else if (scan_line(interp_p, p, "%v_=_length %v", res, &err_pos)) {
        sp->type = LENGTH;
        sp->lhs = res[0].var_ref;
        sp->str_var = res[1].var_ref;
    } else if (scan_line(interp_p, p, "goto %d", res, &err_pos)) {
        sp->type = GOTO;
        sp->targ_line = res[0].int_const;
    } else if (scan_line(interp_p,p,"if %E_<0_%E then goto %d",res,&err_pos) ||
               scan_line(interp_p,p,"if %E_<=1_%E then goto %d",res,&err_pos)||
               scan_line(interp_p,p,"if %E_>2_%E then goto %d",res,&err_pos) ||
               scan_line(interp_p,p,"if %E_>=3_%E then goto %d",res,&err_pos)||
               scan_line(interp_p,p,"if %E_==4_%E then goto %d",res,&err_pos)||
               scan_line(interp_p,p,"if %E_<>5_%E then goto %d",res,&err_pos)) {
        enum compare_type types[6] = {LT, LE, GT, GE, EQ, NE};
        sp->type = IFGOTO;
        sp->arg1 = res[0];
        sp->c_type = types[res[1].int_const];
        sp->arg2 = res[2];
        sp->targ_line = res[3].int_const;
    } else {
        /* Print the err_pos with a caret, then die. */
        int i;
        fprintf(stderr, "Syntax error in line %lu:\n", line_num);
        fprintf(stderr, "%s\n", p);
        for (i = 0; i < err_pos; i++)
            fprintf(stderr, " ");
        fprintf(stderr, "^\n");
        exit(1);
    }
    insert_stmt(interp_p, sp);
    *next_line_num_ptr = line_num + 1;
    return sp;
}

/* Read all of the contents of the file named FNAME into a newly
   allocated character buffer, and put a pointer to the buffer at the
   location pointed to by CONTENTS_P. Returns the number of characters
   in the file. A newline is added to the end of the file if the file
   does not already end in a newline, and there is also a null
   character after the file contents.
*/
size_t slurp_file(const char *fname, char **contents_p) {
    long res;
    struct stat stat_buf;
    size_t size;
    FILE *fh;
    char *buf;
    res = stat(fname, &stat_buf);
    if (res != 0) {
        fprintf(stderr, "Failed to access file %s: %s\n", fname,
                strerror(errno));
        exit(1);
    }
    size = stat_buf.st_size;
    buf = malloc(size + 2);
    if (!buf) {
        fprintf(stderr, "Failed to allocate memory for %s\n", fname);
        exit(1);
    }
    fh = fopen(fname, "r");
    if (!fh) {
        fprintf(stderr, "Failed to open %s for reading: %s\n", fname,
                strerror(errno));
        exit(1);
    }
    res = fread(buf, 1, size, fh);
    if (res != size) {
        fprintf(stderr, "Read only %ld bytes from %s\n", res, fname);
        exit(1);
    }
    res = fclose(fh);
    if (res) {
        fprintf(stderr, "Failure while closing %s: %s\n",
                fname, strerror(errno));
        exit(1);
    }
    if (buf[size - 1] != '\n') {
        buf[size++] = '\n';
    }
    buf[size] = '\0';
    *contents_p = buf;
    return size;
}

/* To read an entire program out of a file, we load the full contents
   of the file into a large buffer, and then parse each line after
   changing its ending newline into a null terminator. */
void parse_program(struct interp *interp_p, char *fname) {
    char *buf;
    char *line, *p;
    slurp_file(fname, &buf);
    line = buf;

    /* If lines don't have an explicit line number, we assign line
       numbers sequentially: this variable represents the next one in
       sequence. */
    uint64_t next_line_num = 1;

    for (p = buf; *p; p++) {
        if (*p == '\n') {
            *p = 0;
            parse_line(interp_p, line, &next_line_num);
            line = p + 1;
        }
    }
    free(buf);
}

/* Section: listing */

/* List back a simple expression, according to its type */
void list_simple(struct simple *ep) {
    if (ep->type == STR_CONST) {
        putc('"', stderr);
        print_to_utf8(stderr, ep->str_const);
        putc('"', stderr);
    } else if (ep->type == INT_CONST) {
        fprintf(stderr, "%ld", (long)ep->int_const);
    } else if (ep->type == VAR) {
        fprintf(stderr, "%s", ep->var_ref->name);
    } else {
        assert(0);
    }
}

/* List back a single statement into source form, according to its
   type. */
void list_stmt(struct stmt *sp) {
    const char *binop_names[] = {"+", "-", "*", "/", "%", "**"};
    const char *compare_names[] = {"<", ">", "<=", ">=", "==", "<>"};
    switch (sp->type) {
    case LET:
        fprintf(stderr, "%s = ", sp->lhs->name);
        list_simple(&sp->arg1);
        break;
    case PRINT:
    case PRINTLN:
        fprintf(stderr, "print%s ", (sp->type == PRINTLN) ? "ln" : "");
        list_simple(&sp->arg1);
        break;
    case BINOP:
        fprintf(stderr, "%s = ", sp->lhs->name);
        list_simple(&sp->arg1);
        fprintf(stderr, " %s ", binop_names[sp->b_type]);
        list_simple(&sp->arg2);
        break;
    case SLOAD:
        fprintf(stderr, "%s = %s[", sp->lhs->name, sp->str_var->name);
        list_simple(&sp->arg1);
        fprintf(stderr, "]");
        break;
    case SSTORE:
        fprintf(stderr, "%s[", sp->str_var->name);
        list_simple(&sp->arg1);
        fprintf(stderr, "] = ");
        list_simple(&sp->arg2);
        break;
    case CLEAR:
        fprintf(stderr, "clear %s", sp->str_var->name);
        break;
    case LENGTH:
        fprintf(stderr, "%s = length %s", sp->lhs->name, sp->str_var->name);
        break;
    case GOTO:
        fprintf(stderr, "goto %lu", sp->targ_line);
        break;
    case IFGOTO:
        fprintf(stderr, "if ");
        list_simple(&sp->arg1);
        fprintf(stderr, " %s ", compare_names[sp->c_type]);
        list_simple(&sp->arg2);
        fprintf(stderr, " then goto %lu", sp->targ_line);
        break;
    default:
        fprintf(stderr, "Unsupported stmt type %d in list\n", sp->type);
        exit(1);
    }
}


/* List back the entire program, with line numbers. This was a
   traditional feature of interactive BASIC interpreters, and it can
   also be useful for debugging problems with parsing. */
void list_program(struct interp *interp_p) {
    struct stmt *sp;
    for (sp = interp_p->first_stmt; sp; sp = sp->next) {
        fprintf(stderr, "%6lu ", sp->line_num);
        list_stmt(sp);
        fprintf(stderr, "\n");
    }
}

/* After all the statements have been parsed, but before they can be
   executed, we go through and resolve each goto statement's line
   number into a pointer to its corresponding statement, so we don't
   have to do line number lookups repeatedly. */
void resolve_jumps(struct interp *interp_p) {
    struct stmt *sp;
    for (sp = interp_p->first_stmt; sp; sp = sp->next) {
        if (sp->type == GOTO || sp->type == IFGOTO) {
            struct stmt *targ_sp = lookup_stmt(interp_p, sp->targ_line);
            if (!targ_sp) {
                fprintf(stderr, "Missing target line %lu "
                        "for goto on line %lu\n", sp->targ_line, sp->line_num);
                exit(1);
            }
            sp->targ_stmt = targ_sp;
        }
    }
}

/* Section: arithmetic */

/* The BCBASIC "%" operator (previously spelled "mod") is similar to
   C's "%", but it has different conventions related to signs and
   rounding: it corresponds to the remainder after integer division
   that rounds to negative infinity, and the sign of the result
   matches the sign of the second argument. */
int64_t do_modulo(int64_t arg1, int64_t arg2) {
    if (arg2 == 0)
        fatal("Modulo by zero");
    int64_t rem = arg1 % arg2;
    if (arg1 == 0)
        return 0;
    if (rem == 0)
        return 0;
    if (arg1 < 0 && arg2 > 0)
        return rem + arg2;
    if (arg1 > 0 && arg2 < 0)
        return rem - arg2;
    return rem;
}

/* Exponentiation ("**") is implemented for integers with a classic
   square-and-multiply algorithm, and has explicit overflow
   checking. */
int64_t do_pow(int64_t arg1, int64_t arg2) {
    if (arg2 == 0)
        return 1;
    if (arg1 == 1)
        return 1;
    if (arg2 == 1)
        return arg1;
    /* This particular value matches what it would overflow to, so the
       result would be the same if we used the overflow case
       below. But this value is exact. */
    if (arg1 == -2 && arg2 == 63)
        return 0x8000000000000000;
    int64_t sign = 1;
    int64_t base = arg1;
    int64_t exp = arg2;
    if (base < 0) {
        base = -base;
        if (exp & 1)
            sign = -1;
    }
    if (exp < 0) {
        if (base > 1)
            return 0;
        else if (base == 1)
            return sign;
        else if (base == 0)
            fatal("Zero raised to negative exponent");
    }
    if ((base ==   2 && exp >= 63) || (base ==  3 && exp >  39) ||
        (base ==   4 && exp >  31) || (base ==  5 && exp >  27) ||
        (base ==   6 && exp >  24) || (base ==  7 && exp >  22) ||
        (base ==   8 && exp >= 21) || (base ==  9 && exp >  19) ||
        (base >=  10 && exp >  18) || (base >= 12 && exp >  17) ||
        (base >=  14 && exp >  16) || (base >= 16 && exp >  15) ||
        (base >=  19 && exp >  14) || (base >= 23 && exp >  13) ||
        (base >=  29 && exp >  12) || (base >  38 && exp >= 12) ||
        (base >   52 && exp >= 11) || (base >  78 && exp >= 10) ||
        (base >= 128 && exp >=  9) || (base > 234 && exp >=  8) ||
        (base >= 512 && exp >=  7) || (base > 1448 && exp >= 6) ||
        (base > 6208 && exp >=  5) || (base > 55108 && exp >= 4) ||
        (base >= 2097152 && exp >= 3) ||
        (base > 3037000499 && exp >= 2))
        return sign == 1 ? 0x7fffffffffffffff : 0x8000000000000000;
    int64_t prod = 1;
    /* Idea: prod * base**exp is invariant */
    while (exp > 1) {
        if (exp & 1) {
            prod = prod * base;
            exp--;
        } else {
            base = base * base;
            exp = exp / 2;
        }
    }
    assert(exp == 1);
    return sign * prod * base;
}

/* Most of BCBASIC's arithmetic operators are the same as C's
   operators on int64s. */
int64_t do_binop(enum binop_type b_type, int64_t arg1, int64_t arg2) {
    uint64_t uarg1 = arg1;
    uint64_t uarg2 = arg2;
    switch (b_type) {
    /* +, -, and * have the standard 2's complement overflow
       behavior. There is no difference in the results of the signed
       versus unsigned versions of the operations, but doing the
       operations as unsigned avoids undefined behavior in the C
       standard. */
    case PLUS: return uarg1 + uarg2;
    case MINUS: return uarg1 - uarg2;
    case TIMES: return uarg1 * uarg2;
    case DIVIDE: {
        if (arg2 == 0)
            fatal("Divide by zero");
        if (arg1 == 0x8000000000000000 && arg2 == -1)
            fatal("Signed division overflow");
        return arg1 / arg2;
    }
    case MOD: return do_modulo(arg1, arg2);
    case POW: return do_pow(arg1, arg2);
    }
    assert(0);
}

/* BCBASIC's comparison operators have the same behavior as the
   corresponding C operators on int64s. */
int do_compare(enum compare_type c_type, int64_t arg1, int64_t arg2) {
    switch (c_type) {
    case LT: return arg1 < arg2;
    case LE: return arg1 <= arg2;
    case GT: return arg1 > arg2;
    case GE: return arg1 >= arg2;
    case EQ: return arg1 == arg2;
    case NE: return arg1 != arg2;
    }
    assert(0);
}

/* Section: strings */

void string_init_empty(struct var *svar) {
    svar->type = STRING;
    svar->str_val = xmalloc(sizeof(wchar_t));
    svar->str_val[0] = 0;
    svar->length = 0;
}

/* Initialize a string variable with a given initial string value.
   The string is copied, so the caller retains ownership of the
   original string. */
void string_init_copy(struct var *svar, const wchar_t *initial_val) {
    size_t len = wcslen(initial_val);
    svar->type = STRING;
    svar->str_val = xmalloc((len + 1) * sizeof(wchar_t));
    memcpy(svar->str_val, initial_val, (len + 1) * sizeof(wchar_t));
    svar->length = len;
}

/* Assign a string value to a variable, initializing it if necessary. */
void assign_string(struct var *svar, const wchar_t *val) {
    if (svar->type == UNINIT) {
        string_init_copy(svar, val);
    } else if (svar->type != STRING) {
        fprintf(stderr, "Attempt to assign string to non-string variable %s\n",
                svar->name);
        exit(1);
    } else {
        size_t len = wcslen(val);
        if (len > svar->length) {
            free(svar->str_val);
            svar->str_val = xmalloc((len + 1) * sizeof(wchar_t));
        }
        wmemcpy(svar->str_val, val, len + 1);
        svar->length = len;
    }
}

/* Concatenate two strings and return a newly allocated result. */
wchar_t *string_concat(const wchar_t *s1, const wchar_t *s2) {
    size_t len1 = wcslen(s1);
    size_t len2 = wcslen(s2);
    size_t total_len = len1 + len2;
    
    /* Check for overflow */
    if (total_len < len1 || total_len < len2) {
        fatal("String concatenation overflow");
    }
    
    wchar_t *result = xmalloc((total_len + 1) * sizeof(wchar_t));
    wmemcpy(result, s1, len1);
    wmemcpy(result + len1, s2, len2);
    result[total_len] = 0;
    return result;
}

/* Repeat a string n times and return a newly allocated result. */
wchar_t *string_repeat(const wchar_t *s, int64_t count) {
    if (count < 0) {
        fatal("String repetition count must be non-negative");
    }
    if (count == 0) {
        wchar_t *result = xmalloc(sizeof(wchar_t));
        result[0] = 0;
        return result;
    }

    size_t len = wcslen(s);

    /* Check for overflow: we need (len * count + 1) * sizeof(wchar_t)
       to fit in a size_t without wrapping. */
    if (len > 0 && (size_t)count > (SIZE_MAX / sizeof(wchar_t) - 1) / len) {
        fatal("String repetition overflow");
    }
    size_t total_len = len * (size_t)count;

    wchar_t *result = xmalloc((total_len + 1) * sizeof(wchar_t));

    for (int64_t i = 0; i < count; i++) {
        wmemcpy(result + i * len, s, len);
    }
    result[total_len] = 0;
    return result;
}

/* The operator "x % y" when x is a string is similar to "sprintf(x,
   y)", inspired by the syntax in old versions of Python. For now only
   %d and %s format specifiers are supported. */
wchar_t *string_format(const wchar_t *s1, int arg2_is_str, const wchar_t *s2,
                       int64_t int_arg) {
    size_t format_len = wcslen(s1);
    long insert_len = -1;
    long i, j = 0;
    wchar_t small_buf[100];
    wchar_t num_buf[25];
    wchar_t *buf;

    /* First pass: check inputs, compute result size */
    for (i = 0; i < format_len; i++) {
        if (s1[i] == L'%') {
            if (s1[i + 1] == L'd') {
                if (arg2_is_str)
                    fatal("String passed to %d format specifier");
                swprintf(num_buf, sizeof(num_buf)/sizeof(wchar_t),
                         L"%ld", int_arg);
                insert_len = wcslen(num_buf);
                i++;
            } else if (s1[i + 1] == L's') {
                if (!arg2_is_str)
                    fatal("Non-string passed to %s format specifier");
                insert_len = wcslen(s2);
                i++;
            } else {
                fatal("Invalid format specifier in string %");
            }
        }
    }

    if (insert_len == -1) {
        /* No format specifiers, so just return a copy of s1 */
        return wcsdup(s1);
    }

    size_t result_len = format_len - 2 + insert_len;
    if (result_len < 100) {
        /* For small outputs, use a local buffer for efficiency */
        buf = small_buf;
    } else {
        buf = malloc(result_len * sizeof(wchar_t));
    }

    /* Second pass: write output to buf */
    for (i = 0; i < format_len; i++) {
        if (s1[i] == L'%') {
            if (s1[i + 1] == L'd') {
                wchar_t *endptr = wcpcpy(&buf[j], num_buf);
                j = endptr - buf;
            } else if (s1[i + 1] == L's') {
                wchar_t *endptr = wcpcpy(&buf[j], s2);
                j = endptr - buf;
            } else {
                assert(0);
            }
            i++;
        } else {
            buf[j++] = s1[i];
        }
    }
    buf[j] = 0;

    if (buf == small_buf) {
        return wcsdup(buf);
    } else {
        return buf;
    }
}

/* Compare two strings. Returns -1 if s1 < s2, 0 if equal, 1 if s1 > s2. */
int string_compare(const wchar_t *s1, const wchar_t *s2) {
    int cmp = wcscmp(s1, s2);
    if (cmp < 0) return -1;
    if (cmp > 0) return 1;
    return 0;
}

/* Copy one string variable to another. */
void string_copy(struct var *lhs, struct var *rhs) {
    if (lhs->type == STRING) {
        free(lhs->str_val);
        lhs->str_val = 0;
    } else {
        lhs->type = STRING;
    }
    if (rhs->type != STRING) {
        fatal("String copy from uninitialized or non-string value");
    }
    if (lhs == rhs) {
        /* Copying a string to itself is a no-op */
        return;
    }
    size_t len = rhs->length;
    lhs->str_val = xmalloc((len + 1) * sizeof(wchar_t));
    wmemcpy(lhs->str_val, rhs->str_val, len + 1);
    lhs->length = len;
}

/* Load a character from a string at the given index, returning its
   Unicode code point.  Returns 0 for out-of-bounds access. */
int64_t string_load(struct var *svar, int64_t index) {
    if (svar->type != STRING) {
        fprintf(stderr, "Attempt to index non-string variable %s\n",
                svar->name);
        exit(1);
    }
    
    size_t len = svar->length;

    /* Handle negative indices (from the end) */
    if (index < 0) {
        index = len + index;
    }
    
    /* Check bounds */
    if (index < 0 || index >= len) {
        return 0;  /* Out of bounds returns 0 */
    }

    wchar_t wc = svar->str_val[index];
    return (wc == WNULL_CHR) ? 0 : wc;
}

/* Store a character (given as a Unicode code point) into a string at
   the given index. */
void string_store(struct var *svar, int64_t index, int64_t char_val) {
    if (svar->type == UNINIT) {
        /* Initialize as empty string if storing to uninitialized variable */
        string_init_empty(svar);
    } else if (svar->type != STRING) {
        fprintf(stderr, "Attempt to index-assign to non-string variable %s\n",
                svar->name);
        exit(1);
    }
    
    size_t len = svar->length;

    /* Handle negative indices */
    if (index < 0) {
        index = len + index;
    }
    
    /* By this point, negative indexes should be illegal. So we can
       make comparisons on the fast path by converting the index to
       unsigned; then negative indexes or too-large positive indexes
       will both count as too large. */
    uint64_t uindex = (uint64_t)index;
    wchar_t *first_invalid = &svar->str_val[len];
    if (&svar->str_val[uindex] >= first_invalid) {
        /* Index was negative or too large. This is either an error or
           a case that needs expansion. */

        if (index < 0) {
            fprintf(stderr, "Negative string index %ld out of bounds "
                    "for variable %s\n", index, svar->name);
            exit(1);
        }
    
        /* Check for index overflow before growing string */
        if (index >= 0x7fffffffffffffff) {
            fatal("String index overflow in store");
        }

        /* Grow string if necessary */
        if (index >= len) {
            size_t new_len = index + 1;
            /* Check if new_len would overflow size_t */
            if (new_len < (size_t)index || new_len == 0) {
                fatal("String size overflow in store");
            }
            if (new_len > len) {
                size_t new_alloc = new_len + 1;
                wchar_t *new_str = xmalloc(new_alloc * sizeof(wchar_t));
                wmemcpy(new_str, svar->str_val, len);
                /* Fill gap with null characters */
                wmemset(new_str + len, WNULL_CHR, new_len - len);
                new_str[new_len] = 0;
                free(svar->str_val);
                svar->str_val = new_str;
            } else {
                /* Fill gap with null characters */
                wmemset(svar->str_val + len, WNULL_CHR, new_len - len);
            }
            svar->length = new_len;
        }
    }
    
    /* Check Unicode value range: valid range is 0-0x10ffff */
    if (char_val < 0 || char_val > 0x100ffff) {
        fprintf(stderr, "Unicode value %ld out of range (0-1114111) "
                "for string index assignment\n",
                char_val);
        exit(1);
    }

    if (char_val == 0)
        char_val = WNULL_CHR;

    svar->str_val[index] = char_val;
}

/* Clear a string, setting it to empty. */
void string_clear(struct var *svar) {
    if (svar->type == UNINIT) {
        string_init_empty(svar);
    } else if (svar->type != STRING) {
        fprintf(stderr, "Attempt to clear non-string variable %s\n",
                svar->name);
        exit(1);
    } else {
        free(svar->str_val);
        string_init_empty(svar);
    }
}

/* Section: execution */

/* Evaluate a simple integer expression by returning either its
   constant value or the contents of its variable. */
int64_t eval_int_simple(struct simple *ep) {
    if (ep->type == INT_CONST) {
        return ep->int_const;
    } else if (ep->type == VAR) {
        if (ep->var_ref->type == UNINIT) {
            fprintf(stderr, "Use of uninitialized variable %s\n",
                    ep->var_ref->name);
            exit(1);
        }
        return ep->var_ref->int_val;
    } else {
        assert(0);
    }
}

/* Assign a new integer value to a variable. */
void assign_int(struct var *lhs, int64_t value) {
    if (lhs->type == STRING) {
        fprintf(stderr, "Can't assign integer value to string %s\n",
                lhs->name);
        exit(1);
    }
    lhs->type = INT;
    lhs->int_val = value;
}

/* Executing tracing is a debugging feature that needs to be enabled
   at compile time by defining the TRACE_EXEC macro. When enabled,
   BCBASIC will list each line of code as it is executed, and print
   notes about the contents of variables. */
#undef TRACE_EXEC
/*#define TRACE_EXEC 1*/

/* TRACE_PRINTF is like printf when execution tracing is enabled, and
   does nothing otherwise. */
/* TRACE(x) does x when execution tracing is enabled, and otherwise
   does nothing. */

#ifdef TRACE_EXEC
#define TRACE_PRINTF(...) printf(__VA_ARGS__)
#define TRACE(x) x
#else
#define TRACE_PRINTF(...) do {} while (0)
#define TRACE(x) do {} while (0)
#endif

/* Each type of statement is implemented by a function that takes a
   pointer to the statement structure, and returns a pointer to the
   next statement to execute. Non-control-flow statements just pass
   control to the next statement by returning sp->next. */
typedef struct stmt * (*opcode)(struct stmt *);

/* LET covers variable-to-variable assignment for integers and
   strings.  It has this name because early versions of BASIC used
   a keyword "LET" to introduce assignment (like "LET x = y" instead
   of just "x = y"). */
struct stmt *exec_let(struct stmt *sp) {
    if (sp->arg1.type == STR_CONST) {
        /* Assigning a string constant */
        assign_string(sp->lhs, sp->arg1.str_const);
        TRACE_PRINTF(": \"");
        TRACE(print_to_utf8(stdout, sp->arg1.str_const));
        TRACE(putchar('"'));
    } else if (sp->arg1.type == VAR && sp->arg1.var_ref->type == STRING) {
        /* Assigning a string variable */
        string_copy(sp->lhs, sp->arg1.var_ref);
        TRACE_PRINTF(": \"");
        TRACE(print_to_utf8(stdout, sp->lhs->str_val));
        TRACE(putchar('"'));
    } else {
        /* Assigning an integer */
        int64_t val = eval_int_simple(&sp->arg1);
        assign_int(sp->lhs, val);
        TRACE_PRINTF(": %ld", val);
    }
    return sp->next;
}

/* PRINT can print a constant string, a string variable, or an integer. */
struct stmt *exec_print(struct stmt *sp) {
    TRACE_PRINTF(": ");
    if (sp->arg1.type == STR_CONST) {
        print_to_utf8(stdout, sp->arg1.str_const);
    } else if (sp->arg1.type == VAR && sp->arg1.var_ref->type == STRING) {
        print_to_utf8(stdout, sp->arg1.var_ref->str_val);
    } else {
        printf("%ld", eval_int_simple(&sp->arg1));
    }
    return sp->next;
}

/* PRINTLN is the same as PRINT, except that it also prints a trailing
   newline. */
struct stmt *exec_println(struct stmt *sp) {
    exec_print(sp);
    printf("\n");
    return sp->next;
}

/* Execute a binary arithmetic operator, supporting both integer and string operations. */
struct stmt *exec_binop(struct stmt *sp) {
    /* Check if this is a string operation */
    int arg1_is_str = (sp->arg1.type == STR_CONST) ||
                      (sp->arg1.type == VAR && sp->arg1.var_ref->type == STRING);
    int arg2_is_str = (sp->arg2.type == STR_CONST) ||
                      (sp->arg2.type == VAR && sp->arg2.var_ref->type == STRING);
    
    if (arg1_is_str || arg2_is_str) {
        /* String operation */
        const wchar_t *s1, *s2;
        wchar_t *result_str;
        
        if (sp->b_type == PLUS && arg1_is_str && arg2_is_str) {
            /* String concatenation: "hello" + "world" */
            s1 = (sp->arg1.type == STR_CONST) ? sp->arg1.str_const : sp->arg1.var_ref->str_val;
            s2 = (sp->arg2.type == STR_CONST) ? sp->arg2.str_const : sp->arg2.var_ref->str_val;
            result_str = string_concat(s1, s2);
            assign_string(sp->lhs, result_str);
            free(result_str);
            TRACE_PRINTF(": \"");
            TRACE(print_to_utf8(stdout, sp->lhs->str_val));
            TRACE(putchar('"'));
            return sp->next;
        } else if (sp->b_type == TIMES) {
            /* String repetition: "abc" * 3 or 3 * "abc" */
            if (arg1_is_str && !arg2_is_str) {
                /* "abc" * 3 */
                s1 = (sp->arg1.type == STR_CONST) ? sp->arg1.str_const : sp->arg1.var_ref->str_val;
                int64_t count = eval_int_simple(&sp->arg2);
                result_str = string_repeat(s1, count);
                assign_string(sp->lhs, result_str);
                free(result_str);
                TRACE_PRINTF(": \"");
                TRACE(print_to_utf8(stdout, sp->lhs->str_val));
                TRACE(putchar('"'));
                return sp->next;
            } else if (!arg1_is_str && arg2_is_str) {
                /* 3 * "abc" */
                int64_t count = eval_int_simple(&sp->arg1);
                s2 = (sp->arg2.type == STR_CONST) ? sp->arg2.str_const : sp->arg2.var_ref->str_val;
                result_str = string_repeat(s2, count);
                assign_string(sp->lhs, result_str);
                free(result_str);
                TRACE_PRINTF(": \"");
                TRACE(print_to_utf8(stdout, sp->lhs->str_val));
                TRACE(putchar('"'));
                return sp->next;
            } else {
                fatal("Invalid string operation: cannot multiply two strings");
            }
        } else if (sp->b_type == MOD) {
            int64_t int_arg = 0;
            s1 = (sp->arg1.type == STR_CONST) ? sp->arg1.str_const : sp->arg1.var_ref->str_val;
            s2 = 0;
            if (!arg1_is_str) {
                fatal("Left argument to string % must be a string");
            }
            if (arg2_is_str) {
                s2 = (sp->arg2.type == STR_CONST) ? sp->arg2.str_const : sp->arg2.var_ref->str_val;
            } else {
                int_arg = eval_int_simple(&sp->arg2);
            }
            result_str = string_format(s1, arg2_is_str, s2, int_arg);
            assign_string(sp->lhs, result_str);
            free(result_str);
            TRACE_PRINTF(": \"");
            TRACE(print_to_utf8(stdout, sp->lhs->str_val));
            TRACE(putchar('"'));
            return sp->next;
        } else if (sp->b_type == DIVIDE || sp->b_type == POW) {
            fatal("Invalid string operation: only +, *, and % are supported for strings");
        }
    }
    /* Integer operation */
    int64_t arg1 = eval_int_simple(&sp->arg1);
    int64_t arg2 = eval_int_simple(&sp->arg2);
    int64_t result = do_binop(sp->b_type, arg1, arg2);
    assign_int(sp->lhs, result);
    TRACE_PRINTF(": %ld", result);
    return sp->next;
}

/* Load a character from a string by index and store into the LHS variable */
struct stmt *exec_sload(struct stmt *sp) {
    int64_t index = eval_int_simple(&sp->arg1);
    int64_t result = string_load(sp->str_var, index);
    assign_int(sp->lhs, result);
    TRACE_PRINTF("[%ld] = %ld", index, result);
    return sp->next;
}

/* Store a character into a string by index */
struct stmt *exec_sstore(struct stmt *sp) {
    int64_t index = eval_int_simple(&sp->arg1);
    int64_t value = eval_int_simple(&sp->arg2);
    string_store(sp->str_var, index, value);
    TRACE_PRINTF(": [%ld] <- %ld", index, value);
    return sp->next;
}

/* Clear a string, setting it to empty */
struct stmt *exec_clear(struct stmt *sp) {
    string_clear(sp->str_var);
    return sp->next;
}

/* Assign the length of a string to another variable. */
struct stmt *exec_length(struct stmt *sp) {
    if (sp->str_var->type != STRING) {
        fprintf(stderr, "Request for length of non-string variable %s\n",
                sp->str_var->name);
        exit(1);
    }
    int64_t len = sp->str_var->length;
    assign_int(sp->lhs, len);
    TRACE_PRINTF(": %ld", len);
    return sp->next;
}

/* A GOTO statement just returns its target statement as the next
   statement to execute. */
struct stmt *exec_goto(struct stmt *sp) {
    return sp->targ_stmt;
}

/* IFGOTO is a branching statement that goes to either its target or
   the next statement based on an integer or string comparison. */
struct stmt *exec_ifgoto(struct stmt *sp) {
    /* Check if this is a string comparison */
    int arg1_is_str = (sp->arg1.type == STR_CONST) ||
                      (sp->arg1.type == VAR && sp->arg1.var_ref->type == STRING);
    int arg2_is_str = (sp->arg2.type == STR_CONST) ||
                      (sp->arg2.type == VAR && sp->arg2.var_ref->type == STRING);
    
    int cond;
    if (arg1_is_str && arg2_is_str) {
        /* String comparison */
        const wchar_t *s1 = (sp->arg1.type == STR_CONST) ? sp->arg1.str_const : sp->arg1.var_ref->str_val;
        const wchar_t *s2 = (sp->arg2.type == STR_CONST) ? sp->arg2.str_const : sp->arg2.var_ref->str_val;
        int cmp = string_compare(s1, s2);
        TRACE_PRINTF(": \"");
        TRACE(print_to_utf8(stdout, s1));
        TRACE_PRINTF("\" vs. \"");
        TRACE(print_to_utf8(stdout, s2));
        TRACE(putchar('"'));
        
        switch (sp->c_type) {
        case LT: cond = (cmp < 0); break;
        case LE: cond = (cmp <= 0); break;
        case GT: cond = (cmp > 0); break;
        case GE: cond = (cmp >= 0); break;
        case EQ: cond = (cmp == 0); break;
        case NE: cond = (cmp != 0); break;
        default: assert(0);
        }
    } else if (!arg1_is_str && !arg2_is_str) {
        /* Integer comparison */
        int64_t arg1 = eval_int_simple(&sp->arg1);
        int64_t arg2 = eval_int_simple(&sp->arg2);
        TRACE_PRINTF(": %ld vs. %ld", arg1, arg2);
        cond = do_compare(sp->c_type, arg1, arg2);
    } else {
        fatal("Cannot compare string and non-string values");
    }
    
    if (cond) {
        return sp->targ_stmt;
    } else {
        return sp->next;
    }
}

/* This function is used to fill in unused locations in the opcode
   table, but should never be called. */
struct stmt *exec_missing(struct stmt *sp) {
    fatal("Unimplemented opcode");
}

/* The table of statement opcodes is sized as a power of two, so that
   code can do bounds checking with a bitmask. */
opcode opcodes[16] = {
    exec_let,        /* LET */
    exec_print,      /* PRINT */
    exec_println,    /* PRINTLN */
    exec_binop,      /* BINOP */
    exec_sload,      /* SLOAD */
    exec_sstore,     /* SSTORE */
    exec_clear,      /* CLEAR */
    exec_length,     /* LENGTH */
    exec_ifgoto,     /* IFGOTO */
    exec_goto,       /* GOTO */
    exec_missing,    /* unused */
    exec_missing,    /* unused */
    exec_missing,    /* unused */
    exec_missing,    /* unused */
    exec_missing,    /* unused */
    exec_missing};   /* unused */


/* The main execution loop of BCBASIC calls the opcode for statements
   one at a time, then going to the next statement as appropriate. You
   can think of the variable "sp" in this code as being like the
   program counter. */
void exec_program(struct interp *interp_p) {
    struct stmt *sp = interp_p->first_stmt;
    while (sp) {
        TRACE_PRINTF("%6lu ", sp->line_num);
        TRACE(list_stmt(sp));
        opcode fptr = opcodes[sp->type & 15];
        sp = (*fptr)(sp);
        TRACE_PRINTF("\n");
    }
}

void free_interp(struct interp *interp_p) {
    free_stmts(interp_p);
    free_vars(interp_p);
    free(interp_p);
}

/* Normally this function is never called. The only way it could get
   executed is via some sort of control-flow hijacking attack. */
void shellcode_target(void) {
    printf("\nIf this code is executed, it means that some sort of "
           "attack has happened!\n");
    exit(1);
}

/* BCBASIC requires exactly one command-line argument: the name of a
   BCBASIC source code file which it will parse, list, and then
   execute. */
int main(int argc, char **argv) {
    char *locale_name = setlocale(LC_ALL, "en_US.UTF-8");
    if (!locale_name) {
        /* We need to set a UTF-8 locale to be able to use C library
           functions for UTF-8 conversion. The program isn't really
           internationalized in any other sense. */
        fprintf(stderr, "Failed to set locale to en_US.UTF-8\n");
        exit(1);
    }
    if (argc != 2) {
        fatal("Usage: bcbasic <filename>\n");
        exit(1);
    }
    char *fname = argv[1];
    struct interp *interp_p = new_interp();
    parse_program(interp_p, fname);
    list_program(interp_p);
    resolve_jumps(interp_p);
    exec_program(interp_p);
    free_interp(interp_p);
    return 0;
}
