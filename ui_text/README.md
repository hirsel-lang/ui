# Static text for a GPU

`ui_text.sdf.build` bakes local TrueType faces into one single-channel texture. It uses the same parser, outlines and OpenType shaper as text layout. The package needs only the Hirsel standard library.

```hirsel
let fonts: List[Bytes] = [take regular, take bold]
let atlas = ui_text.sdf.build(take fonts, ui_text.sdf.Options(
    codepoints: [32, 48, 49, 65, 86],
    atlas_width: 256,
    em_px: 48,
    spread: 12,
    oversample: 8,
    min_ink_gap_em: 0.03,
    tabular_digits: true,
))?
```

Upload `atlas.r8` as linear R8 UNORM, row-major with the origin at the top left. The edge is at 0.5. Positive distances are inside. Multiply the normalized sample minus 0.5 by `atlas.spread` for signed distance in atlas texels.

Faces follow input order. Each glyph has a Unicode scalar, a shaped glyph ID and a `tile` rectangle in texels. Divide its corners by `atlas.width` and `atlas.height` for UV coordinates. At a requested pixel size, scale tile dimensions and bearings by `size / atlas.em_px`. With y increasing down, draw at `(pen_x + left * scale, baseline_y - top * scale)`. A zero-area glyph still advances the pen.

Advances, pair deltas, cap and x heights, and line metrics are in em. Descent is signed. Advance the pen by `size * (advance_em + delta_em)` where a missing pair contributes zero. The kerning list is ordered by left then right scalar. A negative adjustment is limited by the nearest shared ink row, without increasing the font's unkerned spacing.

Use a sorted, unique repertoire for static left-to-right labels. Each scalar must shape to one available glyph. The Latin plan enables `tnum` when requested and the baker checks uniform ASCII digit advances. Pairs forming ligatures have no kerning entry. Baking checks every ordered pair, so keep the repertoire focused. For full contextual or bidirectional runs use `ui_text.text` layout. To opt in to tabular figures for a custom run, use `ui_text.shaper.plan_with_digits` with the font's layout, script, direction and tabular flag.

## Editing rich paragraphs

Keep the spans that produced a layout with that layout and use the same font registry for its lifetime. Give `relayout_rich_text` the complete new spans in document order. It updates both the layout and the retained spans, including when it needs a fresh layout.

```hirsel
let mut previous = take initial_spans
let mut layout = ui_text.text.layout_rich_text(mut fonts, previous, width, spacing)
ui_text.text.relayout_rich_text(mut fonts, mut layout, mut previous, take edited_spans, width, spacing)
```

A single paragraph of printable ASCII can reuse glyphs at both ends when the bytes, font, pixel size and brush agree. Every selected face and registered fallback must be free of pair adjustments, OpenType substitution and positioning, and legacy kerning. This includes independent vector and TrueType faces. A changed registry, contextual shaping, hard breaks, soft hyphens, bidirectional text and other Unicode input use full layout.

The edit shapes only the changed middle. Independent vector faces without registered fallbacks can write glyphs directly into the retained buffer. If every advance fits on one line, this also skips joining the spans and finding possible breaks. TrueType faces and fallback chains use the regular shaper. When wrapping is needed, a word can shift every following line, so the library recomputes breaks over the complete paragraph. The pass is linear in paragraph length, assigns fresh line identities and regenerates decorations. Retaining spans costs a copy of the input, and growing the glyph buffer may move it.
