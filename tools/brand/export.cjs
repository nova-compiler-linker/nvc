#!/usr/bin/env node
// Optional design-tool export. `sharp` is not a compiler/build dependency.
const fs = require('node:fs/promises');
const path = require('node:path');
const sharp = require('sharp');
const root = path.resolve(__dirname, '../..');

async function main() {
  const manifest = JSON.parse(await fs.readFile(path.join(root, 'assets/brand/manifest.json'), 'utf8'));
  const out = path.join(root, 'assets/brand/png');
  await fs.mkdir(out, { recursive: true });
  for (const asset of manifest.assets) {
    const source = path.join(root, 'assets/brand', asset.file);
    const name = path.basename(asset.file, '.svg');
    await sharp(source).png().toFile(path.join(out, `${name}.png`));
    if (name.startsWith('nova-symbol-')) {
      await sharp(source).resize(1024, 1024).png().toFile(path.join(out, `${name}-1024.png`));
    }
    if (name === 'nova-favicon') {
      const images = [];
      for (const size of [16, 32, 48, 64]) {
        const png = await sharp(source).resize(size, size).png().toBuffer();
        await fs.writeFile(path.join(out, `nova-favicon-${size}.png`), png);
        images.push({ size, png });
      }
      await sharp(source).resize(180, 180).png().toFile(path.join(out, 'nova-apple-touch-icon.png'));
      // Windows ICO directory with PNG-encoded images, no additional encoder.
      const header = Buffer.alloc(6 + images.length * 16);
      header.writeUInt16LE(1, 2);
      header.writeUInt16LE(images.length, 4);
      let offset = header.length;
      images.forEach(({ size, png }, i) => {
        const pos = 6 + i * 16;
        header[pos] = header[pos + 1] = size;
        header.writeUInt16LE(1, pos + 4);
        header.writeUInt16LE(32, pos + 6);
        header.writeUInt32LE(png.length, pos + 8);
        header.writeUInt32LE(offset, pos + 12);
        offset += png.length;
      });
      await fs.writeFile(path.join(root, 'assets/brand/favicon.ico'), Buffer.concat([header, ...images.map(i => i.png)]));
    }
  }
  console.log(`Exported PNG assets and multi-resolution favicon from ${manifest.assets.length} SVG masters.`);
}
main().catch(error => { console.error(error); process.exitCode = 1; });
