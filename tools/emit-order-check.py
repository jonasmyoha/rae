#!/usr/bin/env python3
"""Compare two emitted C files function by function (docs/split-c-compile-experiment.md, "What one
function's emit depends on").

usage: emit-order-check.py <normal.c> <other.c>

The other file is the same program emitted with RAE_EMIT_ORDER_CHECK=twice or =reverse. Each file
is cut into its items at file scope (tools/split-generated-c.py's scanner): function definitions
are compared by name, whatever their order, and the rest (types, prototypes, values) by how many
times each occurs: a body writes the prototypes it needs just before itself, so their order follows
the order of the bodies. A
`#line` at file scope is left out, since its number follows the order. Prints each difference and
exits 1 when there is one.
"""
import collections
import importlib.util
import os
import re
import sys

here = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location('split', os.path.join(here, 'split-generated-c.py'))
split = importlib.util.module_from_spec(spec)
sys.argv_saved = sys.argv
source = open(spec.origin).read().replace('\nmain()\n', '\n')
exec(compile(source, spec.origin, 'exec'), split.__dict__)


def items(path):
    text = open(path, encoding='utf-8', errors='surrogateescape').read()
    functions, rest = {}, []
    for kind, start, end in split.scan_items(text):
        piece = text[start:end]
        if kind == 'pp' and piece.lstrip().startswith('#line'):
            continue
        if kind == 'func':
            head = piece[:piece.index('{')]
            name = split.function_name(head) or head
            functions.setdefault(name, []).append(piece)
        else:
            rest.append(piece.strip())
    return functions, rest


def main():
    first, second = sys.argv[1], sys.argv[2]
    a_functions, a_rest = items(first)
    b_functions, b_rest = items(second)
    differences = 0
    for name in sorted(set(a_functions) | set(b_functions)):
        if a_functions.get(name) != b_functions.get(name):
            differences += 1
            if name not in b_functions:
                print('only in %s: %s' % (first, name))
            elif name not in a_functions:
                print('only in %s: %s' % (second, name))
            else:
                print('differs: %s' % name)
    # (the items at file scope as a multiset: their order follows the order the bodies are written
    # in, since a body writes the prototypes it needs just before itself, and C asks only that a
    # declaration comes before its use, which holds for those in either order)
    counts = collections.Counter(a_rest)
    counts.subtract(collections.Counter(b_rest))
    for piece, count in sorted(counts.items()):
        if count == 0:
            continue
        differences += 1
        where = first if count > 0 else second
        print('%d more in %s, at file scope: %s' % (abs(count), where, piece.split('\n')[0][:150]))
    if not differences and a_rest != b_rest:
        print('(the items at file scope come in another order)')
    print('%d functions; %d differences' % (len(a_functions), differences))
    sys.exit(1 if differences else 0)


main()
