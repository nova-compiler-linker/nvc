#!/usr/bin/env python3
"""Render the committed performance figures from benchmark JSON results.

The JSON files are produced by the benchmark scripts and are kept under build/
(ignored). The SVGs under docs/benchmarks/figures are committed so the performance report
is readable without re-running the measurements.

Usage:
  python3 benchmarks/plot_performance.py \
    --baseline build/benchmark-compile-scale-baseline/results.json \
    --final build/benchmark-compile-scale-final3/results.json \
    --opt0 build/benchmark-compile-scale-final3-opt0/results.json \
    --runtime build/benchmark-runtime-comparison-final3/results.json \
    --output docs/benchmarks/figures
"""
import argparse
import json
import pathlib

import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt

COLORS = {'nvc': '#1f4e79', 'nvc_light': '#5b8db8', 'clang': '#d97706',
          'gcc': '#2e7d32', 'baseline': '#777777', 'grid': '#d9d9d9'}
WORKLOADS = [('branch_chain', 'branch_chain'), ('many_functions', 'many_functions'), ('loops', 'loops')]


def load(path):
    return json.loads(pathlib.Path(path).read_text(encoding='utf-8'))


def cases(doc, workload):
    return sorted(doc['workloads'][workload]['cases'], key=lambda c: c['size'])


def value(case, variant, field='median_ms'):
    return case['variants'][variant][field]


def style(ax):
    ax.grid(True, which='major', color=COLORS['grid'], linewidth=0.8)
    ax.grid(True, which='minor', color=COLORS['grid'], linewidth=0.4, alpha=0.5)
    ax.set_axisbelow(True)
    for spine in ('top', 'right'):
        ax.spines[spine].set_visible(False)


def source_ir_scale(baseline, final, output):
    fig, axes = plt.subplots(1, 3, figsize=(12.0, 4.1), constrained_layout=True)
    for ax, (key, title) in zip(axes, WORKLOADS):
        b = cases(baseline, key)
        f = cases(final, key)
        sizes = {c['size'] for c in f}
        b = [c for c in b if c['size'] in sizes]
        ax.plot([c['size'] for c in b], [value(c, 'nvc_ir') for c in b], '--o',
                color=COLORS['baseline'], linewidth=1.4, markersize=4, label='NVC baseline (before)')
        ax.plot([c['size'] for c in f], [value(c, 'nvc_ir') for c in f], '-o',
                color=COLORS['nvc'], linewidth=2.0, markersize=5, label='NVC final')
        ax.plot([c['size'] for c in f], [value(c, 'clang_ir_O2') for c in f], '-s',
                color=COLORS['clang'], linewidth=1.8, markersize=4.5, label='Clang -O2')
        ax.set_xscale('log', base=2)
        ax.set_yscale('log')
        ax.set_title(title, fontsize=11, weight='bold')
        ax.set_xlabel('generated program size', fontsize=9)
        ax.set_ylabel('compile time (ms, log)', fontsize=9)
        style(ax)
    handles, labels = axes[0].get_legend_handles_labels()
    fig.legend(handles, labels, loc='lower center', bbox_to_anchor=(0.5, -0.08),
               ncol=3, frameon=False, fontsize=9)
    fig.suptitle('Source-to-IR compile time vs. program size', fontsize=13, weight='bold', y=1.10)
    fig.savefig(output / 'source-ir-scale.svg', bbox_inches='tight')
    plt.close(fig)


