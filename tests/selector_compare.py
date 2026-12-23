#!/usr/bin/env python3
"""Compare compiled membership with the established group search on a real DAT."""
import ctypes as c
import pathlib
import sys

class Error(c.Structure):
    _fields_ = [('message', c.c_char * 256)]
class Rule(c.Structure):
    _fields_ = [('group', c.c_char_p), ('type', c.c_int), ('value', c.c_char_p),
                ('attributes', c.POINTER(c.c_char_p)), ('count', c.c_size_t)]
Visitor = c.CFUNCTYPE(c.c_int, c.POINTER(Rule), c.c_void_p)

def main():
    lib = c.CDLL(str(pathlib.Path(sys.argv[1]).resolve()))
    signatures = {
        'gs_open': (c.c_void_p, [c.c_char_p, c.POINTER(Error)]),
        'gs_close': (None, [c.c_void_p]),
        'gs_acquire': (c.c_void_p, [c.c_void_p]),
        'gs_release': (None, [c.c_void_p]),
        'gs_group_count': (c.c_size_t, [c.c_void_p]),
        'gs_group_name': (c.c_char_p, [c.c_void_p, c.c_size_t]),
        'gs_selector_compile': (c.c_void_p, [c.c_void_p, c.c_char_p, c.POINTER(Error)]),
        'gs_selector_match': (c.c_int, [c.c_void_p, c.c_char_p, c.POINTER(Error)]),
        'gs_selector_free': (None, [c.c_void_p]),
        'gs_visit_rules': (c.c_int, [c.c_void_p, c.c_char_p, Visitor, c.c_void_p, c.POINTER(Error)]),
        'gs_search': (c.c_int, [c.c_void_p, c.c_int, c.c_char_p, c.c_char_p, c.c_void_p, c.c_void_p, c.POINTER(Error)]),
    }
    for name, (result, args) in signatures.items():
        getattr(lib, name).restype = result
        getattr(lib, name).argtypes = args
    error = Error()
    db = lib.gs_open(str(pathlib.Path(sys.argv[2]).resolve()).encode(), c.byref(error))
    assert db, error.message
    snapshot = lib.gs_acquire(db)
    checks = 0
    try:
        groups = lib.gs_group_count(snapshot)
        for index in range(groups):
            tag = lib.gs_group_name(snapshot, index)
            examples = []
            @Visitor
            def visit(view, _):
                if view.contents.type in (2, 3):
                    examples.append(bytes(view.contents.value))
                return int(len(examples) >= 2)
            assert lib.gs_visit_rules(snapshot, tag, visit, None, c.byref(error)) >= 0, error.message
            selector = lib.gs_selector_compile(snapshot, tag, c.byref(error))
            assert selector, (tag, error.message)
            try:
                queries = [b'google.com', b'facebook42.com', b'no-such-host.example.invalid'] + examples
                for query in list(examples):
                    if len(query) + 4 <= 253:
                        queries.append(b'www.' + query)
                for query in queries:
                    expected = lib.gs_search(snapshot, 4, query, tag, None, None, c.byref(error))
                    actual = lib.gs_selector_match(selector, query, c.byref(error))
                    assert actual == expected, (tag, query, actual, expected, error.message)
                    checks += 1
            finally:
                lib.gs_selector_free(selector)
    finally:
        lib.gs_release(snapshot)
        lib.gs_close(db)
    print(f'{checks} compiled-selector comparisons across {groups} categories passed')

if __name__ == '__main__':
    main()
