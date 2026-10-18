# Nova 视觉识别规范

[项目首页](../../README.md) · [预览全部资产](index.html) · [资产清单](../../assets/brand/manifest.json)

Nova 是语言与品牌名称，NVC 是编译器项目及 `nvc` 命令。视觉标识采用用户提供的蓝色折带 N 与小写 nova，使用可编辑 SVG 路径重绘；它是参考图的几何重建，不是原始矢量文件，也不是像素级自动描摹。参考原图保存在 [reference/nova-original.png](../../assets/brand/reference/nova-original.png)。

## 标志版本

所有标志 SVG 均为透明背景，字标使用路径，不依赖字体、外链或位图。白色版本需要在深色背景上预览。

| 类型 | 彩色 | 黑色 | 白色 |
| --- | --- | --- | --- |
| 无文字图标 | [渐变](../../assets/brand/svg/nova-symbol-color.svg) / [平面三色](../../assets/brand/svg/nova-symbol-flat.svg) | [SVG](../../assets/brand/svg/nova-symbol-black.svg) | [SVG](../../assets/brand/svg/nova-symbol-white.svg) |
| 横向组合 | [SVG](../../assets/brand/svg/nova-lockup-horizontal-color.svg) | [SVG](../../assets/brand/svg/nova-lockup-horizontal-black.svg) | [SVG](../../assets/brand/svg/nova-lockup-horizontal-white.svg) |
| 纵向组合 | [SVG](../../assets/brand/svg/nova-lockup-stacked-color.svg) | [SVG](../../assets/brand/svg/nova-lockup-stacked-black.svg) | [SVG](../../assets/brand/svg/nova-lockup-stacked-white.svg) |
| 独立字标 | [SVG](../../assets/brand/svg/nova-wordmark-color.svg) | [SVG](../../assets/brand/svg/nova-wordmark-black.svg) | [SVG](../../assets/brand/svg/nova-wordmark-white.svg) |

另提供 [浅色 README 封面](../../assets/brand/svg/nova-readme-light.svg)、[深色 README 封面](../../assets/brand/svg/nova-readme-dark.svg)、1200 × 630 的[浅色分享封面](../../assets/brand/svg/nova-social-light.svg)和[深色分享封面](../../assets/brand/svg/nova-social-dark.svg)，以及 [favicon SVG](../../assets/brand/svg/nova-favicon.svg) / [多尺寸 ICO](../../assets/brand/favicon.ico)。共 18 个 SVG 母版。

PNG 存在 [assets/brand/png/](../../assets/brand/png/)，与 SVG 同名。额外提供 1024 px 图标、16 / 32 / 48 / 64 px favicon 和 180 px Apple Touch Icon。分享封面的 PNG 可用于不支持 SVG 的平台。源码母版以 SVG 为准，不反向编辑 PNG。

## 色彩与排版

| 名称 | 色值 | 用途 |
| --- | --- | --- |
| Nova Blue | `#1262FF` | 品牌重点、链接、交互强调 |
| Ribbon Blue | `#2580FF` | 折带亮面、标志渐变 |
| Nova Ink | `#10154D` | 浅底文字、深色字标 |
| Paper | `#F5F7FC` | 浅色画布 |
| Night | `#090E2B` | 深色画布 |

正文采用系统无衬线字体，代码采用系统等宽字体。标志字形为自有几何路径，不分发第三方字体。封面说明文字使用系统字体，跨平台细节可能不同；需要固定像素输出时使用随附 PNG。

蓝色渐变只用于品牌图形，不用浅蓝色承载小号正文。正文优先使用 Ink / 白色；不能只靠颜色表达开发状态、通过或失败。

## 留白与最小尺寸

- 图标周围的净空至少为图形宽度的 1/8；组合标志外侧净空至少为图标宽度的 1/8。导出画布已留出基础空间，排版时不要紧贴边缘。
- 透明底图标建议不小于 32 px，横向组合不小于 160 px 宽，纵向组合不小于 120 px 宽，独立字标不小于 96 px 宽。
- 16–32 px 场景使用专用深底 favicon，保持外轮廓可辨。深色背景优先使用白色图标和字标。
- 等比缩放，不拉伸、不倾斜、不旋转；不加描边、投影或新渐变。不改变折带遮挡顺序，不单独改变字母间距。
- 彩色组合用于白色、Paper 等浅色背景；黑白组合用于单色印刷。复杂照片背景需先提供足够干净的纯色承托区域。

## README 嵌入

根目录的 `README.md` 使用 GitHub 支持的 `<picture>` 根据用户主题选择本地封面，浅色版本是默认回退。图片保留替代文本，项目介绍、命令和状态仍以正文提供，不能只写在图内。

```html
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/brand/svg/nova-readme-dark.svg">
  <source media="(prefers-color-scheme: light)" srcset="assets/brand/svg/nova-readme-light.svg">
  <img alt="Nova — The Nova compiler" src="assets/brand/svg/nova-readme-light.svg" width="100%">
</picture>
```

## 预览与复现

直接用浏览器打开 `docs/brand/index.html`，可查看全部版本、透明底、深底与小尺寸效果。预览页完全本地运行，无第三方脚本、外链字体、分析追踪或网络依赖。

在仓库根目录重新生成矢量资产与预览页：

```sh
python3 tools/brand/generate.py
```

可选 PNG / ICO 导出使用 Node.js 与设计工具 `sharp`：

```sh
node tools/brand/export.cjs
```

`sharp` 由使用者的设计环境提供；此步骤不属于编译器构建，也不新增 CMake、C++ 或 LLVM 依赖。SVG 生成仅需 Python 标准库。重新导出后应核对深浅背景、透明通道、16 px 图标及 README 图片链接。

## 许可与来源

项目原创内容与本次重绘的矢量资产采用 [Apache License 2.0](../../LICENSE)，归属说明见 [NOTICE](../../NOTICE)。第三方材料继续适用其原有许可证。参考图保留用于设计比对，不借此声称取得第三方权利。名称和标志的使用不表示项目背书，也不额外授予商标权。
