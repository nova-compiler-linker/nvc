#!/usr/bin/env python3
"""Generate end-to-end Nova programs with an independently computed oracle.

Every case has a `main` entry, an expected exit status, optional stdout and
optional stdin. The runner compiles it with NVC -> LLVM 18 backend -> NVLD and
executes the resulting static ELF, so this is a behavior test, not just an IR
construction test.

Usage:
  python3 tests/e2e/generate_e2e.py --output build/e2e-corpus
"""
import argparse
import json
import pathlib
import random
import shutil


def arithmetic(rng, i):
    a, b = rng.randint(0, 20), rng.randint(0, 20)
    expected = (a * 3 + b * 5 + 7) % 101
    expr = f'(({a} * 3 + {b} * 5 + 7) % 101)'
    return ({f'case_{i}.nova': f'function main() -> int {{ let x = {a}; let y = {b}; return {expr}; }}\n'},
            expected, '')


def loop_sum(rng, i):
    k = rng.randint(1, 13)
    expected = k * (k - 1) // 2
    return ({f'case_{i}.nova': f'''function main() -> int {{
 let s = 0;
 for i in range({k}) {{ s = s + i; }}
 println("sum={{}}", s);
 return s;
}}
'''}, expected, f'sum={expected}\n')


def array_sum(rng, i):
    size = rng.choice([4, 8])
    values = [rng.randint(0, 9) for _ in range(size)]
    expected = sum(values) + values[0]
    literal = ', '.join(map(str, values))
    return ({f'case_{i}.nova': f'''function main() -> int {{
 let a: array[int | {size}] = [{literal}];
 let s = 0;
 for i in range({size}) {{ s = s + a[i]; }}
 println("first={{}} sum={{}}", a[0], s);
 return s + a[0] + 40;
}}
'''}, expected + 40, f'first={values[0]} sum={sum(values)}\n')


def functions(rng, i):
    n = rng.randint(1, 10)
    # iterative fibonacci to keep the oracle trivial
    a, b = 0, 1
    for _ in range(n):
        a, b = b, a + b
    return ({f'case_{i}.nova': f'''function fib(n: int) -> int {{
 if n < 2 {{ return n; }}
 return fib(n - 1) + fib(n - 2);
}}
function main() -> int {{ return fib({n}); }}
'''}, a, '')


def gcd_case(rng, i):
    a, b = rng.randint(1, 60), rng.randint(1, 60)
    x, y = a, b
    while y:
        x, y = y, x % y
    return ({f'case_{i}.nova': f'''function gcd(a: int, b: int) -> int {{
 while b <> 0 {{ a, b = b, a % b; }}
 return a;
}}
function main() -> int {{ return gcd({a}, {b}); }}
'''}, x, '')


def strings(rng, i):
    n = rng.randint(0, 30)
    word = rng.choice(['hello', 'Nova', 'compiler', '你好', 'éclair'])
    return ({f'case_{i}.nova': f'''function main() -> int {{
 let s = "{word}";
 let v = s[0:2];
 println("s={{}} n={{}} len={{}}", s, {n}, s.length());
 return {n};
}}
'''}, n, f's={word} n={n} len={len(word.encode())}\n')


def classes(rng, i):
    x, y = rng.randint(0, 20), rng.randint(0, 20)
    return ({f'case_{i}.nova': f'''class point {{
 private {{ x: int; y: int; }}
 public {{
  function __constructor__($x: int, $y: int) {{ x = $x; y = $y; }}
  function sum() -> int {{ return x + y; }}
 }}
}}
function main() -> int {{ let p = point({x}, {y}); return p.sum(); }}
'''}, x + y, '')


def inheritance(rng, i):
    v = rng.randint(0, 30)
    return ({f'case_{i}.nova': f'''class base {{
 public {{
  function __constructor__() {{}}
  function value() -> int {{ return {v}; }}
 }}
}}
class derived <- public base {{
 public {{
  function __constructor__() {{ super.__constructor__(); }}
  override function value() -> int {{ return {v + 1}; }}
 }}
}}
function main() -> int {{ let b: base = derived(); return b.value(); }}
'''}, v + 1, '')


def references(rng, i):
    delta = rng.randint(1, 9)
    n = rng.randint(0, 20)
    return ({f'case_{i}.nova': f'''function bump(x: &int) -> void {{ x = x + {delta}; }}
function main() -> int {{ let a = {n}; bump(a); return a; }}
'''}, n + delta, '')


def async_await(rng, i):
    n = rng.randint(0, 40)
    return ({f'case_{i}.nova': f'''async function double(x: int) -> int {{ return x * 2; }}
async function main() -> int {{ let t = double({n}); return await t; }}
'''}, n * 2, '')


def generators(rng, i):
    k = rng.randint(1, 9)
    expected = k * (k - 1) // 2
    return ({f'case_{i}.nova': f'''async function count(n: int) -> int {{
 for i in range(n) {{ yield i; }}
}}
async function main() -> int {{
 let s = count({k});
 let acc = 0;
 for e in s {{ acc = acc + e; }}
 println("acc={{}}", acc);
 return acc;
}}
'''}, expected, f'acc={expected}\n')


def multi_module(rng, i):
    k = rng.randint(1, 9)
    n = rng.randint(0, 10)
    return ({'main.nova': f'''function main() -> int {{ return helper::answer({n}); }}
''', 'helper.nova': f'''function answer(n: int) -> int {{ return n * {k} + {k + 1}; }}
'''}, n * k + k + 1, '')


def input_case(rng, i):
    n = rng.randint(0, 42)
    return ({f'case_{i}.nova': '''function main() -> int { let n: int; input(n); println("n={}", n); return n; }
'''}, n, f'n={n}\n', '', f'{n}\n')


