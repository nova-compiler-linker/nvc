#!/usr/bin/env python3
"""Generate a deterministic Nova source corpus for compiler stress testing.

The corpus is intentionally source-level: every valid case must pass the same
frontend, lowering, Pass pipeline and verifier that `nvc` uses in production.
Large copies are written under build/ (ignored); this script is the committed
input, not the generated corpus.

Usage:
  python3 tests/stress/generate_corpus.py --output build/stress-corpus
  python3 tests/stress/generate_corpus.py --output build/stress-corpus --valid 6000
"""
import argparse
import json
import pathlib
import random
import shutil


def integer(rng, low=-20, high=20):
    return rng.randint(low, high)


def int_expr(rng, depth, variables):
    if depth <= 0 or rng.random() < 0.28:
        if rng.random() < 0.55:
            return rng.choice(variables)
        return str(integer(rng))
    op = rng.choice(['+', '-', '*', '+', '-', '*', '/', '%'])
    left = int_expr(rng, depth - 1, variables)
    if op in ('/', '%'):
        # A literal zero divisor is a source-level error, not a stress target.
        right = str(rng.choice([-9, -7, -5, -3, -2, -1, 1, 2, 3, 5, 7, 9]))
    else:
        right = int_expr(rng, depth - 1, variables)
    return f'({left} {op} {right})'


def bool_expr(rng, variables):
    left = int_expr(rng, rng.randint(0, 2), variables)
    right = int_expr(rng, rng.randint(0, 2), variables)
    op = rng.choice(['<', '>', '<=', '>=', '==', '<>'])
    return f'({left} {op} {right})'


def arithmetic(rng, index):
    body = ['function entry(n: int) -> int {']
    variables = ['n']
    for i in range(rng.randint(2, 7)):
        name = f'v{i}'
        body.append(f'  let {name} = {int_expr(rng, rng.randint(1, 4), variables)};')
        variables.append(name)
    if rng.random() < 0.7:
        body.append(f'  if {bool_expr(rng, variables)} {{ v0 = v0 + {integer(rng, 1, 9)}; }}')
    for i in range(rng.randint(0, 3)):
        target = rng.choice(variables)
        body.append(f'  {target} = {target} {rng.choice(["+", "-", "*"])} {integer(rng)};')
    body.append(f'  return {int_expr(rng, rng.randint(0, 3), variables)};')
    body.append('}')
    return {f'case_{index}.nova': '\n'.join(body)}


def call_chain(rng, index):
    count = rng.randint(3, 10)
    lines = [f'function f{i}(x: int) -> int {{ return x {rng.choice(["+", "-", "*"])} {integer(rng, 1, 9)}; }}' for i in range(count)]
    lines.append(f'function g0(x: int) -> int {{ return f0(x) + {integer(rng, 1, 9)}; }}')
    for i in range(1, count):
        lines.append(f'function g{i}(x: int) -> int {{ return g{i - 1}(x) + f{i}(x); }}')
    lines.append('function entry(n: int) -> int {')
    lines.append('  let s = 0;')
    for i in range(count):
        lines.append(f'  s = s + f{i}(n) + g{i}(n);')
    lines.append('  return s;')
    lines.append('}')
    return {f'case_{index}.nova': '\n'.join(lines)}


def control_flow(rng, index):
    lines = ['function entry(n: int) -> int {', '  let s = 0;']
    for i in range(rng.randint(2, 5)):
        c = integer(rng, -8, 8)
        lines.append(f'  if n > {c} {{ s = s + {integer(rng, 1, 9)}; }} elseif n > {c - 3} {{ s = s - {integer(rng, 1, 5)}; }} else {{ s = s + n; }}')
    lines.append(f'  let i = 0; while i < {rng.randint(1, 8)} {{ s = s + i; i = i + 1; if i == {rng.randint(1, 4)} {{ continue; }} if i > {rng.randint(5, 10)} {{ break; }} }}')
    lines.append('  return s;')
    lines.append('}')
    return {f'case_{index}.nova': '\n'.join(lines)}


