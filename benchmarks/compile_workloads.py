"""Deterministic Nova/C++ workload generators for compile-time scaling tests.

Each workload has a Nova form and a structurally equivalent C++ form.  The
benchmark only measures compilation; the generated programs are still
semantically well-defined (bounded inputs 0..96) so future execution checks can
reuse the same generators.
"""

KINDS = ('branch_chain', 'many_functions', 'loops', 'arrays', 'strings',
         'classes', 'references', 'match')

# Sizes are chosen to expose scaling, not to model a full application.
DEFAULT_SIZES = {
    'branch_chain': (8, 32, 128, 512, 1024),
    'many_functions': (32, 128, 512, 1024),
    'loops': (8, 16, 32, 64, 128),
    'arrays': (16, 64, 256),
    'strings': (8, 32, 128),
    'classes': (8, 32, 64),
    'references': (16, 64, 256),
    'match': (16, 64, 256),
}


def _array_values(size):
    return [i % 9 + 1 for i in range(size)]


def _string_source(size):
    lines = ['function entry(n: int) -> int {', ' let total = 0;']
    for i in range(size):
        lines.append(f' let s{i} = "hello world {i}";')
        lines.append(f' total = total + s{i}.length();')
        lines.append(f' let v{i} = s{i}[0:3];')
        lines.append(f' total = total + v{i}.length();')
    lines.append(' return total + n;')
    lines.append('}')
    return '\n'.join(lines) + '\n'


def _class_source(size):
    lines = []
    for i in range(size):
        lines.append(f'''class C{i} {{
 private {{ x: int; }}
 public {{
  function __constructor__($x: int) {{ x = $x; }}
  function value() -> int {{ return x; }}
 }}
}}''')
    lines.append('function entry(n: int) -> int { let total = 0;')
    lines += [f' let c{i} = C{i}(n);' for i in range(size)]
    lines += [f' total = total + c{i}.value();' for i in range(size)]
    lines.append(' return total; }')
    return '\n'.join(lines) + '\n'


def _reference_source(size):
    lines = [f'function bump{i}(x: &int) -> void {{ x = x + 1; }}' for i in range(size)]
    lines.append('function entry(n: int) -> int { let a = n;')
    lines += [f' bump{i}(a);' for i in range(size)]
    lines.append(' return a; }')
    return '\n'.join(lines) + '\n'


def _match_source(size):
    lines = ['function entry(n: int) -> int {', ' match n {']
    lines += [f'  {i} => {{ return {i}; }}' for i in range(size)]
    lines += [f'  else => {{ return -1; }}', ' }', '}']
    return '\n'.join(lines) + '\n'


def _string_cpp(size):
    lines = ['#include <string>', 'extern "C" int entry(int n) {', ' int total = 0;']
    for i in range(size):
        lines.append(f' std::string s{i} = "hello world {i}";')
        lines.append(f' total += static_cast<int>(s{i}.size());')
        lines.append(f' auto v{i} = s{i}.substr(0, 3);')
        lines.append(f' total += static_cast<int>(v{i}.size());')
    lines.append(' return total + n; }')
    return '\n'.join(lines) + '\n'


def _class_cpp(size):
    lines = []
    for i in range(size):
        lines.append(f'class C{i} {{ int x; public: explicit C{i}(int v): x(v) {{}} int value() const {{ return x; }} }};')
    lines.append('extern "C" int entry(int n) { int total = 0;')
    lines += [f' C{i} c{i}(n);' for i in range(size)]
    lines += [f' total += c{i}.value();' for i in range(size)]
    lines.append(' return total; }')
    return '\n'.join(lines) + '\n'


def _reference_cpp(size):
    lines = [f'static void bump{i}(int& x) {{ ++x; }}' for i in range(size)]
    lines.append('extern "C" int entry(int n) { int a = n;')
    lines += [f' bump{i}(a);' for i in range(size)]
    lines.append(' return a; }')
    return '\n'.join(lines) + '\n'


def _match_cpp(size):
    lines = ['extern "C" int entry(int n) {', ' switch (n) {']
    lines += [f'  case {i}: return {i};' for i in range(size)]
    lines += ['  default: return -1;', ' }', '}']
    return '\n'.join(lines) + '\n'


