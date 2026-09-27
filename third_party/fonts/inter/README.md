# Inter (UI font)

Source: https://github.com/rsms/inter/releases/download/v4.1/Inter-4.1.zip
(official "Inter-4.1.zip" release asset, tag v4.1)

Release zip sha256: `9883fdd4a49d4fb66bd8177ba6625ef9a64aa45899767dde3d36aa425756b11e`

Static TTFs used here were extracted from `extras/ttf/` inside that zip
(the top-level of the release only ships the variable font; the static
weights live under `extras/ttf/`):

| file                  | sha256                                                            |
|-----------------------|--------------------------------------------------------------------|
| Inter-Regular.ttf     | 40d692fce188e4471e2b3cba937be967878f631ad3ebbbdcd587687c7ebe0c82 |
| Inter-Medium.ttf      | 97ad806f526e41546d46365bb3a393145f75b7b1568913db74549ad8b8dba872 |
| Inter-SemiBold.ttf    | 78a843fade9d4612a5567302fb595b56976eb5fcebf4fea5a5912d638bafcde3 |
| Inter-Bold.ttf        | 288316099b1e0a47a4716d159098005eef7c0066921f34e3200393dbdb01947f |
| LICENSE.txt           | 262481e844521b326f5ecd053e59b98c8b2da78c8ee1bdbb6e8174305e54935a |

## License

SIL Open Font License 1.1 (OFL) — see `LICENSE.txt` in this directory
(copied verbatim from the release zip). Free to embed, modify and
redistribute, including inside binary/firmware images, provided the
license text is retained and the font is not sold by itself.

## Use in Monis

`scripts/gen_fonts.py` rasterizes these TTFs at build time into
anti-aliased 8-bit coverage bitmaps (`font_ui`, `font_ui_bold`,
`font_title`, `font_large`) baked into `build/gen/fonts.c`; the kernel
never parses TrueType itself (no FPU/SSE, no FreeType in-kernel).
`font_mono` keeps using DejaVu Sans Mono (`third_party/fonts/dejavu/`)
since Inter has no monospace face.
