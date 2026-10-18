#!/usr/bin/env python3
"""Check project-owned navigation and shipped visual assets (stdlib only)."""
import json
from pathlib import Path
import re
import struct
from urllib.parse import unquote, urlsplit
import xml.etree.ElementTree as ET

root = Path(__file__).resolve().parents[2]
brand = root / 'assets' / 'brand'
manifest = json.loads((brand / 'manifest.json').read_text(encoding='utf-8'))
assert (brand / manifest['source']).is_file(), 'missing visual source'
for item in manifest['assets']:
    path = brand / item['file']
    assert path.is_file(), f'missing asset: {path}'
    svg = ET.parse(path).getroot()
    assert int(svg.attrib['width']) == item['width'] and int(svg.attrib['height']) == item['height'], path
    assert not any(node.tag.rsplit('}', 1)[-1] in ['script', 'image'] for node in svg.iter()), path
    png = brand / 'png' / (path.stem + '.png')
    header = png.read_bytes()[:24]
    assert header[:8] == b'\x89PNG\r\n\x1a\n', png
    assert struct.unpack('>II', header[16:24]) == (item['width'], item['height']), png
files = [root / 'README.md', *sorted((root / 'docs').rglob('*.md')), root / 'docs/brand/index.html']
checked = 0
for path in files:
    # Language specifications contain original, non-project references.
    if path.is_relative_to(root / 'docs/spec'):
        continue
    text = path.read_text(encoding='utf-8')
    text = re.sub(r'```.*?```', '', text, flags=re.S)
    urls = re.findall(r'\]\(([^)\s]+)(?:\s+[^)]*)?\)', text)
    urls += re.findall(r'(?:href|src)=[\'"]([^\'"]+)[\'"]', text)
    urls += [part.strip().split()[0] for field in re.findall(r'srcset=[\'"]([^\'"]+)[\'"]', text) for part in field.split(',')]
    for url in urls:
        parsed = urlsplit(url.strip('<>'))
        if parsed.scheme or parsed.netloc or not parsed.path or parsed.path.startswith('/'):
            continue
        destination = path.parent / unquote(parsed.path)
        assert destination.exists(), f'{path.relative_to(root)}: missing local link {url}'
        checked += 1
print(f'Validated {len(manifest["assets"])} SVG/PNG pairs and {checked} project links')
