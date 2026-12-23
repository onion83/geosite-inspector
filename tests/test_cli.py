import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parents[1]
exe = pathlib.Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else root / 'build/geosite-inspector'
fixtures = pathlib.Path(sys.argv[2]).resolve() if len(sys.argv) > 2 else root / 'build'
data = str(fixtures / 'test.dat')
cli_data = str(fixtures / 'cli.dat')
count = 0

def check(args, code=0, output=None, *, executable=exe, cwd=None, env=None):
    global count
    result = subprocess.run([str(executable)] + args, capture_output=True, text=True,
                            encoding='utf-8', cwd=cwd, env=env)
    assert result.returncode == code, (args, result)
    if output is not None:
        assert output in result.stdout + result.stderr, (args, result)
    count += 1
    return result

for args, code, output in [
    (['check', '--file', data], 0, 'groups=2 rules=6'),
    (['info', '--file', data], 0, 'google\nsteam\n'),
    (['check', '--help'], 0, 'Examples:'),
    (['info', '--help'], 0, 'Examples:'),
    (['validate', '--file', data], 0, 'groups=2 rules=6'),
    (['validate', data], 0, 'groups=2 rules=6'),  # retained shorthand
    (['validate', '--file', str(fixtures / '数据库.dat')], 0, 'groups=2 rules=6'),
    (['inspect', '--file', data], 0, 'google\nsteam\n'),
    (['search', 'example.com', '--file', data], 0, 'google\ttypes=domain'),
    (['search', '--file', data, 'example.com', '--tag', 'steam@cn'], 0, 'steam'),
    (['search', 'none.invalid', '--file', data], 1, 'false'),
    (['search', 'https://example.com', '--file', data], 2, 'invalid DNS name'),
    (['search', 'example.com', '--file', data, '--tag', 'absent'], 2, 'unknown category'),
    (['search', 'example.com', '--type', 'unsupported'], 2, 'unknown search mode'),
    (['search'], 2, 'requires a nonempty QUERY'),
    (['search', data, 'example.com'], 2, 'use --file PATH'),
    (['search', 'x', '--file'], 2, 'option requires a value'),
    (['search', 'x', '--file', ''], 2, 'option requires a value'),
    (['search', 'x', '--file', '--tag', 'gfw'], 2, 'option requires a value'),
    (['search', 'x', '--file', data, '--file', data], 2, 'duplicate database file'),
    (['search', 'x', '--tag', 'gfw', '--tag', 'gfw'], 2, 'duplicate --tag'),
    (['search', 'x', '--type', 'all', '--type', 'full'], 2, 'duplicate --type'),
    (['search', 'x', '--unknown', 'y'], 2, 'unknown option'),
    (['validate', '--tag', 'gfw'], 2, 'search options'),
    (['--help'], 0, 'beside the executable'),
    (['search', '--help'], 0, 'Usage:'),
    ([], 2, 'Usage:'),
    (['search', 'google', '--file', cli_data, '--tag', 'gfw', '--type', 'keyword'], 0, 'gfw\tdomain:google.com'),
    (['search', 'GOOGLE', '--file', cli_data, '--tag', 'gfw@cn', '--type', 'keyword'], 0, 'attributes=cn'),
    (['search', 'accounts', '--file', cli_data, '--tag', 'gfw', '--type', 'keyword'], 0, 'full:accounts.google.com'),
    (['search', 'facebook', '--file', cli_data, '--type', 'keyword'], 0, 'keyword:facebook'),
    (['search', '^accounts[.]google[.]com$', '--file', cli_data, '--tag', 'gfw', '--type', 'regexp'], 0, 'full:accounts.google.com'),
    (['search', '^google[.]com$', '--file', cli_data, '--type', 'regexp'], 0, 'domain:google.com'),
    (['search', 'absent', '--file', cli_data, '--type', 'keyword'], 1, 'false'),
    (['search', 'google', '--file', cli_data, '--tag', 'absent', '--type', 'keyword'], 2, 'unknown category'),
    (['search', '[', '--file', cli_data, '--type', 'regexp'], 2, 'invalid regexp'),
    (['search', '(*NO_AUTO_POSSESS)(*NO_START_OPT)^(a|aa)+$', '--file', str(fixtures / 'regex-limit.dat'), '--type', 'regexp'], 2, 'regexp matching failed'),
    (['search', '--file', cli_data, '--type', 'keyword', '--', '-absent'], 1, 'false'),
]:
    check(args, code, output)

