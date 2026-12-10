#!/usr/bin/env python3
"""Render the broad runtime kernel matrix as an SVG."""
import argparse
import json
import pathlib

import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
import numpy as np

COLORS = {'nvc': '#1f4e79', 'clang': '#d97706', 'gcc': '#2e7d32'}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--suite', default='build/benchmark-runtime-suite-final2/results.json')
    parser.add_argument('--output', default='benchmarks/figures')
    args = parser.parse_args()
    data = json.loads(pathlib.Path(args.suite).read_text(encoding='utf-8'))
    calls = data['calls_per_run']
    names = [c['name'] for c in data['cases']]
    variants = ['nvc', 'clang', 'gcc']
    values = {v: [] for v in variants}
    for case in data['cases']:
        for variant in variants:
            values[variant].append(case['variants'][variant]['runtime_median_ns'] / calls)

    fig, ax = plt.subplots(figsize=(11.0, 5.2), constrained_layout=True)
    y = np.arange(len(names))
    height = 0.26
    for offset, variant in zip((-height, 0.0, height), variants):
        ax.barh(y + offset, values[variant], height=height,
                color=COLORS[variant], label=variant.upper() if variant == 'nvc' else variant.title())
    ax.set_yticks(y)
    ax.set_yticklabels(names, fontsize=8)
    ax.set_xscale('log')
    ax.set_xlabel('median time per call (ns, log)', fontsize=9)
    ax.set_title('18-kernel executable matrix: NVC vs Clang/GCC -O2', fontsize=12, weight='bold')
    ax.grid(True, axis='x', color='#d9d9d9', linewidth=0.7)
    ax.set_axisbelow(True)
    ax.legend(frameon=False, ncol=3, fontsize=9, loc='lower right')
    output = pathlib.Path(args.output)
    output.mkdir(parents=True, exist_ok=True)
    fig.savefig(output / 'runtime-suite.svg', bbox_inches='tight')
    plt.close(fig)
    print(f'wrote {output / "runtime-suite.svg"}')


if __name__ == '__main__':
    main()
