"""Deterministic real Nova inputs and independent C++ reference formulas."""
NAMES = ('range_sum', 'branch_chain', 'call_chain')


def source(name, size):
    if name == 'range_sum':
        body = 'let sum=0; for i in range(n) { sum=sum+i; } return sum;'
    elif name == 'branch_chain':
        body = 'let sum=0; '+''.join(f'if n>{i} {{ sum=sum+1; }} ' for i in range(size))+'return sum;'
    elif name == 'call_chain':
        value = 'n'
        for _ in range(size):
            value = 'helper('+value+')'
        return ('private function helper(x: int) -> int { return x+1; }\n'
                'function entry(n: int) -> int { return '+value+'; }\n')
    else:
        raise ValueError('unknown kernel: '+name)
    return 'function entry(n: int) -> int { '+body+' }\n'


def reference(name, size):
    return {'range_sum': 'return n*(n-1)/2;',
            'branch_chain': f'return n<0?0:n>{size}?{size}:n;',
            'call_chain': f'return n+{size};'}[name]