def range_loops(rng, index):
    stop = rng.randint(2, 12)
    step = rng.choice([1, 2, 3, -1, -2])
    lines = ['function entry(n: int) -> int {', '  let s = 0;',
             f'  for i in range(0, {stop}, {step}) {{ s = s + i; }}']
    if rng.random() < 0.7:
        inner = rng.randint(1, 6)
        lines.append(f'  for i in range(0, {stop}) {{ for j in range(0, {inner}) {{ s = s + i * j; }} }}')
    if rng.random() < 0.6:
        lines.append(f'  for i in range(0, {stop}) {{ if i == {rng.randint(0, max(0, stop - 1))} {{ break; }} if i % 2 == 0 {{ continue; }} s = s + i; }}')
    lines.append('  return s + n;')
    lines.append('}')
    return {f'case_{index}.nova': '\n'.join(lines)}


def arrays(rng, index):
    size = rng.choice([4, 8, 16])
    values = ', '.join(str(integer(rng, -9, 9)) for _ in range(size))
    lines = ['function total(a: const &array[int | ' + str(size) + ']) -> int {',
             '  let s = 0;', '  for v in a { s = s + v; }', '  return s;', '}',
             'function entry(n: int) -> int {',
             f'  let a: array[int | {size}] = [{values}];',
             '  let s = 0;',
             f'  for i in range({size}) {{ s = s + a[i]; a[i] = a[i] + n; }}',
             '  return s + total(a);', '}']
    if rng.random() < 0.5:
        lines.insert(5, f'function first(a: &array[int | {size}]) -> int {{ return a[0]; }}')
    return {f'case_{index}.nova': '\n'.join(lines)}


def strings(rng, index):
    words = rng.choice(['"abc"', '"hello world"', '"Nova"', '"a-zA-Z0-9"', '"你好"', '"éclair"'])
    lines = ['function entry(n: int) -> int {',
             f'  let s = {words};',
             '  let len = s.length();',
             f'  let c = int(s[{rng.randint(0, 2)}]);',
             f'  let view = s[0:{rng.randint(1, 3)}];',
             f'  if s == {words} {{ return len + c + view.length() + n; }}',
             '  return len + n;', '}']
    return {f'case_{index}.nova': '\n'.join(lines)}


def classes(rng, index):
    value = rng.randint(1, 20)
    use_inherit = rng.random() < 0.5
    if not use_inherit:
        return {f'case_{index}.nova': f'''class point {{
 private {{ x: int; y: int; }}
 public {{
  function __constructor__($x: int, $y: int) {{ x = $x; y = $y; }}
  function sum() -> int {{ return x + y; }}
 }}
}}
function entry(n: int) -> int {{
 let p = point(n, {value});
 return p.sum();
}}'''}
    return {f'case_{index}.nova': f'''class base {{
 public {{
  function __constructor__() {{}}
  function value() -> int {{ return {value}; }}
 }}
}}
class derived <- public base {{
 public {{
  function __constructor__() {{ super.__constructor__(); }}
  override function value() -> int {{ return {value + 1}; }}
 }}
}}
function entry(n: int) -> int {{
 let b: base = derived();
 return b.value() + n;
}}'''}


def references(rng, index):
    delta = rng.randint(1, 9)
    return {f'case_{index}.nova': f'''function bump(x: &int) -> void {{ x = x + {delta}; }}
function max_slot(a: &int, b: &int) -> &int {{
 if a > b {{ return a; }}
 return b;
}}
function entry(n: int) -> int {{
 let a = n; let b = n + 1;
 bump(a);
 let &r = a;
 r = r + 1;
 let m = max_slot(a, b);
 return a + b + m;
}}'''}


def async_cases(rng, index):
    n = rng.randint(1, 8)
    if rng.random() < 0.5:
        return {f'case_{index}.nova': f'''async function double(x: int) -> int {{ return x * 2; }}
async function entry(n: int) -> int {{
 let t = double(n);
 return await t;
}}'''}
    return {f'case_{index}.nova': f'''async function count(n: int) -> int {{
 for i in range(n) {{ yield i; }}
}}
async function entry(n: int) -> int {{
 let s = count(n);
 let acc = 0;
 for e in s {{ acc = acc + e; }}
 return acc;
}}'''}


