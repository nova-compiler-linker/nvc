#!/usr/bin/env python3
"""Rebuild Nova's self-contained SVG assets using Python's standard library.

The logo is a geometric vector reconstruction of the supplied reference.
No fonts, traced bitmaps, network requests, or compiler dependencies are needed.
"""
from html import escape
from pathlib import Path
import json

ROOT = Path(__file__).resolve().parents[2]
SVG = ROOT / 'assets/brand/svg'
INK, BLUE, PAPER = '#10154D', '#1262FF', '#F5F7FC'

# Three overlapping ribbons, in reference-relative coordinates (409 x 346).
LEFT = 'M0 57C0 24 27 0 62 0C78 0 91 5 104 15L126 33V268C126 285 120 295 105 304L35 342C17 352 0 342 0 322Z'
RIGHT = 'M283 153V81C283 62 292 48 309 38L374 3C392-7 409 2 409 23V294C409 322 395 339 374 343L283 260Z'
RIBBON = 'M0 57C0 24 27 0 62 0C78 0 91 5 104 15L386 233C401 245 409 258 409 277V294C409 326 387 345 357 345C338 345 321 339 306 327L24 112C8 100 0 84 0 65Z'
# Custom outlined lowercase lettering; no font software is distributed.
N = 'M0 0H30V17C41 4 55-4 73-4C109-4 130 21 130 60V128H100V63C100 39 87 25 66 25C44 25 30 41 30 65V128H0Z'
O = 'M226-4C265-4 295 25 295 63C295 102 265 131 226 131C187 131 157 102 157 63C157 25 187-4 226-4ZM226 25C204 25 187 41 187 63C187 85 204 102 226 102C248 102 265 85 265 63C265 41 248 25 226 25Z'
V = 'M305 0H339L375 88L411 0H445L390 128H360Z'
A = 'M595 0V128H565V111C553 124 539 131 520 131C484 131 455 102 455 63C455 25 484-4 520-4C539-4 553 3 565 16V0ZM525 25C502 25 485 42 485 63C485 85 502 102 525 102C548 102 565 85 565 63C565 42 548 25 525 25Z'


def mark(mode='color'):
    colors = {'color': ('url(#left)', 'url(#right)', 'url(#ribbon)'),
              'flat': ('#0750DE', '#003BC9', '#2580FF'),
              'black': ('#000000',) * 3, 'white': ('#FFFFFF',) * 3}[mode]
    return ''.join(f'<path fill="{fill}" d="{path}"/>' for fill, path in zip(colors, (LEFT, RIGHT, RIBBON)))


def word(color=INK):
    return f'<g fill="{color}" fill-rule="evenodd">' + ''.join(f'<path d="{p}"/>' for p in (N, O, V, A)) + '</g>'


def group(body, x, y, scale=1):
    return f'<g transform="translate({x} {y}) scale({scale})">{body}</g>'


def text(x, y, content, size=16, fill=INK, extra=''):
    return f'<text x="{x}" y="{y}" font-family="system-ui,-apple-system,BlinkMacSystemFont,Segoe UI,sans-serif" font-size="{size}" fill="{fill}" {extra}>{escape(content)}</text>'


def svg(width, height, title, body):
    return f'''<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" viewBox="0 0 {width} {height}" role="img" aria-labelledby="title desc">
<title id="title">{escape(title)}</title>
<desc id="desc">Nova compiler visual identity. Original vector paths; Apache-2.0. See docs/brand/README.md.</desc>
<defs>
<linearGradient id="left" x1="0" y1="0" x2="1" y2="1"><stop stop-color="#0750FF"/><stop offset="1" stop-color="#0C60F1"/></linearGradient>
<linearGradient id="right" x1="0" y1="0" x2="1" y2="1"><stop stop-color="#004AF0"/><stop offset="1" stop-color="#003BD2"/></linearGradient>
<linearGradient id="ribbon" x1="0" y1="0" x2="1" y2="1"><stop stop-color="#2580FF"/><stop offset=".5" stop-color="#227BFA"/><stop offset="1" stop-color="#1979FF"/></linearGradient>
</defs>
{body}
</svg>
'''