def nova_source(kind, size):
    if kind == 'branch_chain':
        body = 'let sum=0; ' + ''.join(f'if n>{i} {{ sum=sum+1; }} ' for i in range(size)) + 'return sum;'
        return f'function entry(n: int) -> int {{ {body} }}\n'
    if kind == 'many_functions':
        functions = [f'private function f{i}(x: int) -> int {{ return x*{i % 7 + 1}+{i % 13}; }}'
                     for i in range(size)]
        body = ['function entry(n: int) -> int { let sum=0;']
        body += [f' sum=sum+f{i}(n);' for i in range(size)]
        body.append(' return sum; }')
        return '\n'.join(functions + body) + '\n'
    if kind == 'loops':
        body = ['function entry(n: int) -> int { let sum=0;']
        body += [f' for i{i} in range(n) {{ sum=sum+i{i}*{i % 5 + 1}; }}' for i in range(size)]
        body.append(' return sum; }')
        return '\n'.join(body) + '\n'
    if kind == 'arrays':
        values = ', '.join(str(v) for v in _array_values(size))
        return f'''function entry(n: int) -> int {{
 let a: array[int | {size}] = [{values}];
 let total = 0;
 for i in range({size}) {{ total = total + a[i]; }}
 return total + n;
}}
'''
    if kind == 'strings':
        return _string_source(size)
    if kind == 'classes':
        return _class_source(size)
    if kind == 'references':
        return _reference_source(size)
    if kind == 'match':
        return _match_source(size)
    raise ValueError('unknown workload: ' + kind)


def cpp_source(kind, size):
    if kind == 'branch_chain':
        body = 'int sum=0; ' + ''.join(f'if(n>{i}) ++sum; ' for i in range(size)) + 'return sum;'
        return ('__attribute__((noinline,used)) extern "C" int entry(int n){' + body + '}\n')
    if kind == 'many_functions':
        functions = [f'__attribute__((noinline)) static int f{i}(int x){{return x*{i % 7 + 1}+{i % 13};}}'
                     for i in range(size)]
        body = 'int sum=0; ' + ''.join(f'sum+=f{i}(n); ' for i in range(size)) + 'return sum;'
        functions.append('__attribute__((noinline,used)) extern "C" int entry(int n){' + body + '}')
        return '\n'.join(functions) + '\n'
    if kind == 'loops':
        body = 'int sum=0; '
        body += ''.join(f'for(int i{i}=0;i{i}<n;++i{i}) sum+=i{i}*{i % 5 + 1}; ' for i in range(size))
        return ('__attribute__((noinline,used)) extern "C" int entry(int n){' + body + 'return sum;}\n')
    if kind == 'arrays':
        values = ', '.join(str(v) for v in _array_values(size))
        return f'''extern "C" int entry(int n) {{
 int a[{size}] = {{{values}}};
 int total = 0;
 for (int i = 0; i < {size}; ++i) total += a[i];
 return total + n;
}}
'''
    if kind == 'strings':
        return _string_cpp(size)
    if kind == 'classes':
        return _class_cpp(size)
    if kind == 'references':
        return _reference_cpp(size)
    if kind == 'match':
        return _match_cpp(size)
    raise ValueError('unknown workload: ' + kind)


def reference(kind, size, n):
    """Independent expected result for bounded n (used by execution checks)."""
    if kind == 'branch_chain':
        return max(0, min(size, n))
    if kind == 'many_functions':
        return sum(n * (i % 7 + 1) + (i % 13) for i in range(size))
    if kind == 'loops':
        return sum((i % 5 + 1) * n * (n - 1) // 2 for i in range(size))
    if kind == 'arrays':
        return sum(_array_values(size)) + n
    if kind == 'strings':
        return sum(len(f'hello world {i}') + 3 for i in range(size)) + n
    if kind == 'classes':
        return size * n
    if kind == 'references':
        return n + size
    if kind == 'match':
        return n if 0 <= n < size else -1
    raise ValueError('unknown workload: ' + kind)
