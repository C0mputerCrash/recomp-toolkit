# Liberation Serif 2.1.5

Liberation Serif as released by the Liberation Fonts project
(https://github.com/liberationfonts/liberation-fonts) under the SIL Open Font
License, Version 1.1 (see `LICENSE`). Liberation is a trademark of Red Hat,
Inc.

The files are unmodified:

| File | SHA-256 |
| --- | --- |
| `LiberationSerif-Regular.ttf` | `058ea80864aef09a23f45cbec2bb5400bc3dfbdea01c3f10538a21fcb497fb74` |
| `LiberationSerif-Bold.ttf` | `d754ba427cfe0bca54ae052384baa8f842da5bd6550ad4da024ac441e7a7d5ce` |

Its glyphs have the advance widths of Times New Roman, so a layout made for
that face keeps its line breaks. The runtime's GDI draws the Times faces with
it when a program did not register them (`runtime/gdi32_truetype.cpp`); before,
such text fell back to 8x16 bitmap cells without accented letters.