def source_ir_ratio(final, output):
    fig, ax = plt.subplots(figsize=(7.2, 4.0), constrained_layout=True)
    markers = {'branch_chain': 'o', 'many_functions': 's', 'loops': '^'}
    colors = {'branch_chain': COLORS['nvc'], 'many_functions': COLORS['clang'], 'loops': COLORS['gcc']}
    for key, title in WORKLOADS:
        f = cases(final, key)
        ratios = [value(c, 'nvc_ir') / value(c, 'clang_ir_O2') for c in f]
        ax.plot([c['size'] for c in f], ratios, marker=markers[key], color=colors[key],
                linewidth=1.8, markersize=5, label=title)
    ax.axhline(1.0, color='#222222', linewidth=1.2, linestyle='--')
    ax.text(0.01, 1.015, 'parity', transform=ax.get_yaxis_transform(), fontsize=8, color='#222222')
    ax.set_xscale('log', base=2)
    ax.set_ylim(0, 1.08)
    ax.set_xlabel('generated program size', fontsize=9)
    ax.set_ylabel('NVC / Clang -O2 compile time', fontsize=9)
    ax.set_title('Below parity is faster than Clang -O2', fontsize=12, weight='bold')
    ax.legend(frameon=False, fontsize=9)
    style(ax)
    fig.savefig(output / 'source-ir-ratio.svg', bbox_inches='tight')
    plt.close(fig)


def object_compile(final, opt0, output):
    labels = ['branch_chain 1024', 'many_functions 1024', 'loops 128']
    keys = [('branch_chain', 1024), ('many_functions', 1024), ('loops', 128)]
    def pick(doc, workload, size, variants):
        case = next(c for c in cases(doc, workload) if c['size'] == size)
        for variant in variants:
            if variant in case['variants']:
                return value(case, variant)
        raise KeyError(variants[0])
    values = {
        'NVC native (backend -O2)': [pick(final, w, s, ('nvc_object_native', 'nvc_object')) for w, s in keys],
        'NVC native (backend -O0)': [pick(opt0, w, s, ('nvc_object_native', 'nvc_object')) for w, s in keys],
        'Clang -O2': [pick(final, w, s, ('clang_object_O2',)) for w, s in keys],
        'GCC -O2': [pick(final, w, s, ('gcc_object_O2',)) for w, s in keys],
    }
    fig, ax = plt.subplots(figsize=(9.0, 4.2), constrained_layout=True)
    x = range(len(labels))
    width = 0.2
    colors = [COLORS['nvc'], COLORS['nvc_light'], COLORS['clang'], COLORS['gcc']]
    for i, ((label, vals), color) in enumerate(zip(values.items(), colors)):
        positions = [p + (i - 1.5) * width for p in x]
        bars = ax.bar(positions, vals, width, label=label, color=color)
        for bar, v in zip(bars, vals):
            ax.text(bar.get_x() + bar.get_width() / 2, v + 8, f'{v:.0f}', ha='center', va='bottom', fontsize=7)
    ax.set_xticks(list(x))
    ax.set_xticklabels(labels, fontsize=9)
    ax.set_ylabel('source-to-object time (ms)', fontsize=9)
    ax.set_title('Source-to-object time: NVC native driver vs. native compilers',
                 fontsize=11, weight='bold')
    ax.set_ylim(0, max(max(v) for v in values.values()) * 1.16)
    ax.legend(frameon=False, fontsize=8, ncol=2)
    style(ax)
    fig.savefig(output / 'object-compile.svg', bbox_inches='tight')
    plt.close(fig)