result = check(['search', 'google', '--file', cli_data, '--tag', 'gfw', '--type', 'keyword'])
assert len(result.stdout.splitlines()) == 3, result  # domain/full/regexp; not only keyword records
assert '\tregexp:' in result.stdout and 'other\t' not in result.stdout
result = check(['validate', '--file', str(fixtures / 'bad-wire.dat')], 2)
assert 'Download' not in result.stderr, result

# Never alter a real database beside the user's executable. Run isolated copies.
with tempfile.TemporaryDirectory(prefix='CLI 路径 ', dir=fixtures) as temp:
    temp = pathlib.Path(temp)
    command_dir = temp / 'commands'
    elsewhere = temp / 'elsewhere'
    command_dir.mkdir()
    elsewhere.mkdir()
    copied = command_dir / exe.name
    shutil.copy2(exe, copied)
    for pattern in ('libgeosite*.so*', 'libgeosite*.dylib', '*.dll'):
        for lib in exe.parent.glob(pattern):
            shutil.copy2(lib, command_dir / lib.name)
    # A CWD file must not override the missing executable-directory database.
    shutil.copy2(fixtures / 'new.dat', elsewhere / 'geosite.dat')
    result = check(['search', 'example.com'], 2, 'Database not found:', executable=copied, cwd=elsewhere)
    assert str(command_dir / 'geosite.dat') in result.stderr, result
    assert 'releases/latest/download/geosite.dat' in result.stderr, result
    assert 'releases/latest/download/dlc.dat' in result.stderr, result
    assert 'geoip.dat' not in result.stderr, result
    # Explicit files work even when no default exists, including dlc.dat names.
    shutil.copy2(fixtures / 'test.dat', elsewhere / 'dlc.dat')
    check(['search', 'example.com', '--file', 'dlc.dat'], 0, 'types=domain', executable=copied, cwd=elsewhere)
    shutil.copy2(fixtures / 'test.dat', command_dir / 'geosite.dat')
    check(['search', 'example.com'], 0, 'types=domain', executable=copied, cwd=elsewhere)
    check(['check'], 0, 'groups=2 rules=6', executable=copied, cwd=elsewhere)
    result = check(['search', 'example.com', '--file', 'missing-explicit.dat'], 2, 'Database not found:', executable=copied, cwd=elsewhere)
    assert 'missing-explicit.dat' in result.stderr, result
    env = dict(os.environ, PATH=str(command_dir) + os.pathsep + os.environ.get('PATH', ''))
    check(['search', 'example.com'], 0, 'types=domain', executable=exe.name, cwd=elsewhere, env=env)
    check(['search', 'new.test', '--file', str(fixtures / 'new.dat')], 0, 'new\t', executable=copied, cwd=elsewhere)
    if os.name != 'nt':
        alias = elsewhere / 'inspector-alias'
        alias.symlink_to(copied)
        check(['search', 'example.com'], 0, 'types=domain', executable=alias, cwd=elsewhere)
    # Corrupt defaults report a parse error, not a misleading download request.
    shutil.copy2(fixtures / 'bad-wire.dat', command_dir / 'geosite.dat')
    result = check(['search', 'example.com'], 2, executable=copied, cwd=elsewhere)
    assert 'Download' not in result.stderr, result
print(f'{count} CLI tests passed')
