# Third-Party Notices

This package (`hirsel.ai/ui_text`) is licensed under the MIT license and
incorporates shaping tables, character tables, and code adapted from the
following third-party software and data.

## HarfBuzz 8.3.0

- **Upstream:** https://github.com/harfbuzz/harfbuzz/tree/894a1f72ee93a1fd8dc1d9218cb3fd8f048be29a (`894a1f72ee93a1fd8dc1d9218cb3fd8f048be29a`, release `8.3.0`)
- **Files:** `indic.hirsel`, `otl.hirsel`, `shapedata.hirsel`, `universal.hirsel`, `shaper.hirsel`
- **Changes:** Ported OpenType shaping tables and state machines to Hirsel.
- **License:** Old MIT (`MIT-Modern-Variant`) and MIT (Microsoft Universal Shaping Engine categories). See the complete verbatim upstream license in [`HarfBuzz-LICENSE.txt`](HarfBuzz-LICENSE.txt).

## Unicode Character Database 17.0.0

- **Upstream:** https://www.unicode.org/Public/17.0.0/ucd/ (Unicode Consortium UCD 17.0.0)
- **Files:** `ucd.hirsel`
- **Changes:** Generated lookup tables derived from UCD 17.0.0 data files.
- **License:** Unicode-3.0. See the complete verbatim license in [`Unicode-LICENSE.txt`](Unicode-LICENSE.txt).

## Rune (`anomalyco/rune`)

- **Upstream:** https://github.com/anomalyco/rune/tree/1d6ebfb311180ac2d591df58555df4571419e1d6 (`1d6ebfb311180ac2d591df58555df4571419e1d6`)
- **Files:** `smoothing.hirsel`
- **Changes:** Ported text smoothing logic from Rune to Hirsel.
- **License:** MIT. See the complete verbatim upstream license in [`Rune-LICENSE.txt`](Rune-LICENSE.txt).