def runtime_chart(runtime, output):
    names = ['range_sum', 'branch_chain', 'call_chain']
    variants = ['nvc', 'clang', 'gcc']
    labels = {'nvc': 'NVC', 'clang': 'Clang -O2', 'gcc': 'GCC -O2'}
    colors = {'nvc': COLORS['nvc'], 'clang': COLORS['clang'], 'gcc': COLORS['gcc']}
    calls = runtime.get('calls_per_run', 10000)
    fig, ax = plt.subplots(figsize=(8.0, 4.0), constrained_layout=True)
    x = range(len(names))
    width = 0.26
    for i, variant in enumerate(variants):
        vals = []
        for name in names:
            case = next(c for c in runtime['cases'] if c['name'] == name)
            vals.append(case['variants'][variant]['runtime_median_ns'] / calls)
        positions = [p + (i - 1) * width for p in x]
        bars = ax.bar(positions, vals, width, label=labels[variant], color=colors[variant])
        for bar, v in zip(bars, vals):
            ax.text(bar.get_x() + bar.get_width() / 2, v * 1.03, f'{v:.2f}',
                    ha='center', va='bottom', fontsize=7)
    ax.set_ylim(0, max(v for name in names
                      for variant in variants
                      for v in [next(c for c in runtime['cases'] if c['name'] == name)['variants'][variant]['runtime_median_ns'] / calls]) * 1.15)
    ax.set_xticks(list(x))
    ax.set_xticklabels(names, fontsize=9)
    ax.set_ylabel('time per call (ns)', fontsize=9)
    ax.set_title(f'Kernel runtime with the test Runtime ({calls:,} calls per sample)',
                 fontsize=11, weight='bold')
    ax.legend(frameon=False, fontsize=8, ncol=3)
    style(ax)
    fig.savefig(output / 'runtime.svg', bbox_inches='tight')
    plt.close(fig)


def stages(final, output):
    keys = [('branch_chain', 1024), ('many_functions', 1024), ('loops', 128)]
    names = ['branch_chain 1024', 'many_functions 1024', 'loops 128']
    fields = [('frontend_median_us', 'frontend'), ('lowering_median_us', 'lowering'),
              ('optimization_median_us', 'optimization'), ('serialization_median_us', 'serialization'),
              ('manifest_median_us', 'manifest')]
    colors = ['#9ecae1', '#6baed6', '#2171b5', '#fdae6b', '#a1d99b']
    fig, ax = plt.subplots(figsize=(9.0, 4.0), constrained_layout=True)
    left = [0.0] * len(keys)
    for (field, label), color in zip(fields, colors):
        vals = []
        for workload, size in keys:
            case = next(c for c in cases(final, workload) if c['size'] == size)
            vals.append(case['profile'][field] / 1000.0)
        bars = ax.barh(names, vals, left=left, color=color, label=label)
        for bar, v, l in zip(bars, vals, left):
            if v >= 3:
                ax.text(l + v / 2, bar.get_y() + bar.get_height() / 2, f'{v:.1f}',
                        ha='center', va='center', fontsize=7)
        left = [a + b for a, b in zip(left, vals)]
    ax.set_xlabel('time (ms, in-process stage profile)', fontsize=9)
    ax.set_title('Where source-to-IR time goes after optimization', fontsize=11, weight='bold')
    ax.legend(frameon=False, fontsize=8, ncol=5, loc='upper center', bbox_to_anchor=(0.5, -0.18))
    style(ax)
    fig.savefig(output / 'stage-breakdown.svg', bbox_inches='tight')
    plt.close(fig)


def feature_scale(features, output):
    names = ['arrays', 'strings', 'classes', 'references', 'match',
             'async', 'generators', 'multi_module']
    colors = ['#4c78a8', '#f58518', '#54a24b', '#b279a2', '#e45756',
              '#72b7b2', '#eeca3b', '#9d755d']
    markers = ['o', 's', '^', 'D', 'v', 'P', 'X', '*']
    fig, axes = plt.subplots(1, 2, figsize=(12.0, 4.4), constrained_layout=True)
    for name, color, marker in zip(names, colors, markers):
        if name not in features.get('features', {}):
            continue
        cases = sorted(features['features'][name]['cases'], key=lambda c: c['size'])
        sizes = [c['size'] for c in cases]
        axes[0].plot(sizes, [c['nvc_ir_ms'] for c in cases], marker=marker,
                     color=color, linewidth=1.5, markersize=4, label=name)
        axes[1].plot(sizes, [c['nvc_ir']['bytes'] / 1e6 for c in cases], marker=marker,
                     color=color, linewidth=1.5, markersize=4, label=name)
    axes[0].set_xscale('log', base=2); axes[0].set_yscale('log')
    axes[1].set_xscale('log', base=2); axes[1].set_yscale('log')
    axes[0].set_title('Source-to-IR time (NVC only)', fontsize=11, weight='bold')
    axes[0].set_ylabel('time (ms, log)', fontsize=9)
    axes[1].set_title('Delivered IR size (NVC only)', fontsize=11, weight='bold')
    axes[1].set_ylabel('IR size (MB, log)', fontsize=9)
    for ax in axes:
        ax.set_xlabel('feature size / count', fontsize=9)
        style(ax)
    handles, labels = axes[0].get_legend_handles_labels()
    fig.legend(handles, labels, loc='lower center', bbox_to_anchor=(0.5, -0.10),
               ncol=4, frameon=False, fontsize=8)
    fig.suptitle('Nova-only feature scaling; no Clang/GCC comparison is implied',
                 fontsize=12, weight='bold', y=1.08)
    fig.savefig(output / 'feature-scale.svg', bbox_inches='tight')
    plt.close(fig)


