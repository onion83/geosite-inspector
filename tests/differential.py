"""Compare the C library against a Go-regexp reference on reproducible queries."""
import ctypes as c
import json
import pathlib
import random
import subprocess
import sys

root = pathlib.Path(__file__).resolve().parents[1]
path = pathlib.Path(sys.argv[1]).resolve()

def varint(data, p):
    value = shift = 0
    while True:
        b = data[p]
        p += 1
        value |= (b & 127) << shift
        shift += 7
        if b < 128:
            return value, p

def fields(data):
    p = 0
    while p < len(data):
        key, p = varint(data, p)
        wire = key & 7
        if wire == 0:
            value, p = varint(data, p)
        elif wire == 2:
            length, p = varint(data, p)
            value = data[p:p+length]
            p += length
        elif wire in (1, 5):
            p += {1: 8, 5: 4}[wire]
            continue
        else:
            raise ValueError('wire type')
        yield key >> 3, value

candidates = []
attribute_queries = []
for key, group in fields(path.read_bytes()):
    if key != 1:
        continue
    group_fields = list(fields(group))
    tag = next(v.decode().lower() for k, v in group_fields if k == 1)
    for key, rule in group_fields:
        if key != 2:
            continue
        entries = dict((k, v) for k, v in fields(rule) if k in (1, 2))
        if entries.get(1, 0) in (2, 3):
            value = entries[2].decode().lower()
            if len(value) < 220:
                candidates.append(value)
                for k, attr in fields(rule):
                    if k == 3:
                        attr_name = next(v.decode() for f, v in fields(attr) if f == 1)
                        attribute_queries.append({'Domain': value, 'Tag': tag + '@' + attr_name})
rng = random.Random(20261222)
chosen = rng.sample(candidates, min(64, len(candidates)))
queries = [{'Domain': d} for d in ['www.google.com', 'steamchina.com', 'exact.test',
           'facebook42.com', 'myapple.test', 'definitely-absent.invalid'] + chosen]
queries += [{'Domain': 'sub.' + d} for d in chosen[:16]]
queries += [{'Domain': d.upper() + '.'} for d in chosen[:8]]
queries += rng.sample(attribute_queries, min(32, len(attribute_queries)))
expected = json.loads(subprocess.check_output([str(root/'build/reference'), str(path)],
                                             input=json.dumps(queries).encode()))
library = pathlib.Path(sys.argv[2]).resolve() if len(sys.argv) > 2 else root/'build'/('libgeosite.dylib' if sys.platform == 'darwin' else 'libgeosite.so')
lib = c.CDLL(str(library))
class Error(c.Structure):
    _fields_ = [('message', c.c_char * 256)]
callback = c.CFUNCTYPE(c.c_int, c.c_char_p, c.c_uint, c.c_void_p)
lib.gs_open.argtypes = [c.c_char_p, c.POINTER(Error)]
lib.gs_open.restype = c.c_void_p
lib.gs_acquire.argtypes = [c.c_void_p]
lib.gs_acquire.restype = c.c_void_p
lib.gs_search.argtypes = [c.c_void_p, c.c_int, c.c_char_p, c.c_char_p, callback, c.c_void_p, c.POINTER(Error)]
lib.gs_release.argtypes = [c.c_void_p]
lib.gs_close.argtypes = [c.c_void_p]
e = Error()
db = lib.gs_open(str(path).encode(), c.byref(e))
assert db, e.message
snapshot = lib.gs_acquire(db)
try:
    for q, want in zip(queries, expected):
        actual = {}
        @callback
        def receive(group, mask, context):
            actual[group.decode()] = mask
            return 0
        n = lib.gs_search(snapshot, 4, q['Domain'].encode(), q.get('Tag', '').encode() or None, receive, None, c.byref(e))
        assert n >= 0, e.message
        assert actual == want, (q, actual, want)
finally:
    lib.gs_release(snapshot)
    lib.gs_close(db)
print(f'{len(queries)} differential queries passed: {path.name}')
