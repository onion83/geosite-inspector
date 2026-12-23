"""Generate protobuf fixtures without generated bindings or network access."""
import pathlib
import sys

def varint(n):
    out = bytearray()
    while n > 127:
        out.append((n & 127) | 128)
        n >>= 7
    return bytes(out + bytes([n]))

def blob(field, value):
    return varint(field * 8 + 2) + varint(len(value)) + value

def rule(kind, text, attrs=()):
    return b'\x08' + varint(kind) + blob(2, text.encode()) + b''.join(blob(3, blob(1, a.encode()) + b'\x10\x01') for a in attrs)

def group(tag, rules):
    return blob(1, blob(1, tag.encode()) + b''.join(blob(2, r) for r in rules))

root = pathlib.Path(sys.argv[1])
root.mkdir(parents=True, exist_ok=True)
data = group('google', [rule(2, 'example.com'), rule(3, 'exact.test'), rule(0, 'apple'), rule(1, '^facebook[0-9]+\\.com$')]) + group('steam', [rule(2, 'example.com', ['cn']), rule(3, 'elsewhere.test', ['us'])])
(root / 'test.dat').write_bytes(data)
(root / 'new.dat').write_bytes(group('new', [rule(3, 'new.test')]))
for name, value in {
    'truncated': data[:-1], 'empty': b'', 'unknown-type': group('bad', [rule(99, 'x')]),
    'bad-regex': group('bad', [rule(1, '[')]), 'duplicate': data + data,
    'overlong-varint': b'\xff' * 11, 'nul': group('bad', [rule(0, 'a\x00b')]),
    'invalid-domain': group('bad', [rule(2, 'https://example.com')]),
    'bad-wire': b'\x0f',
}.items():
    (root / (name + '.dat')).write_bytes(value)
# Unknown protobuf fields are forward-compatible.
(root / 'unknown-field.dat').write_bytes(data + blob(99, b'extension'))

(root / 'tag-punctuation.dat').write_bytes(group('GEOLOCATION-!CN', [rule(2, 'example.com')]))

(root / '数据库.dat').write_bytes(data)

(root / 'cli.dat').write_bytes(group('gfw', [
    rule(2, 'google.com', ['cn']), rule(3, 'accounts.google.com'),
    rule(1, '^google[0-9]+\\.com$'), rule(0, 'facebook'),
]) + group('other', [rule(2, 'google.cn')]))
(root / 'regex-limit.dat').write_bytes(group('gfw', [rule(0, 'a' * 128 + 'b')]))
