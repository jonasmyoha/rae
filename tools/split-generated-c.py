#!/usr/bin/env python3
"""Split one generated Rae C file into a shared header and several .c files: the experiment of
docs/split-c-compile-experiment.md, kept so its numbers can be measured again. Not part of a build.

usage: split-generated-c.py <out.c> <count|modules> <outdir> [--keep-lines] [--small=<bytes>]

The header holds everything at file scope that is not a function body: the includes, types,
prototypes, module values (static, so each file has its own copy; no Rae module value is ever
written) and preprocessor lines, in their order. Each function body moves to one of the parts and
loses `static`, as do its prototypes in the header; a body inside a preprocessor conditional or an
`inline` one stays in the header, static. `count` cuts the bodies into that many runs of about the
same size, in file order; `modules` gives each Rae source file (the `#line` before a function) a
part of its own (the compiler's own code, with no Rae line, in pieces of about 300 KB). A function
only its own part uses stays static, so the C compiler can drop it when nothing calls it, as it does
in one file. --small keeps bodies under that many bytes in the header, static. Without
--keep-lines every `#line` is dropped.
"""
import os
import re
import sys


def scan_items(text):
    """Top-level items: (kind, start, end) with kind 'pp', 'decl' or 'func'."""
    items = []
    i, n = 0, len(text)
    depth = 0          # () [] {} together
    item_start = None
    saw_equals = False
    saw_parens = False
    last_sig = ''
    line_start = True
    func_open = False
    while i < n:
        c = text[i]
        if line_start and c == '#':
            # a preprocessor line (with continuations)
            j = i
            while True:
                k = text.find('\n', j)
                if k < 0:
                    k = n
                    break
                if k > 0 and text[k - 1] == '\\':
                    j = k + 1
                    continue
                break
            if depth == 0 and item_start is None:
                items.append(('pp', i, min(k + 1, n)))
            i = k + 1
            line_start = True
            continue
        if c == '\n':
            line_start = True
            i += 1
            continue
        if c in ' \t\r':
            i += 1
            continue
        line_start = False
        if c == '/' and i + 1 < n and text[i + 1] == '/':
            k = text.find('\n', i)
            i = n if k < 0 else k
            continue
        if c == '/' and i + 1 < n and text[i + 1] == '*':
            k = text.find('*/', i + 2)
            i = n if k < 0 else k + 2
            continue
        if item_start is None:
            item_start = i
            saw_equals = False
            saw_parens = False
            func_open = False
        if c == '"' or c == "'":
            j = i + 1
            while j < n and text[j] != c:
                if text[j] == '\\':
                    j += 1
                j += 1
            i = j + 1
            last_sig = c
            continue
        if c in '([{':
            if c == '{' and depth == 0 and saw_parens and not saw_equals:
                func_open = True
            if c == '(' and depth == 0:
                saw_parens = True
            depth += 1
        elif c in ')]}':
            depth -= 1
            if c == '}' and depth == 0 and func_open:
                # (a function body ends; a trailing newline belongs to it)
                end = i + 1
                items.append(('func', item_start, end))
                item_start = None
                last_sig = '}'
                i += 1
                continue
        elif c == '=' and depth == 0:
            saw_equals = True
        elif c == ';' and depth == 0:
            items.append(('decl', item_start, i + 1))
            item_start = None
            last_sig = ';'
            i += 1
            continue
        last_sig = c
        i += 1
    return items


NAME_BEFORE_PAREN = re.compile(r'([A-Za-z_][A-Za-z_0-9]*)\s*\($')


def function_name(head):
    """The name of a function from the text before its first top-level '('."""
    depth = 0
    for k, c in enumerate(head):
        if c == '(':
            if depth == 0:
                m = NAME_BEFORE_PAREN.search(head[:k + 1])
                return m.group(1) if m else None
            depth += 1
        elif c == ')':
            depth -= 1
    return None


def drop_static(text):
    return re.sub(r'\bstatic\s+', '', text, count=1)


def make_groups(bodies, mode):
    groups = []
    if mode == 'modules':
        order = []
        by_file = {}
        for body in bodies:
            if body[0] not in by_file:
                by_file[body[0]] = []
                order.append(body[0])
            by_file[body[0]].append(body)
        groups = []
        for f in order:
            if f != '(none)':
                groups.append((f, by_file[f]))
                continue
            # (code with no Rae line, the compiler's own: in pieces of about 300 KB)
            run, size = [], 0
            for body in by_file[f]:
                run.append(body)
                size += len(body[1])
                if size > 300000:
                    groups.append((f, run))
                    run, size = [], 0
            if run:
                groups.append((f, run))
    else:
        count = int(mode)
        total = sum(len(b[1]) for b in bodies)
        share = total / count
        run, size = [], 0
        for body in bodies:
            run.append(body)
            size += len(body[1])
            if size >= share * (len(groups) + 1) and len(groups) < count - 1:
                groups.append((str(len(groups)), run))
                run = []
        groups.append((str(len(groups)), run))
    return groups