def matches(rng, index):
    c = integer(rng, -5, 5)
    if rng.random() < 0.5:
        return {f'case_{index}.nova': f'''function entry(n: int) -> int {{
 match n {{
  {c} => {{ return 1; }}
  {c + 1} => {{ return 2; }}
  else => {{ return 0; }}
 }}
}}'''}
    return {f'case_{index}.nova': f'''function entry(n: int) -> int {{
 match n {{
  n > {c} => {{ return 1; }}
  n < {c} => {{ return -1; }}
  else => {{ return 0; }}
 }}
}}'''}


def globals_and_math(rng, index):
    k = integer(rng, -20, 20)
    return {f'case_{index}.nova': f'''import math;
const K: int = {k};
const L: float = 1.5;
function entry(n: int) -> int {{
 let f = L * 2.0 + math::sqrt(4.0);
 if f > 1.0 {{ return n + K + int(f); }}
 return n + K;
}}'''}


def deep_case(rng, index):
    depth = rng.choice([24, 48, 72])
    expr = 'n'
    for i in range(depth):
        expr = f'({expr} + {i % 7 + 1})'
    lines = ['function entry(n: int) -> int {', f'  let x = {expr};']
    for i in range(depth // 4):
        lines.append(f'  if x > {i} {{ x = x - 1; }} else {{ x = x + 1; }}')
    lines.append('  return x;'); lines.append('}')
    return {f'case_{index}.nova': '\n'.join(lines)}


def many_functions(rng, index):
    count = rng.choice([32, 64, 96])
    lines = [f'private function f{i}(x: int) -> int {{ return x * {i % 7 + 1} + {i % 13}; }}' for i in range(count)]
    lines.append('function entry(n: int) -> int {')
    lines.append(' let s = 0;')
    for i in range(count):
        lines.append(f' s = s + f{i}(n);')
    lines.append(' return s;'); lines.append('}')
    return {f'case_{index}.nova': '\n'.join(lines)}


def multi_module(rng, index):
    k = rng.randint(1, 9)
    return {
        'main.nova': f'''function entry(n: int) -> int {{
 return lib_mod::answer(n) + {k};
}}''',
        'lib_mod.nova': f'''function answer(n: int) -> int {{
 return n * {k} + {k + 1};
}}'''
    }


VALID = [
    ('arithmetic', arithmetic, 400),
    ('call_chain', call_chain, 300),
    ('control_flow', control_flow, 300),
    ('range_loops', range_loops, 300),
    ('arrays', arrays, 300),
    ('strings', strings, 300),
    ('classes', classes, 300),
    ('references', references, 200),
    ('async', async_cases, 150),
    ('match', matches, 150),
    ('globals_math', globals_and_math, 150),
    ('deep', deep_case, 100),
    ('many_functions', many_functions, 25),
    ('multi_module', multi_module, 25),
]


def invalid_cases(rng, index):
    kind = index % 12
    if kind == 0:
        return {f'bad_{index}.nova': 'function entry(n: int) -> int { return n + ; }\n'}, 'syntax'
    if kind == 1:
        return {f'bad_{index}.nova': 'function entry(n: int) -> int { return missing(n); }\n'}, 'undeclared'
    if kind == 2:
        return {f'bad_{index}.nova': 'function entry(n: int) -> int { let s = "x"; return s + n; }\n'}, 'type'
    if kind == 3:
        return {f'bad_{index}.nova': 'function entry(n: int) -> int { return n; }\nfunction entry(n: int) -> int { return n; }\n'}, 'duplicate'
    if kind == 4:
        return {f'bad_{index}.nova': 'function entry(n: int) -> int { return 1 / 0; }\n'}, 'literal-division'
    if kind == 5:
        return {f'bad_{index}.nova': 'function entry(n: int) -> int { for i in range(0, n, 0) { return i; } return 0; }\n'}, 'zero-step'
    if kind == 6:
        return {f'bad_{index}.nova': 'function entry(n: int) -> int { break; return n; }\n'}, 'break-outside-loop'
    if kind == 7:
        return {f'bad_{index}.nova': 'function entry(n: int) -> int { return; }\n'}, 'missing-return-value'
    if kind == 8:
        return {f'bad_{index}.nova': 'function entry(n: int) -> int { while n { n = n - 1; } return n; }\n'}, 'non-bool-condition'
    if kind == 9:
        return {f'bad_{index}.nova': 'function f(x: const &int) -> void { x = 1; }\nfunction entry(n: int) -> int { f(n); return n; }\n'}, 'const-write'
    if kind == 10:
        return {f'bad_{index}.nova': 'function entry(n: int) -> int { let a: array[int | 4] = [1, 2]; return a[0] + n; }\n'}, 'array-shape'
    return {f'bad_{index}.nova': 'function entry(n: int) -> int { let x: int; return x + n; }\n'}, 'use-before-init'


def robust_case(seed, index):
    rng = random.Random(seed + index)
    # Truncations and token deletions from a valid source are parser robustness
    # probes: either accepting or rejecting is fine, but crashing or hanging is not.
    base = arithmetic(rng, index)[f'case_{index}.nova']
    mode = index % 5
    if mode == 0:
        return {f'robust_{index}.nova': base[:max(1, len(base) // 2)]}
    if mode == 1:
        return {f'robust_{index}.nova': base.replace(';', '', rng.randint(1, 3))}
    if mode == 2:
        return {f'robust_{index}.nova': base.replace('{', '', 1)}
    if mode == 3:
        return {f'robust_{index}.nova': base + '\n# unterminated? no, comment is fine\n'}
    # A known parser-recovery edge: a static member after a visibility group.
    # It is intentionally not a valid Nova program; the stress runner only
    # requires termination without a signal.
    return {f'robust_{index}.nova': 'class C { public static let k: int = 3; public { function __constructor__() {} } } function entry(n: int) -> int { return n; }\n'}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--output', default='build/stress-corpus')
    parser.add_argument('--valid', type=int, default=3000)
    parser.add_argument('--invalid', type=int, default=500)
    parser.add_argument('--robust', type=int, default=200)
    parser.add_argument('--seed', type=int, default=20261209)
    args = parser.parse_args()
    out = pathlib.Path(args.output)
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    manifest = {'seed': args.seed, 'cases': []}
    rng = random.Random(args.seed)
    # Scale category counts proportionally while keeping every direction present.
    total_weight = sum(weight for _, _, weight in VALID)
    generated = 0
    for category, generator, weight in VALID:
        count = max(1, round(args.valid * weight / total_weight))
        for i in range(count):
            index = generated
            files = generator(rng, index)
            directory = out / category / f'case_{index:05d}'
            directory.mkdir(parents=True)
            for name, content in files.items():
                (directory / name).write_text(content + ('' if content.endswith('\n') else '\n'), encoding='utf-8')
            manifest['cases'].append({'id': f'{category}_{index:05d}', 'category': category,
                                      'kind': 'valid', 'directory': str(directory.relative_to(out)),
                                      'files': sorted(files)})
            generated += 1
    for i in range(args.invalid):
        files, reason = invalid_cases(rng, i)
        directory = out / 'invalid' / f'case_{i:05d}'
        directory.mkdir(parents=True)
        for name, content in files.items():
            (directory / name).write_text(content, encoding='utf-8')
        manifest['cases'].append({'id': f'invalid_{i:05d}', 'category': 'invalid', 'kind': 'invalid',
                                  'reason': reason, 'directory': str(directory.relative_to(out)),
                                  'files': sorted(files)})
    for i in range(args.robust):
        files = robust_case(args.seed, i)
        directory = out / 'robust' / f'case_{i:05d}'
        directory.mkdir(parents=True)
        for name, content in files.items():
            (directory / name).write_text(content, encoding='utf-8')
        manifest['cases'].append({'id': f'robust_{i:05d}', 'category': 'robust', 'kind': 'robust',
                                  'directory': str(directory.relative_to(out)), 'files': sorted(files)})
    (out / 'manifest.json').write_text(json.dumps(manifest, indent=2), encoding='utf-8')
    print(f'generated {len(manifest["cases"])} cases at {out}')
    print('valid:', sum(1 for c in manifest['cases'] if c['kind'] == 'valid'),
          'invalid:', sum(1 for c in manifest['cases'] if c['kind'] == 'invalid'),
          'robust:', sum(1 for c in manifest['cases'] if c['kind'] == 'robust'))


if __name__ == '__main__':
    main()