def generate():
    SVG.mkdir(parents=True, exist_ok=True)
    assets = []

    def save(name, width, height, body, purpose, background='transparent'):
        filename = f'nova-{name}.svg'
        (SVG / filename).write_text(svg(width, height, f'Nova — {name}', body), encoding='utf-8')
        assets.append(dict(file=f'svg/{filename}', width=width, height=height,
                           background=background, purpose=purpose))

    for mode in ('color', 'flat', 'black', 'white'):
        save(f'symbol-{mode}', 512, 512, group(mark(mode), 51.5, 83.5), f'无文字图标 / {mode}')
    for mode in ('color', 'black', 'white'):
        color = {'color': INK, 'black': '#000000', 'white': '#FFFFFF'}[mode]
        save(f'wordmark-{mode}', 659, 199, group(word(color), 32, 36), f'独立字标 / {mode}')
        save(f'lockup-stacked-{mode}', 723, 700,
             group(mark(mode), 157, 65) + group(word(color), 64, 510), f'纵向组合 / {mode}')
        save(f'lockup-horizontal-{mode}', 1040, 360,
             group(mark(mode), 45, 42, .8) + group(word(color), 420, 119, .95), f'横向组合 / {mode}')

    for dark in (False, True):
        theme = 'dark' if dark else 'light'
        bg, fg, muted, line = ('#090E2B', '#FFFFFF', '#AFBBDD', '#273357') if dark else ('#F5F7FC', INK, '#526080', '#DCE3F2')
        body = f'<rect width="1440" height="520" rx="24" fill="{bg}"/>'
        # Quiet registration grid, clipped by the panel edge.
        body += ''.join(f'<path d="M{x} 0V520" stroke="{line}" opacity=".35"/>' for x in range(80, 1440, 80))
        body += text(72, 66, 'NOVA / COMPILER', 14, muted, 'letter-spacing="3"')
        body += group(word(fg), 72, 155, .91)
        body += text(75, 353, 'The Nova compiler.', 30, fg)
        body += text(75, 393, 'C++17  /  Custom IR  /  LLVM 18 backend', 18, muted)
        body += f'<path d="M75 443H625" stroke="{line}"/>'
        body += text(75, 475, 'ACTIVE DEVELOPMENT', 12, muted, 'letter-spacing="2"')
        body += text(625, 475, 'APACHE 2.0', 12, muted, 'text-anchor="end" letter-spacing="2"')
        body += group(mark(), 930, 100, .92)
        save(f'readme-{theme}', 1440, 520, body, f'README {theme} 封面', bg)
        body = f'<rect width="1200" height="630" fill="{bg}"/>'
        body += text(64, 64, 'NOVA / NVC', 14, muted, 'letter-spacing="3"')
        body += group(word(fg), 64, 199, .86)
        body += text(66, 391, 'The Nova compiler.', 30, fg)
        body += text(66, 438, 'C++17 · Custom IR · LLVM 18 backend', 18, muted)
        body += f'<path d="M64 534H1136" stroke="{line}"/>'
        body += text(64, 578, 'ACTIVE DEVELOPMENT', 12, muted, 'letter-spacing="2"')
        body += text(1136, 578, 'APACHE 2.0', 12, muted, 'text-anchor="end" letter-spacing="2"')
        body += group(mark(), 759, 163, .88)
        save(f'social-{theme}', 1200, 630, body, f'社交分享 / {theme}', bg)

    save('favicon', 64, 64, '<rect width="64" height="64" rx="14" fill="#10154D"/>' + group(mark(), 10, 13.4, .1075), '小尺寸应用图标', INK)
    (ROOT / 'assets/brand/manifest.json').write_text(json.dumps({
        'brand': 'Nova', 'project': 'NVC', 'license': 'Apache-2.0',
        'source': 'reference/nova-original.png', 'assets': assets,
        'palette': {'ink': INK, 'blue': BLUE, 'ribbon': '#2580FF', 'paper': PAPER, 'night': '#090E2B'},
    }, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')

    cards = ''
    for asset in assets:
        filename = asset['file']
        dark = 'white' in filename or 'dark' in filename
        cards += f'''<article><div class="sample {'night' if dark else ''}"><img src="../../assets/brand/{filename}" alt="{escape(asset['purpose'])}" loading="lazy"></div><div class="caption"><strong>{escape(asset['purpose'])}</strong><a href="../../assets/brand/{filename}" download>SVG ↗</a></div><code>{filename.split('/')[-1]}</code></article>'''
    page = '''<!doctype html><html lang="zh-CN"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Nova — Visual identity</title><link rel="icon" href="../../assets/brand/svg/nova-favicon.svg"><style>
*{box-sizing:border-box}body{margin:0;background:#f5f7fc;color:#10154d;font:16px/1.65 system-ui,-apple-system,BlinkMacSystemFont,"Segoe UI",sans-serif}header,main,footer{max-width:1248px;margin:auto;padding:40px 36px}nav{display:flex;justify-content:space-between;align-items:center;gap:20px}nav img{width:150px;height:52px}a{color:#1253d9;text-underline-offset:4px}.eyebrow{font-size:12px;letter-spacing:3px;color:#526080}h1{font-size:clamp(36px,6vw,72px);line-height:1.12;letter-spacing:-2px;margin:48px 0 20px}h2{font-size:25px;margin:0 0 24px}.intro{max-width:700px;color:#526080}section{margin-bottom:60px}.swatches{display:grid;grid-template-columns:repeat(5,1fr);gap:16px}.swatch{height:110px;border-radius:12px;padding:16px;display:flex;align-items:end;font-size:13px}.grid{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:24px}article{background:white;border:1px solid #dce3f2;border-radius:16px;overflow:hidden}.sample{height:245px;padding:34px;display:flex;align-items:center;justify-content:center;background-color:#fff;background-image:linear-gradient(45deg,#f5f7fc 25%,transparent 25%),linear-gradient(-45deg,#f5f7fc 25%,transparent 25%),linear-gradient(45deg,transparent 75%,#f5f7fc 75%),linear-gradient(-45deg,transparent 75%,#f5f7fc 75%);background-size:20px 20px;background-position:0 0,0 10px,10px -10px,-10px 0}.sample.night{background:#090e2b}.sample img{display:block;max-width:100%;max-height:100%;object-fit:contain}.caption{display:flex;justify-content:space-between;gap:10px;padding:18px 20px 4px;font-size:14px}code{display:block;padding:0 20px 20px;color:#526080;font-size:11px;overflow-wrap:anywhere}.rules{background:white;border:1px solid #dce3f2;border-radius:16px;padding:28px}.sizes{display:flex;align-items:center;gap:32px;padding:20px 0}.sizes figure{margin:0;text-align:center}.sizes figcaption{font-size:12px;color:#526080}footer{border-top:1px solid #dce3f2;color:#526080;font-size:13px}@media(max-width:850px){.grid{grid-template-columns:repeat(2,minmax(0,1fr))}.swatches{grid-template-columns:repeat(3,1fr)}}@media(max-width:560px){header,main,footer{padding:28px 20px}.grid{grid-template-columns:1fr}.swatches{grid-template-columns:repeat(2,1fr)}nav{font-size:12px}h1{letter-spacing:-1px}}
</style><header><nav><img src="../../assets/brand/svg/nova-lockup-horizontal-color.svg" alt="Nova"><a href="README.md">使用规范 ↗</a></nav><p class="eyebrow">NOVA / VISUAL IDENTITY / 01</p><h1>一个标志。<br>每一种清晰的表达。</h1><p class="intro">保留蓝色折带 N 与小写 nova 的识别特征。矢量路径字标、透明底图标、单色组合与浅深色封面，共用同一套几何源文件。</p></header><main><section><h2>01 / 品牌色</h2><div class="swatches">'''
    for label, color, fg in [('Nova Blue', BLUE, '#fff'), ('Ribbon Blue', '#2580FF', '#fff'), ('Nova Ink', INK, '#fff'), ('Paper', PAPER, INK), ('Night', '#090E2B', '#fff')]:
        page += f'<div class="swatch" style="background:{color};color:{fg};border:1px solid #dce3f2">{label}<br>{color}</div>'
    page += '</div></section><section><h2>02 / 标志与应用</h2><div class="grid">' + cards + '</div></section>'
    page += '''<section><h2>03 / 小尺寸检查</h2><div class="rules"><p>16–32 px 使用专用深底图标；更大的展示可使用透明底标志。</p><div class="sizes">'''
    for size in (16, 24, 32, 48, 64):
        page += f'<figure><img width="{size}" height="{size}" src="../../assets/brand/svg/nova-favicon.svg" alt="Nova {size} px"><figcaption>{size} px</figcaption></figure>'
    page += '</div></div></section><section><h2>04 / 使用原则</h2><div class="rules"><p>保留比例与留白；浅底用彩色或黑色，深底用白色。不要添加描边、阴影或旋转。标志字形均为路径，不依赖本机字体。</p><p>SVG 为编辑母版，PNG 为导出副本。名称与标志的使用不表示官方背书。完整规格与复现方式见使用规范。</p></div></section></main><footer>Nova / NVC · Apache License 2.0 · <a href="../../README.md">项目首页</a></footer></html>\n'
    (ROOT / 'docs/brand/index.html').write_text(page, encoding='utf-8')
    print(f'Generated {len(assets)} SVG assets, manifest, and preview gallery.')


if __name__ == '__main__':
    generate()
