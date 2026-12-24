"""Which test cases of the built test programs does no ctest entry run? Only lists them, runs nothing (a few seconds).
Usage: tools/forgotten_tests.py <build folder>     Fails if there is one. Cases marked skip() are measurements, run by hand."""
import json, os, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

build = os.path.abspath(sys.argv[1])
entries = {}
for test in json.loads(subprocess.run(['ctest', '--show-only=json-v1'], cwd=build, capture_output=True, text=True, check=True).stdout)['tests']:
    command = test.get('command')
    if command and command[0].endswith('_tests'):
        entries.setdefault(command[0], []).append(command[1:])
for folder, inner, files in os.walk(build):
    inner[:] = [d for d in inner if d not in ('CMakeFiles', '_deps')]
    for name in files:
        path = os.path.join(folder, name)
        if name.endswith('_tests') and os.access(path, os.X_OK):
            entries.setdefault(path, [])


def cases(program, options):
    listed = subprocess.run([program, *(o for o in options if o.startswith('-')), '--list-test-cases'], cwd=os.path.dirname(program), capture_output=True, text=True, timeout=60, check=True).stdout
    return {line.strip() for line in listed.split('\n') if line.strip() and not line.startswith(('[doctest]', '====', '----'))}


def look(program):
    everything, run = cases(program, []), set()
    for options in entries[program]:
        run |= cases(program, options)
    return len(everything), sorted(everything - run)


with ThreadPoolExecutor(4) as pool:
    found = dict(zip(sorted(entries), pool.map(look, sorted(entries))))
for program, (_, forgotten) in found.items():
    for case in forgotten:
        print(f'{os.path.basename(program)}: "{case}" is run by no test entry')
total, left = sum(n for n, _ in found.values()), sum(len(f) for _, f in found.values())
print(f'{total} test cases in {len(found)} programs, {left} forgotten')
sys.exit(1 if left or not total else 0)
