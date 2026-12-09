"""Deterministic Nova/C++ workload generators for compile-time scaling tests.

Each workload has a Nova form and a structurally equivalent C++ form.  The
benchmark only measures compilation; the generated programs are still
semantically well-defined (bounded inputs 0..96) so future execution checks can
reuse the same generators.
"""

KINDS = ('branch_chain', 'many_functions', 'loops')

# Sizes are chosen to expose scaling, not to model a full application.  The
# largest loops size is capped because simplifycfg currently grows superlinearly.
DEFAULT_SIZES = {
    'branch_chain': (8, 32, 128, 512, 1024),
    'many_functions': (32, 128, 512, 1024),
    'loops': (8, 16, 32, 64, 128),
}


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
    raise ValueError('unknown workload: ' + kind)


def reference(kind, size, n):
    """Independent expected result for bounded n (used by execution checks)."""
    if kind == 'branch_chain':
        return max(0, min(size, n))
    if kind == 'many_functions':
        return sum(n * (i % 7 + 1) + (i % 13) for i in range(size))
    if kind == 'loops':
        return sum((i % 5 + 1) * n * (n - 1) // 2 for i in range(size))
    raise ValueError('unknown workload: ' + kind)
