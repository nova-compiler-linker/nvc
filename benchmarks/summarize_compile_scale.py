#!/usr/bin/env python3
"""Render compile_scale.py results as Markdown tables."""
import argparse
import json
import re
from pathlib import Path

VARIANT_LABELS = {
    'nvc_ir': 'NVC IR (7 passes)',
    'nvc_ir_no_passes': 'NVC IR (no passes)',
    'nvc_object': 'NVC object',
    'clang_ir_O0': 'Clang -O0 IR',
    'clang_ir_O2': 'Clang -O2 IR',
    'clang_object_O2': 'Clang -O2 object',
    'gcc_object_O2': 'GCC -O2 object',
}


def f(value, digits=1):
    return f'{value:.{digits}f}'


def ir_stats(path):
    try:
        text = Path(path).read_text(errors='replace')
    except OSError:
        return None
    blocks = instructions = allocas = calls = 0
    for line in text.splitlines():
        if re.match(r'^[A-Za-z0-9_.]+:', line):
            blocks += 1
        elif line.startswith('  '):
            instructions += 1
            if ' alloca ' in line:
                allocas += 1
            if ' call ' in line or line.lstrip().startswith('call '):
                calls += 1
    return len(text), blocks, instructions, allocas, calls


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('results', type=Path)
    parser.add_argument('--markdown', type=Path)
    args = parser.parse_args()
    report = json.loads(args.results.read_text())
    lines = []
    lines.append('## 编译时间（中位数，毫秒）\n')
    lines.append('| 工作负载 | 规模 | NVC IR | NVC 无 Pass | NVC 目标文件 | Clang -O0 IR | Clang -O2 IR | Clang -O2 目标 | GCC -O2 目标 |')
    lines.append('|---|---:|---:|---:|---:|---:|---:|---:|---:|')
    for kind, record in report['workloads'].items():
        for case in record['cases']:
            row = [kind, str(case['size'])]
            for name in ('nvc_ir', 'nvc_ir_no_passes', 'nvc_object',
                         'clang_ir_O0', 'clang_ir_O2', 'clang_object_O2', 'gcc_object_O2'):
                variant = case['variants'].get(name)
                row.append(f(variant['median_ms']) if variant else '-')
            lines.append('| ' + ' | '.join(row) + ' |')
    lines.append('')
    lines.append('## 阶段剖面（微秒，中位数）\n')
    lines.append('| 工作负载 | 规模 | 前端 | lowering | 优化 | 序列化 | manifest | 输入校验 | IR 指令 |')
    lines.append('|---|---:|---:|---:|---:|---:|---:|---:|---:|')
    for kind, record in report['workloads'].items():
        for case in record['cases']:
            profile = case.get('profile')
            if not profile or 'error' in profile:
                continue
            lines.append('| ' + ' | '.join([
                kind, str(case['size']),
                f(profile['frontend_median_us']), f(profile['lowering_median_us']),
                f(profile['optimization_median_us']), f(profile['serialization_median_us']),
                f(profile['manifest_median_us']), f(profile['input_verify_median_us']),
                str(profile['instructions_after'])]) + ' |')
    lines.append('')
    lines.append('## 逐 Pass（最大规模，微秒，中位数）\n')
    lines.append('| 工作负载 | 规模 | Pass | Pass 本体 | Pass 后校验 |')
    lines.append('|---|---:|---|---:|---:|')
    for kind, record in report['workloads'].items():
        if not record['cases']:
            continue
        case = max(record['cases'], key=lambda item: item['size'])
        profile = case.get('profile')
        if not profile or 'error' in profile:
            continue
        for item in profile.get('pass_profile', []):
            lines.append('| ' + ' | '.join([
                kind, str(case['size']), item['name'],
                f(item['pass_median_us']), f(item['verify_median_us'])]) + ' |')
    text = '\n'.join(lines) + '\n'
    lines.append('## IR 结构（字节 / 基本块 / 指令 / alloca / call）\n')
    lines.append('| 工作负载 | 规模 | NVC 有 Pass | NVC 无 Pass | Clang -O2 IR |')
    lines.append('|---|---:|---|---|---|')
    for kind, record in report['workloads'].items():
        for case in record['cases']:
            base = args.results.parent / f'{kind}_{case["size"]}'
            cells = []
            for name in ('nvc.ll', 'nvc-no-passes.ll', 'clang.ll'):
                stats = ir_stats(base / name)
                cells.append(' / '.join(str(x) for x in stats) if stats else '-')
            lines.append('| ' + ' | '.join([kind, str(case['size']), *cells]) + ' |')
    text = '\n'.join(lines) + '\n'
    if args.markdown:
        args.markdown.write_text(text)
    print(text)


if __name__ == '__main__':
    main()