def feature_runtime_chart(runtime, output):
    names = ['arrays', 'strings', 'classes', 'references', 'match']
    variants = ['nvc', 'clang', 'gcc']
    labels = {'nvc': 'NVC', 'clang': 'Clang -O2', 'gcc': 'GCC -O2'}
    colors = {'nvc': COLORS['nvc'], 'clang': COLORS['clang'], 'gcc': COLORS['gcc']}
    calls = runtime.get('calls_per_run', 20000)
    fig, ax = plt.subplots(figsize=(9.0, 4.2), constrained_layout=True)
    x = range(len(names))
    width = 0.26
    for i, variant in enumerate(variants):
        vals = []
        for name in names:
            case = next(c for c in runtime['cases'] if c['name'] == name)
            vals.append(case['variants'][variant]['runtime_median_ns'] / calls)
        positions = [p + (i - 1) * width for p in x]
        bars = ax.bar(positions, vals, width, label=labels[variant], color=colors[variant])
        for bar, v in zip(bars, vals):
            ax.text(bar.get_x() + bar.get_width() / 2, v * 1.04, f'{v:.1f}',
                    ha='center', va='bottom', fontsize=6)
    ax.set_yscale('log')
    ax.set_xticks(list(x))
    ax.set_xticklabels(names, fontsize=9)
    ax.set_ylabel('time per call (ns, log)', fontsize=9)
    ax.set_title(f'Feature kernel runtime with the test Runtime ({calls:,} calls/sample)',
                 fontsize=11, weight='bold')
    ax.legend(frameon=False, fontsize=8, ncol=3)
    style(ax)
    fig.savefig(output / 'feature-runtime.svg', bbox_inches='tight')
    plt.close(fig)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--baseline', required=True)
    parser.add_argument('--final', required=True)
    parser.add_argument('--opt0', required=True)
    parser.add_argument('--runtime', required=True)
    parser.add_argument('--features', help='optional feature_scale results.json')
    parser.add_argument('--feature-runtime', help='optional runtime_features results.json')
    parser.add_argument('--object-final', help='optional native-object opt2 results.json')
    parser.add_argument('--object-opt0', help='optional native-object opt0 results.json')
    parser.add_argument('--output', default='docs/benchmarks/figures')
    args = parser.parse_args()
    output = pathlib.Path(args.output)
    output.mkdir(parents=True, exist_ok=True)
    baseline, final = load(args.baseline), load(args.final)
    source_ir_scale(baseline, final, output)
    source_ir_ratio(final, output)
    object_compile(load(args.object_final or args.final), load(args.object_opt0 or args.opt0), output)
    runtime_chart(load(args.runtime), output)
    stages(final, output)
    if args.features:
        feature_scale(load(args.features), output)
    if args.feature_runtime:
        feature_runtime_chart(load(args.feature_runtime), output)
    print(f'wrote figures to {output}')


if __name__ == '__main__':
    main()