def main():
    path, mode, outdir = sys.argv[1], sys.argv[2], sys.argv[3]
    keep_lines = '--keep-lines' in sys.argv
    small = 0
    for arg in sys.argv:
        if arg.startswith('--small='):
            small = int(arg.split('=')[1])
    text = open(path, encoding='utf-8', errors='surrogateescape').read()
    items = scan_items(text)
    conditional = 0
    header_parts = []      # (kind, text, name or None)
    bodies = []            # (rae file, text, name)
    current_rae = None     # the Rae file of the last file-scope #line
    moved = set()
    once_includes = []     # headers that define non-static functions: in the first part only
    for kind, start, end in items:
        piece = text[start:end]
        if kind == 'pp':
            stripped = piece.strip()
            if stripped.startswith('#line'):
                m = re.match(r'#line\s+\d+\s+"([^"]*)"', stripped)
                if m and m.group(1).endswith('.rae'):
                    current_rae = m.group(1)
                else:
                    current_rae = None
                continue
            if re.match(r'#\s*if', stripped):
                conditional += 1
            elif re.match(r'#\s*endif', stripped):
                conditional -= 1
            if re.match(r'#include "runtime_emoji\.h"', stripped):
                once_includes.append(piece)
                continue
            header_parts.append(('pp', piece, None))
            continue
        if kind == 'func':
            head = piece[:piece.index('{')] if '{' in piece else piece
            name = function_name(head)
            inline = re.search(r'\binline\b', head) is not None
            if conditional > 0 or inline or not name or len(piece) < small:
                header_parts.append(('keep', piece, name))
                continue
            moved.add(name)
            if not keep_lines:
                piece = re.sub(r'^[ \t]*#line [^\n]*\n', '', piece, flags=re.M)
            bodies.append((current_rae or '(none)', drop_static(piece), name, head, piece))
            current_rae = None
            continue
        header_parts.append(('decl', piece, function_name(piece)))
        current_rae = None

    os.makedirs(outdir, exist_ok=True)
    groups = make_groups(bodies, mode)
    # A function only its own part uses (or none) stays static: the C compiler can then drop it
    # when nothing calls it, as it does in one file
    ident = re.compile(r'[A-Za-z_][A-Za-z_0-9]*')
    owner = {}
    for index, (_, group) in enumerate(groups):
        for body in group:
            owner[body[2]] = index
    used_in = {}
    for index, (_, group) in enumerate(groups):
        for body in group:
            for word in set(ident.findall(body[1])):
                if word in owner and owner[word] != index:
                    used_in.setdefault(word, set()).add(index)
    for kind, piece, name in header_parts:
        if kind == 'decl' and name in owner:
            continue
        for word in set(ident.findall(piece)):
            if word in owner:
                used_in.setdefault(word, set()).add(-1)
    # (a runtime header's macro may call it: rae_ext_rae_str's dispatch to rae_text_*)
    runtime = os.environ.get('RAE_RUNTIME_DIR',
                             os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'compiler', 'runtime'))
    for header in os.listdir(runtime):
        if header.endswith('.h'):
            for word in set(ident.findall(open(os.path.join(runtime, header), errors='replace').read())):
                if word in owner:
                    used_in.setdefault(word, set()).add(-2)
    # (and names it pastes together: RAE_INT_STR_DISPATCH's rae_str_<width>_value / _pointer)
    for word in owner:
        if word.startswith('rae_str_') or word.startswith('rae_text_'):
            used_in.setdefault(word, set()).add(-2)
    external = set(used_in)
    external.add('main')
    for index, (label, group) in enumerate(groups):
        groups[index] = (label, [(b[0], b[1] if b[2] in external else b[4], b[2], b[3]) for b in group])
    declared = set()
    with open(os.path.join(outdir, 'split.h'), 'w', encoding='utf-8', errors='surrogateescape') as h:
        h.write('#ifndef RAE_SPLIT_H\n#define RAE_SPLIT_H\n')
        for kind, piece, name in header_parts:
            if kind == 'decl' and name in moved and name in external:
                piece = drop_static(piece)
                declared.add(name)
            h.write(piece)
            h.write('\n')
        for body in bodies:
            name, head = body[2], body[3]
            if name not in declared:
                h.write((drop_static(head) if name in external else head).rstrip() + ';\n')
                declared.add(name)
        h.write('#endif\n')

    names = []
    for index, (label, group) in enumerate(groups):
        name = 'part%03d.c' % index
        names.append((name, label, sum(len(b[1]) for b in group)))
        with open(os.path.join(outdir, name), 'w', encoding='utf-8', errors='surrogateescape') as out:
            out.write('#include "split.h"\n')
            if index == 0:
                for piece in once_includes:
                    out.write(piece)
            for body in group:
                out.write(body[1])
                out.write('\n')
    with open(os.path.join(outdir, 'parts.txt'), 'w') as listing:
        for name, label, size in names:
            listing.write('%s\t%d\t%s\n' % (name, size, label))
    print('%d external functions; ' % len(external), end='')
    print('%d bodies moved into %d parts; header %d items' % (len(bodies), len(groups), len(header_parts)))


main()
