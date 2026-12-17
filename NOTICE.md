# Third-party notices

- This project is based on the
  [exword-template](https://github.com/brain-hackers/exword-template)
  skeleton, which is licensed under GPL-2.0 because it is based on
  [Gnuboy EX](https://github.com/brijohn/gnuboy-ex).
  The bundled `src/libc/` subset comes from Gnuboy EX via that
  template; individual files retain their original copyright and
  license headers (GPL-2.0 / LGPL-2.1 / BSD-style, as noted in each
  file). The project as a whole is distributed under GPL-2.0;
  see `LICENSE`.
- `src/font16.h` contains 16x16 bitmap glyphs generated from
  Noto Sans CJK JP, Copyright 2010-2012 Google Corporation,
  licensed under the SIL Open Font License 1.1; see `OFL.txt`.
  The font data is a subset (ASCII, kana, punctuation and a small
  set of kanji) rasterized to 1bpp bitmaps.
- Building requires devkitSH4 and libdataplus (installed by
  devkitSH4); they are not included in this repository.
  See https://github.com/brijohn/libdataplus
- CASIO and EX-word are trademarks of Casio Computer Co., Ltd.
  This is an unofficial homebrew project, not affiliated with or
  endorsed by CASIO.