def match_case(rng, i):
    c = rng.randint(-5, 5)
    n = rng.randint(-10, 10)
    expected = 1 if n > c else (-1 if n < c else 0)
    return ({f'case_{i}.nova': f'''function main() -> int {{
 match {n} {{
  {n} > {c} => {{ return 1; }}
  {n} < {c} => {{ return 255; }}
  else => {{ return 0; }}
 }}
}}
'''}, 1 if expected == 1 else (255 if expected == -1 else 0), '')


def nested_loops(rng, i):
    n = rng.randint(0, 20)
    expected = 36 + n
    return ({f'case_{i}.nova': f'''function main() -> int {{
 let s = 0;
 for i in range(4) {{ for j in range(4) {{ s = s + i * j; }} }}
 return s + {n};
}}
'''}, expected, '')


def array_write(rng, i):
    n = rng.randint(0, 5)
    expected = 28 + 8 * n
    return ({f'case_{i}.nova': f'''function main() -> int {{
 let a: array[int | 8] = [0, 0, 0, 0, 0, 0, 0, 0];
 for i in range(8) {{ a[i] = i + {n}; }}
 let s = 0; for i in range(8) {{ s = s + a[i]; }}
 return s;
}}
'''}, expected, '')


def array_iter(rng, i):
    n = rng.randint(0, 20)
    expected = 36 + n
    return ({f'case_{i}.nova': f'''function main() -> int {{
 let a: array[int | 8] = [1, 2, 3, 4, 5, 6, 7, 8];
 let s = 0; for e in a {{ s = s + e; }}
 return s + {n};
}}
'''}, expected, '')


def string_index(rng, i):
    n = rng.randint(0, 20)
    text = "abcdef"
    total = sum(ord(text[(k + n) % len(text)]) for k in range(12))
    expected = total % 251
    return ({f'case_{i}.nova': f'''function main() -> int {{
 let s = "{text}";
 let total = 0;
 for i in range(12) {{ total = total + int(s[(i + {n}) % {len(text)}]); }}
 return total % 251;
}}
'''}, expected, '')


def class_virtual(rng, i):
    n = rng.randint(0, 20)
    return ({f'case_{i}.nova': f'''class base {{
 public {{
  function __constructor__() {{}}
  function value() -> int {{ return 1; }}
 }}
}}
class derived <- public base {{
 public {{
  function __constructor__() {{ super.__constructor__(); }}
  override function value() -> int {{ return 2; }}
 }}
}}
function main() -> int {{ let b: base = derived(); return b.value() + {n}; }}
'''}, 2 + n, '')


def reference_loop(rng, i):
    n = rng.randint(0, 20)
    return ({f'case_{i}.nova': f'''private function bump(x: &int) -> void {{ x = x + 1; }}
function main() -> int {{
 let a = {n};
 for i in range(8) {{ bump(a); }}
 return a;
}}
'''}, n + 8, '')


def branch_chain(rng, i):
    n = rng.randint(0, 20)
    expected = min(n, 8)
    body = 'let s = 0; ' + ''.join(f'if {n} > {k} {{ s = s + 1; }} ' for k in range(8)) + 'return s;'
    return ({f'case_{i}.nova': f'function main() -> int {{ {body} }}\n'}, expected, '')


def trap_case(rng, i):
    return ({f'case_{i}.nova': '''function main() -> int { println("before trap"); let n = 2147483647; return n + 1; }
'''}, 134, 'before trap\n', 'NOVA-R-')


VALID = [
    ('arithmetic', arithmetic, 20),
    ('loops', loop_sum, 15),
    ('arrays', array_sum, 10),
    ('functions', functions, 10),
    ('gcd', gcd_case, 10),
    ('strings', strings, 10),
    ('classes', classes, 8),
    ('inheritance', inheritance, 8),
    ('references', references, 8),
    ('async', async_await, 8),
    ('generators', generators, 8),
    ('multi_module', multi_module, 6),
    ('input', input_case, 5),
    ('match', match_case, 5),
    ('trap', trap_case, 5),
    ('nested_loops', nested_loops, 8),
    ('array_write', array_write, 8),
    ('array_iter', array_iter, 8),
    ('string_index', string_index, 8),
    ('class_virtual', class_virtual, 8),
    ('reference_loop', reference_loop, 8),
    ('branch_chain', branch_chain, 8),
]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--output', default='build/e2e-corpus')
    parser.add_argument('--scale', type=int, default=1, help='repeat each category scale times')
    parser.add_argument('--seed', type=int, default=20261209)
    args = parser.parse_args()
    out = pathlib.Path(args.output)
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    rng = random.Random(args.seed)
    cases = []
    index = 0
    for category, generator, count in VALID:
        for _ in range(count * args.scale):
            files, expected_exit, stdout, *rest = generator(rng, index)
            directory = out / category / f'case_{index:05d}'
            directory.mkdir(parents=True)
            for name, content in files.items():
                (directory / name).write_text(content, encoding='utf-8')
            case = {'id': f'{category}_{index:05d}', 'category': category,
                    'directory': str(directory.relative_to(out)), 'files': sorted(files),
                    'expected_exit': expected_exit, 'expected_stdout': stdout}
            if rest and rest[0]:
                case['expected_stderr_contains'] = rest[0]
            if len(rest) > 1 and rest[1]:
                case['stdin'] = rest[1]
            cases.append(case)
            index += 1
    (out / 'manifest.json').write_text(json.dumps({'seed': args.seed, 'cases': cases}, indent=2),
                                       encoding='utf-8')
    print(f'generated {len(cases)} end-to-end cases at {out}')


if __name__ == '__main__':
    main()
