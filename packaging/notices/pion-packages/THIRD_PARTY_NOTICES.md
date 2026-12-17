# Third-Party Notices

This repository (`AFK-surf/pion-packages`) is licensed under the MIT License (see `LICENSE`),
except where third-party data tables, test suites, or ported algorithms are noted below.
For all MIT-licensed upstream components listed below, the full MIT License text is provided
in the root [`LICENSE`](LICENSE) file. For Apache-2.0 components, the full Apache License 2.0
text is provided in [`LICENSES/Apache-2.0.txt`](LICENSES/Apache-2.0.txt).

---

## Important Notice: CC BY-SA 4.0 Test Data (Markdown Specification Examples)

> **CC BY-SA 4.0** — The following **test-only** files contain specification examples adapted from
> the CommonMark 0.31.2 Specification (© John MacFarlane) and the GitHub Flavored Markdown (GFM)
> Specification (© GitHub, Inc.), licensed under the Creative Commons Attribution-ShareAlike 4.0
> International License (<https://creativecommons.org/licenses/by-sa/4.0/>):
>
> - `packages/markdown/spec_part1_test.pion`
> - `packages/markdown/spec_part2_test.pion`
> - `packages/markdown/spec_part3_test.pion`
> - `packages/markdown/spec_part4_test.pion`
> - `packages/markdown/gfm_test.pion` (`gfm_table_*`, `gfm_strikethrough_*`, `gfm_tasklist_*`, and
>   `gfm_autolink_*` tests: © GitHub, Inc., CC BY-SA 4.0; `smart_punct_test_*` 16 tests: original
>   test data from `commonmark/cmark` `test/smart_punct.txt`, Copyright (c) 2014, John MacFarlane,
>   BSD-2-Clause, transcribed via `pulldown-cmark/pulldown-cmark` `tests/suite/smart_punct.rs`,
>   © Google Inc., MIT)
>
> These files are **test data only** and are **not compiled into library artifacts**; they do not
> affect the MIT license of the `markdown` library code (`packages/markdown/src/`).

---

## Third-Party Components, Data Tables, and Test Suites

### infer (`packages/mime/infer_test.pion` and structured sniffing benchmarks)

- **Upstream**: [bojand/infer v0.22.0](https://github.com/bojand/infer/tree/v0.22.0)
- **Copyright**: Copyright (c) 2019 Bojan
- **License**: MIT (full text in `LICENSE`)
- The tests include short signature and container-header excerpts. The benchmark downloads the pinned upstream samples.

### image-rs/image (BMP and ICO fixtures, resize reference outputs)

- **Upstream** [image-rs/image 0.25.10](https://github.com/image-rs/image/tree/76e57184f22772dad1138e96954e57945406b15e), published under MIT OR Apache-2.0. The MIT option is used here for upstream contributions.
- **Fixtures** `packages/bmp/tests/` and `packages/ico/tests/` use the upstream integration fixtures. The V4/V5 BMP examples are shortened to two rows for the fixture budget. The upstream files also include generated [BMP Suite](https://entropymine.com/jason/bmpsuite/) images from Jason Summers, whose generated images are released into the public domain.
- **Reference outputs** `packages/image_resize/tests/` contains RGBA8 outputs generated with `image::imageops::resize` 0.25.10. The Rust benchmark dependency is test-only.

### Brotli (`packages/brotli/src/tables.pion`)
- **Upstream**: `google/brotli` (<https://github.com/google/brotli>)
- **Copyright**: Copyright (c) 2009, 2010, 2013-2016 by the Brotli Authors
- **License**: MIT (full text in `LICENSE`)

### pulldown-cmark (`packages/markdown/src/entities.pion`, `packages/markdown/gfm_test.pion` `smart_punct_test_*`, `packages/markdown/pulldown_math_test.pion`, and parser/entity references)
- **Upstream**: `pulldown-cmark/pulldown-cmark` (<https://github.com/pulldown-cmark/pulldown-cmark>)
- **Copyright**: Copyright 2015 Google Inc. / pulldown-cmark contributors
- **License**: MIT (full text in `LICENSE`)

### commonmark/cmark (`packages/markdown/gfm_test.pion` `smart_punct_test_*` test data)
- **Upstream**: `commonmark/cmark` (`test/smart_punct.txt`, <https://github.com/commonmark/cmark>)
- **Copyright**: Copyright (c) 2014, John MacFarlane
- **License**: BSD-2-Clause:

```text
Copyright (c) 2014, John MacFarlane

All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

    * Redistributions of source code must retain the above copyright
      notice, this list of conditions and the following disclaimer.

    * Redistributions in binary form must reproduce the above
      copyright notice, this list of conditions and the following
      disclaimer in the documentation and/or other materials provided
      with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

### KaTeX (`packages/texmath/`)
- **Files**:
  - `packages/texmath/src/symbols.pion`
  - `packages/texmath/src/metrics_data.pion`
  - `packages/texmath/src/parser.pion`
  - `packages/texmath/src/lexer.pion`
  - `packages/texmath/src/macros.pion`
  - `packages/texmath/src/mathml.pion`
  - `packages/texmath/src/layout.pion`
  - `packages/texmath/audit/corpus_katex_screenshotter.txt`
- **Upstream**: `KaTeX/KaTeX` (<https://github.com/KaTeX/KaTeX>)
- **Copyright**: Copyright (c) 2013-2020 Khan Academy and other contributors
- **License**: MIT (full text in `LICENSE`)

### KaTeX TrueType fonts (`packages/katex_fonts`)

- **Upstream** [KaTeX/katex-fonts `0.0.4`](https://github.com/KaTeX/katex-fonts/tree/56e79c93c88c9054b017cc92e496b383e0bf82d7/fonts), commit `56e79c93c88c9054b017cc92e496b383e0bf82d7`, `fonts/*.ttf`.
- **Copyright** Copyright (c) 2009-2010 Design Science, Inc. and Copyright (c) 2014-2018 Khan Academy.
- **License** SIL Open Font License 1.1 ([full text](LICENSES/KaTeX-OFL-1.1.txt), also included in the [package](packages/katex_fonts/LICENSE)).
- **Redistribution** The 20 TTFs are unmodified and total 643,384 bytes.

Reserved Font Names recorded in the upstream SFNT name tables

`KaTeX_AMS`,
`KaTeX_Caligraphic`,
`KaTeX_Fraktur`,
`KaTeX_Main`,
`KaTeX_Math`,
`KaTeX_SansSerif`,
`KaTeX_Script`,
`KaTeX_Size1`,
`KaTeX_Size2`,
`KaTeX_Size3`,
`KaTeX_Size4`,
`KaTeX_Typewriter`.

| Upstream filename | SHA-256 |
| --- | --- |
| `KaTeX_AMS-Regular.ttf` | `479c8788e05d188c708214c72d2b1d03a0834b035cf621fd26ecc2a048e97d9b` |
| `KaTeX_Caligraphic-Bold.ttf` | `697b1c9f6e11e42800664b58d06173e96548f87ad8b96a37cb01fa4b897dff9b` |
| `KaTeX_Caligraphic-Regular.ttf` | `b40a2796e46b2f558dcb5158bc76ffd7d5a7cbe35c0662a7599c9e1a88ae4e3c` |
| `KaTeX_Fraktur-Bold.ttf` | `f7184e0f0eb9ebd69d81acbd01bbd2519b82f4a4701530d40e47154680d07a02` |
| `KaTeX_Fraktur-Regular.ttf` | `ae44802f0b88aca9a5b0150990c7dbd2c51bcf725da05cfb71f878c476017711` |
| `KaTeX_Main-Bold.ttf` | `deba64bdc3911c01e7bee8c1c9c736d3f5859eaea0d91d5a793a140b21d6b1c6` |
| `KaTeX_Main-BoldItalic.ttf` | `a70a4daf27a074dbc86ca6b186306b852792929da734394fbc62ad3b788aefe5` |
| `KaTeX_Main-Italic.ttf` | `06af0fba8798a625f89e5c605569a3a44828e2677fa9481fe06205d2062c7ba9` |
| `KaTeX_Main-Regular.ttf` | `eab76eab40c7dd342bc38c05d008b96a3a603f6c0bf635701ed1c6b2f0c12fcd` |
| `KaTeX_Math-BoldItalic.ttf` | `23d872b2185ce3c530e32c25bbad141de622dcc3171e939f33b2b1b55086396e` |
| `KaTeX_Math-Italic.ttf` | `517b4b11866ae3d18e74168ebb179f88cb56668de40ea1e23fff0a61f78ef04a` |
| `KaTeX_SansSerif-Bold.ttf` | `e818e3cd8065e949ca547607045e1cca24912d02f1b44d3efcac67ba6320f619` |
| `KaTeX_SansSerif-Italic.ttf` | `60b247213ad93691bcdb19438cb0b67c7ea2fb4b3a72e82078beb791dd2b941a` |
| `KaTeX_SansSerif-Regular.ttf` | `081f08cf7e0a8a68cdbb29977fb0bb10a1dc71f7ae9b53648f79e98532ee26fe` |
| `KaTeX_Script-Regular.ttf` | `cc796f5fea153a7134e5050fad1bcccadee89d52ace60d498f6fc1f1e069032e` |
| `KaTeX_Size1-Regular.ttf` | `5293e7e9ac564ccd10deceec3a4cf3fa0754d3ce53ba3a4af21ae215686af001` |
| `KaTeX_Size2-Regular.ttf` | `48c988b76e6f36614ca627c3c1ff550fa02da781a97364475374b5c02912f2a2` |
| `KaTeX_Size3-Regular.ttf` | `230588b650d4d4d4e47127f7d6d6a0f88ae73dabc10948928eb20ea850f26ad9` |
| `KaTeX_Size4-Regular.ttf` | `114d46ba510a4d816884afcd2b98a4d6cebd5ea7afdeb6f849fe5abf9b727ee9` |
| `KaTeX_Typewriter-Regular.ttf` | `c3d1c2c8c0455af0db352e704e4fd4c5ae692cb3b895b6be752f5a89bf3b93f5` |

### imara-diff (`packages/diff/`)
- **Upstream**: `pascalkuthe/imara-diff` (<https://github.com/pascalkuthe/imara-diff>)
- **Copyright**: Copyright Pascal Kuthe
- **License**: Apache-2.0 (full text in `LICENSES/Apache-2.0.txt`)
- **Modification Notice**: Modified and ported from Rust to Pion.

### BurntSushi Crates (`packages/glob/`, `packages/time/`, `packages/csv/`)
- **Upstream**: `BurntSushi/ripgrep` (`globset`), `BurntSushi/jiff`, `BurntSushi/rust-csv`
- **Copyright**: Copyright Andrew Gallant (BurntSushi) and contributors
- **License**: MIT OR Unlicense (MIT full text in `LICENSE`)

### IANA Time Zone Database (`packages/tzdb/`)

- **Upstream** is IANA tzdata and tzcode `2026f`. The generator builds that release's
  `zic` to compile the embedded TZif files and produce the test references.
- IANA places the source data used here in the public domain. The package code is
  MIT-licensed. [IANA tzdb 2026f license](https://data.iana.org/time-zones/tzdb-2026f/LICENSE)

### dtolnay/semver & petgraph (`packages/semver/`, `packages/graph/`)
- **Upstream**: `dtolnay/semver` (<https://github.com/dtolnay/semver>), `petgraph/petgraph` (<https://github.com/petgraph/petgraph>)
- **Copyright**: Copyright David Tolnay (`semver`); Copyright petgraph contributors (`petgraph`)
- **License**: MIT OR Apache-2.0 (MIT full text in `LICENSE`; Apache-2.0 full text in `LICENSES/Apache-2.0.txt`)

### MIT Upstream Test Suites & Reference Implementations
The following packages incorporate or adapt test vectors and/or algorithms from MIT-licensed upstream projects (full MIT License text in `LICENSE`):
- `packages/decimal/`: `paupino/rust-decimal` — Copyright (c) 2016 Paul Mason (MIT)
- `packages/crdt/`:
  - `yjs/yjs` (`v13.6.33`) — Copyright (c) 2023 Kevin Jahns `<kevin.jahns@protonmail.com>` and Chair of Computer Science 5 (Databases & Information Systems), RWTH Aachen University, Germany (MIT)
  - `dmonad/lib0` (`v0.2.99`) — Copyright (c) 2019 Kevin Jahns `<kevin.jahns@protonmail.com>`. (MIT)
- `packages/highlight/`: `PrismJS/prism` — Copyright (c) 2012 Lea Verou (MIT)
- `packages/graphql/`: `graphql/graphql-js` (Copyright (c) GraphQL Contributors) / `apollographql/apollo-rs` (`apollo-parser`, Copyright 2021 Apollo Graph, Inc.) (MIT)
- `packages/cbor/`: `fxamacker/cbor` — Copyright (c) 2019-present Faye Amacker (MIT), and RFC 8949 test vectors
- `packages/json5/`: `json5/json5-tests` — Copyright (c) 2012-2016 Aseem Kishore, and [others](https://github.com/json5/json5/contributors). (MIT)
- `packages/toml/`: `toml-lang/toml-test` — Copyright (c) 2018 TOML authors (MIT)
- `packages/yaml/`: `yaml/yaml-test-suite` — Copyright (c) 2016-2020 Ingy döt Net (MIT)
- `packages/msgpack/`: `kawanet/msgpack-test-suite` — Copyright (c) 2017-2018 Yusuke Kawasaki (MIT)
- `packages/jsonschema/`: `json-schema-org/JSON-Schema-Test-Suite` — Copyright (c) 2012 Julian Berman (MIT)

### Unicode Character Database (UCD 13.0.0 / 16.0.0)
- **Files**:
  - `packages/json5/src/unicode_id.pion` (UCD 13.0.0)
  - `packages/regex/src/unicode*.pion` (UCD 16.0.0)
  - `packages/unicode_bidi/src/tables.pion` (UCD 16.0.0)
  - `packages/url/src/idna_tables.pion` (UCD 16.0.0)
  - `packages/url/audit/data/IdnaTestV2.txt` (UCD 16.0.0)
  - `packages/hyphenation/src/unicode.pion` (UCD 16.0.0)
- **Upstream**: Unicode Consortium — Unicode Character Database (<https://www.unicode.org/Public/>)
- **Copyright**: Copyright © Unicode, Inc.
- **License**: Unicode-3.0 (full text in [`LICENSES/Unicode-3.0.txt`](LICENSES/Unicode-3.0.txt) and `packages/url/audit/data/LICENSE.unicode`); `packages/json5`, `packages/regex`, `packages/unicode_bidi` and `packages/url` are licensed `MIT AND Unicode-3.0`, `packages/hyphenation` `MIT AND Unicode-3.0 AND FSFAP`

### WHATWG Specifications & Embedded Tables (`packages/encoding/src/tables.pion`, `packages/html/src/entities_table.pion`, `packages/webvtt/src/entities_table.pion`)
- **Upstream**:
  - WHATWG Encoding Standard indices (<https://encoding.spec.whatwg.org/>), aligned with Mozilla `encoding_rs`
  - WHATWG HTML Living Standard named character references (<https://html.spec.whatwg.org/entities.json>)
- **Copyright**: Copyright © WHATWG (Apple, Google, Mozilla, Microsoft)
- **License**: WHATWG Living Standards are licensed under CC BY 4.0 (<https://creativecommons.org/licenses/by/4.0/>); portions embedded as source code and data tables are explicitly licensed under the **3-Clause BSD License** per the WHATWG IPR Policy:

```text
Copyright © WHATWG (Apple, Google, Mozilla, Microsoft).

Redistribution and use in source and binary forms, with or without modification,
are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice, this
   list of conditions and the following disclaimer.
2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.
3. Neither the name of the copyright holder nor the names of its contributors
   may be used to endorse or promote products derived from this software without
   specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

`packages/encoding`, `packages/html` and `packages/webvtt` embed these tables and are licensed `MIT AND BSD-3-Clause`.

### Web Platform Tests — WebVTT (`packages/webvtt/`)
- **Upstream**: `web-platform-tests/wpt` (`webvtt/`)
- **Copyright**: Copyright © web-platform-tests contributors
- **License**: BSD-3-Clause (see `packages/webvtt/audit/wpt/LICENSE.md`)

### Web Platform Tests — URL (`packages/url/audit/data/urltestdata.json`, `packages/url/audit/data/setters_tests.json`, `packages/url/wpt_*_test.pion`)
- **Upstream**: `web-platform-tests/wpt` (`url/`)
- **Copyright**: Copyright © web-platform-tests contributors
- **License**: BSD-3-Clause (see `packages/url/audit/data/LICENSE.wpt`)

### Web Platform Tests — CSS Color (`packages/css_color/src/wpt_test.pion`, `packages/css_color/audit/diff/wpt/vectors.tsv`)
- **Upstream**: `web-platform-tests/wpt` (`css/css-color/parsing/`, commit `6a5adcd6`)
- **Copyright**: Copyright © web-platform-tests contributors
- **License**: BSD-3-Clause (full text in [`LICENSES/WPT-BSD-3-Clause.txt`](LICENSES/WPT-BSD-3-Clause.txt)); `packages/css_color` is licensed `MIT AND BSD-3-Clause`

### Go `archive/tar/testdata` (`packages/tar/src/testdata_test.pion`)
- **Upstream**: The Go Programming Language (`src/archive/tar/testdata`, `go1.27.3`)
- **Copyright**: Copyright 2009 The Go Authors.
- **License**: BSD-3-Clause:

```text
Copyright 2009 The Go Authors.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are
met:

   * Redistributions of source code must retain the above copyright
notice, this list of conditions and the following disclaimer.
   * Redistributions in binary form must reproduce the above
copyright notice, this list of conditions and the following disclaimer
in the documentation and/or other materials provided with the
distribution.
   * Neither the name of Google LLC nor the names of its
contributors may be used to endorse or promote products derived from
this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

### JSONPath Compliance Test Suite (`packages/jsonpath/audit/cts/`)
- **Upstream**: `jsonpath-compliance-test-suite/jsonpath-compliance-test-suite`
- **License**: BSD-2-Clause (see `packages/jsonpath/audit/cts/LICENSE`)

### `hyph-en-us` Hyphenation Patterns (`packages/hyphenation/src/en_us_data.pion`)
- **Upstream**: `hyph-utf8` / `ushyphmax.tex`
- **Copyright**: Copyright (C) 1990, 2004, 2005 Gerard D.C. Kuiken
- **License**: All-permissive notice (SPDX: `FSFAP`: copying and distribution permitted provided the copyright notice and this notice are preserved), kept verbatim in the file header of `packages/hyphenation/src/en_us_data.pion`; `packages/hyphenation` is licensed `MIT AND Unicode-3.0 AND FSFAP`.

### Mozilla Public Suffix List (`packages/psl/src/psl_data.pion`, `packages/psl/src/psl_index.pion`, `packages/cookie/audit/psl/`)
- **Upstream**: `publicsuffix/list` @ `763a4c200052` (`public_suffix_list.dat`; audit vectors `tests/test_psl.txt` @ `6ca11f5`, pinned with sha256 in `packages/cookie/audit/psl/PINNED`)
- **Copyright**: Mozilla Foundation and Public Suffix List contributors
- **License**: Mozilla Public License 2.0 (MPL-2.0, full text in [`LICENSES/MPL-2.0.txt`](LICENSES/MPL-2.0.txt) and https://mozilla.org/MPL/2.0/); MPL-2.0 SPDX headers are kept in `packages/psl/src/psl_data.pion` and `packages/psl/src/psl_index.pion`, and the embedded rule table holds the same 10,472 rules re-sorted for O(log N) lookup (`packages/psl` is licensed `MIT AND MPL-2.0 AND Unicode-3.0`; `packages/cookie` depends on `packages/psl` and is licensed `MIT AND MPL-2.0 AND Unicode-3.0 AND BSD-3-Clause AND CC0-1.0`)

### bzip2 / libbzip2-rs (`packages/bzip2/`)
- **Upstream**: `bzip2`/`libbzip2` by Julian R Seward; `libbzip2-rs` (`libbz2-rs-sys` 0.2.3) by Trifecta Tech Foundation (<https://github.com/trifectatechfoundation/libbzip2-rs>)
- **Copyright**: Copyright (C) 1996-2021 Julian R Seward; Copyright (C) 2019-2020 Federico Mena Quintero; Copyright (C) 2021 Micah Snyder; Copyright (C) 2024-2025 Trifecta Tech Foundation and contributors
- **License**: `bzip2-1.0.6` (full license text and copyright notice in [`packages/bzip2/NOTICE`](packages/bzip2/NOTICE)); Pion port additions are licensed under MIT (full text in `LICENSE`), so `packages/bzip2` is licensed under `MIT AND bzip2-1.0.6`.
- **Modification Notice**: Altered version — rewritten and ported to pure Pion as a standalone stream compressor and decompressor.

### Unicode 16.0.0 data files (`packages/idna/src/tables_uts46.pion`, `packages/idna/src/tables_uts39.pion`, `packages/idna/audit/ucd/`)
- **Upstream**: Unicode Consortium — Unicode Character Database, UTS #46 IDNA and UTS #39 Security data, version 16.0.0 (<https://www.unicode.org/Public/16.0.0/ucd/>, <https://www.unicode.org/Public/idna/16.0.0/>, <https://www.unicode.org/Public/security/16.0.0/>)
- **Files**: `IdnaMappingTable.txt`, `UnicodeData.txt`, `CompositionExclusions.txt`, `DerivedNormalizationProps.txt`, `DerivedBidiClass.txt`, `DerivedJoiningType.txt`, `Scripts.txt`, `DerivedCoreProperties.txt`, `BidiBrackets.txt`, `BidiMirroring.txt`, `IdentifierStatus.txt`, `confusables.txt`; the embedded lookup tables are generated from them by `packages/idna/tools/gen_tables.py`, and the red-team audit keeps unmodified gzip copies (plus the `IdnaTestV2.txt` test vectors) with SHA-256 pins in `packages/idna/audit/ucd/LICENSE`
- **Copyright**: Copyright © 1991-2026 Unicode, Inc.
- **License**: Unicode License v3 (SPDX: `Unicode-3.0`), full text in [`packages/idna/audit/ucd/LICENSE`](packages/idna/audit/ucd/LICENSE)

### httpwg/structured-field-tests (`packages/structured_fields/bench/gen_data.py`, `packages/structured_fields/audit/sft/`)
- **Upstream**: `httpwg/structured-field-tests` (<https://github.com/httpwg/structured-field-tests>) @ `4a4782f8234512af133f6f57c4ca998578b57110`
- **Usage**: the 251 core conformance vectors embedded in `packages/structured_fields/bench/gen_data.py`, and unmodified gzip copies of all 20 parsing files plus the `serialisation-tests/` files kept by the red-team audit in `packages/structured_fields/audit/sft/` (test data only; nothing is compiled into the package)
- **Copyright**: Copyright (c) 2018- IETF Trust and the persons identified as authors of the code. All rights reserved.
- **License**: BSD 3-Clause License (SPDX: `BSD-3-Clause`), full text in [`packages/structured_fields/audit/sft/LICENSE.md`](packages/structured_fields/audit/sft/LICENSE.md)

### Unicode 16.0.0 data files (`packages/unicode_segment/src/tables.pion`, `packages/unicode_segment/audit/ucd/`)
- **Upstream**: Unicode Consortium — Unicode Character Database and UAX #29 Text Segmentation test data, version 16.0.0 (<https://www.unicode.org/Public/16.0.0/ucd/>, <https://www.unicode.org/Public/16.0.0/ucd/auxiliary/>, <https://www.unicode.org/Public/16.0.0/ucd/emoji/>)
- **Files**: `GraphemeBreakProperty.txt`, `WordBreakProperty.txt`, `SentenceBreakProperty.txt`, `emoji-data.txt`, `DerivedCoreProperties.txt`, `UnicodeData.txt`; the embedded lookup tables in `packages/unicode_segment/src/tables.pion` are generated from them by `packages/unicode_segment/tools/gen_tables.py`. The red-team audit keeps unmodified gzip copies of these 6 files plus the 3 official test files `GraphemeBreakTest.txt`, `WordBreakTest.txt`, `SentenceBreakTest.txt` in `packages/unicode_segment/audit/ucd/16.0.0/`, and unmodified gzip copies of the same 6 property files from Unicode 17.0.0 (<https://www.unicode.org/Public/17.0.0/ucd/>, used only to detect 16 → 17 property drift) in `packages/unicode_segment/audit/ucd/17.0.0/` (test data only; nothing from 17.0.0 is compiled into the package)
- **Copyright**: Copyright © 1991-2026 Unicode, Inc.
- **License**: Unicode License v3 (SPDX: `Unicode-3.0`), full text in [`packages/unicode_segment/audit/ucd/LICENSE`](packages/unicode_segment/audit/ucd/LICENSE)

### Unicode 16.0.0 data files (`packages/unicode_linebreak/src/tables.pion`, `packages/unicode_linebreak/audit/ucd/`)
- **Upstream**: Unicode Consortium — Unicode Character Database and UAX #14 Line Breaking Algorithm test data, version 16.0.0 (<https://www.unicode.org/Public/16.0.0/ucd/>, <https://www.unicode.org/Public/16.0.0/ucd/auxiliary/>, <https://www.unicode.org/Public/16.0.0/ucd/emoji/>, <https://www.unicode.org/Public/16.0.0/ucd/extracted/>)
- **Files**: `LineBreak.txt`, `EastAsianWidth.txt`, `UnicodeData.txt`, `emoji-data.txt`; the embedded lookup tables in `packages/unicode_linebreak/src/tables.pion` are generated from them by `packages/unicode_linebreak/tools/gen_tables.py`. The red-team audit keeps unmodified gzip copies of these 4 files plus `DerivedLineBreak.txt`, `DerivedEastAsianWidth.txt`, `DerivedGeneralCategory.txt` and the official test file `LineBreakTest.txt` (all Unicode 16.0.0), and `LineBreak-15.1.0.txt` (Unicode 15.1.0 `LineBreak.txt`, <https://www.unicode.org/Public/15.1.0/ucd/>, used only to attribute `icu_segmenter` data differences) in `packages/unicode_linebreak/audit/ucd/` (test data only; nothing from these audit copies is compiled into the package)
- **Copyright**: Copyright © 1991-2026 Unicode, Inc.
- **License**: Unicode License v3 (SPDX: `Unicode-3.0`), full text in [`packages/unicode_linebreak/audit/ucd/LICENSE`](packages/unicode_linebreak/audit/ucd/LICENSE)

### Network package test vectors

- `packages/netaddr/go_vectors_test.pion` adapts Go 1.25.5 `src/net/netip/netip_test.go`, Copyright 2009 The Go Authors, [BSD-3-Clause](LICENSES/Go-BSD-3-Clause.txt).
- `packages/noise/vectors_test.pion` includes the IK and IKpsk2 BLAKE2s ChaChaPoly vectors from [Cacophony](https://github.com/haskell-cryptography/cacophony), dedicated to the public domain under the Unlicense.
- `packages/wireguard/protocol_test.pion` and `peer_test.pion` adapt WireGuard test scenarios and include records generated with [wireguard-go](https://github.com/WireGuard/wireguard-go/tree/b3bc704ef0ee21a36298601a9e1e5ff90377ac52), Copyright (C) 2017–2025 WireGuard LLC, MIT.

### `strs`, `slices` and `maps` test vectors and Unicode data (`packages/strs/`, `packages/slices/`, `packages/maps/`)

- `packages/strs/tools/go_vectors/tables.go` and `atoi_tables.go` copy test tables from Go 1.27.3 `src/strings/strings_test.go` and `src/internal/strconv/atoi_test.go`; `packages/strs/src/go_strings_test.pion` is generated from them, and `packages/strs/src/go_diff_test.pion` records results of Go's `strings`, `strconv` and `unicode/utf8` on generated inputs. `packages/slices/src/go_slices_test.pion` adapts Go 1.27.3 `src/slices/slices_test.go`, `sort_test.go` and `iter_test.go`; `packages/maps/src/go_maps_test.pion` adapts `src/maps/maps_test.go`. Copyright 2009 The Go Authors, [BSD-3-Clause](LICENSES/Go-BSD-3-Clause.txt).
- `packages/strs/src/rust_doc_test.pion` and `packages/slices/src/rust_doc_test.pion` adapt documentation examples of the Rust standard library (`core::str`, `alloc::str`, `core::num`, `core::slice`, `alloc::slice`, `core::iter`), Copyright The Rust Project Developers, MIT OR Apache-2.0 (used under MIT).
- `packages/strs/src/tables.pion` is generated by `packages/strs/tools/gen_tables.py` from Unicode 16.0.0 `UnicodeData.txt` (the vendored copy in `packages/unicode_segment/audit/ucd/16.0.0/`), `CaseFolding.txt` and `PropList.txt` (unmodified gzip copies in `packages/strs/tools/ucd/`, from <https://www.unicode.org/Public/16.0.0/ucd/>). Copyright © 1991-2026 Unicode, Inc., Unicode License v3 (SPDX: `Unicode-3.0`), full text in [`packages/strs/tools/ucd/LICENSE`](packages/strs/tools/ucd/LICENSE).

### `prompt` ported tests (`packages/prompt/src/`)

- `packages/prompt/src/xterm_test.pion` adapts `terminal_test.go` of [golang.org/x/term](https://cs.opensource.google/go/x/term) v0.48.0 (`keyPressTests`, `TestCRLF`, `TestPasswordNotSaved` and others), Copyright 2011 The Go Authors, [BSD-3-Clause](LICENSES/Go-BSD-3-Clause.txt). `packages/prompt/bench/go` uses golang.org/x/term as the benchmark reference (not compiled into the package).
- `packages/prompt/src/rustyline_test.pion` adapts tests of [rustyline](https://github.com/kkawakam/rustyline) 19.0.0 (`src/test/common.rs`, `emacs.rs`, `history.rs`, `src/line_buffer.rs`, `src/layout.rs`), Copyright (c) 2015 Katsu Kawakami & Rustyline authors, MIT.
- `packages/prompt/src/inquire_test.pion` adapts tests of [inquire](https://github.com/mikaelmello/inquire) 0.9.5 (`src/prompts/{text,password,confirm,select,multiselect}/test.rs`), Copyright (c) 2021 Mikael Mello, MIT.

### Post-quantum package test vectors

- `packages/mlkem768/acvp_test.pion` includes ML-KEM-768 test cases from the NIST [ACVP-Server](https://github.com/usnistgov/ACVP-Server) `gen-val/json-files/ML-KEM-keyGen-FIPS203` and `ML-KEM-encapDecap-FIPS203` sets. These are works of the U.S. Government and are not subject to copyright protection in the United States.
- `packages/sha3/vectors_test.pion` uses the example messages from NIST FIPS 202 and its example value files (U.S. Government works).

### Folio W1 vector path: hayro, Vello, kurbo, libm (`packages/folio_syntax/`, `packages/folio_interpret/`, `packages/folio_render/`, `packages/sparse_strip/`)
Ported algorithms, used under the MIT option of their dual licences (full MIT text in `LICENSE`, Apache-2.0 in
`LICENSES/Apache-2.0.txt`):
- **hayro-syntax 0.9.0, hayro-interpret 0.9.0, hayro 0.9.0** (`LaurenzV/hayro`): Copyright (c) The Hayro Authors,
  Apache-2.0 OR MIT. Ported to `folio_syntax`, `folio_interpret` and `folio_render/src/renderer.pion`.
  The W2 PDF image filters, colour conversion, masks, tint functions and drawing events in
  `folio_render/src/{image_decode,image_color,image_pixels,pdf_function,pdf_calculator}.pion` and `folio_interpret`
  follow the same hayro-syntax and hayro-interpret releases.
  `folio_render/image_codec_test.pion` includes the Hayro JPEG 2000 four-bit codestream (same repository,
  MIT option), the Hayro JBIG2 0.4.0 embedded symbol dictionary fixture (MIT option), and
  `ProPhoto-v2-micro.icc` from Compact ICC Profiles (CC0 1.0 Universal), as bundled by hayro-jpeg2000.
  The W2 shading and compositing code in `folio_render/src/shading*.pion`, `folio_render/src/raster_paint.pion` and
  `folio_interpret/src/compositing.pion` follows the same hayro-interpret release.
  `folio_render/src/device_cmyk.pion` embeds `CGATS001Compat-v2-micro.icc` by Compact ICC Profiles,
  available under CC0 1.0 Universal and distributed with hayro-interpret 0.9.0.
  `folio_render/src/calibrated_color.pion` ports Hayro's CalRGB and Lab conversion and embeds the
  CC0 `LAB.icc` profile shipped with hayro-interpret 0.9.0.
- **vello_common 0.3.0, vello_cpu 0.3.0** (`linebender/vello`): Copyright 2020 the Vello Authors, Apache-2.0 OR MIT.
  Ported to `packages/sparse_strip/src/` (all files except `kurbo_*` and `libm_*`).
- **ab_glyph_rasterizer 0.1.10** (`alexheretic/ab-glyph`): Copyright Alex Butler, derived from font-rs (Copyright
  2015 Google Inc.), Apache-2.0 (`LICENSES/Apache-2.0.txt`). Ported to `packages/folio_render/src/glyph_raster.pion`
  together with hayro 0.9.0's `glyph_cache.rs`. `packages/folio_render/glyph_raster_test.pion` holds glyph outline
  coordinates taken from KaTeX_Main-Regular (KaTeX, SIL Open Font License 1.1) and LibertinusSerif-Regular
  (Libertinus, SIL Open Font License 1.1).
- **Rust core library 1.95.0** (`rust-lang/rust`, `library/core/src/slice/sort`): Copyright The Rust Project
  Developers, MIT OR Apache-2.0. `slice::sort_unstable_by` (ipnsort) is ported to
  `packages/folio_render/src/rust_sort.pion`, so that pic-scale's kernel quantization breaks ties as the Rust build does.
- **kurbo 0.13.1** (`linebender/kurbo`): Copyright (c) 2018 Raph Levien, Copyright 2023 the Kurbo Authors,
  Apache-2.0 OR MIT. Ported to `packages/sparse_strip/src/kurbo_*.pion`.
- **libm 0.2.16** (`rust-lang/compiler-builtins`, `libm/`): MIT; Copyright (c) 2018 Jorge Aparicio; derived from
  musl libc, Copyright (c) 2005-2020 Rich Felker, et al. (MIT); `cbrt` from core-math, Copyright (c) 2021-2022
  Alexei Sibidanov (MIT). Ported to `packages/sparse_strip/src/libm_*.pion`, `packages/folio_interpret/src/libm.pion` and
  `packages/folio_render/src/{pdf_log10,pdf_math,pdf_pow}.pion`.
  Several functions originate in FreeBSD msun and carry this notice, reproduced in the files that port them:

  > Copyright (C) 1993 by Sun Microsystems, Inc. All rights reserved.
  > Developed at SunPro (SunSoft), a Sun Microsystems, Inc. business.
  > Permission to use, copy, modify, and distribute this software is freely granted, provided that this notice
  > is preserved.

  `pow` carries the same permission notice with "Copyright (C) 2004 by Sun Microsystems, Inc. All rights reserved."

### Folio W2 fonts and text: hayro-font, hayro-cmap, hayro-postscript, skrifa, AGL, AFM, cmap-resources, pdftext (`packages/folio_font/`, `packages/folio_cmaps/`, `packages/folio_std14/`, `packages/folio_interpret/src/text.pion`, `packages/folio_text/`)
Ported algorithms and data, used under the MIT option of their dual licences where they have one:
- **hayro-font 0.5.0, hayro-cmap 0.1.1, hayro-postscript 0.2.0** (`LaurenzV/hayro`): Copyright (c) The Hayro Authors,
  Apache-2.0 OR MIT. Ported to `packages/folio_font/src/` (font dictionaries, CMaps, the PostScript scanner) and the text
  operators of `packages/folio_interpret/src/text.pion`.
- **skrifa 0.49.0, read-fonts 0.46.0** (`googlefonts/fontations`): Copyright (c) 2019 Fontations Developers,
  MIT OR Apache-2.0 (full licence:
  [`packages/folio_font/licenses/Fontations-MIT.txt`](packages/folio_font/licenses/Fontations-MIT.txt)). Ported to
  the font program files of `packages/folio_font/src/` (`program*`, `t1_*`, `cff_*`, `charstring*`) and, for hinting,
  to `hinting.pion`, `cff_hint.pion`, `autohint_*` and `tt_*` there. `hint_tables_gen.pion` is generated by
  `packages/folio_font/tools/gen_hinting.py` from skrifa's `generated/generated_autohint_styles.rs` and read-fonts'
  `src/tables/glyf/hint_reliant.rs`. The fontations project ported these hinters and tables from FreeType.
- **Glyph and metric tables** of hayro-font 0.5.0 `src/generated/`, generated into
  `packages/folio_font/src/tables_gen.pion` by `packages/folio_font/tools/gen_tables.py`. Their sources, with the full
  licence texts kept in `packages/folio_font/licenses/`: the Adobe Glyph List `glyphlist.txt` and `zapfdingbats.txt`
  (Copyright 1997-2010 Adobe Systems Incorporated, BSD-3-Clause: `AGL-glyphlist.txt`, `AGL-zapfdingbats.txt`); the
  TeX and extra glyph names of Apache PDFBox `additional.txt` (Apache-2.0: `PDFBox-additional-glyphs.txt`, licence in
  `LICENSES/Apache-2.0.txt`); the widths of the Adobe Core 14 AFM files (Copyright 1985-1997 Adobe Systems
  Incorporated; use, copy and distribution permitted with the notices retained: `Adobe-Core14-AFM-MustRead.html`, the
  widths are a modified extract of the AFM files); the simple-font encodings of Apache PDFBox (Apache-2.0).
- **Adobe cmap-resources** (`adobe-type-tools/cmap-resources`, as packed by hayro-cmap 0.1.1 `assets/cmaps.brotli`):
  Copyright 1990-2023 Adobe, BSD-3-Clause. The `folio_cmaps` package declares MIT AND BSD-3-Clause. The asset is embedded in
  `packages/folio_cmaps/src/data.pion` (full licence:
  `packages/folio_cmaps/LICENSE-cmap-resources.txt`) and, trimmed, in
  `packages/folio_font/src/cmap_bcmap_fixture_test.pion` (`packages/folio_font/licenses/Adobe-cmap-resources.txt`).
- **Foxit fonts of PDFium** (`hayro-font 0.5.0` `assets/Foxit*.pfb`, bare CFF): Copyright 2014 PDFium Authors,
  original code Copyright 2014 Foxit Software Inc., BSD-3-Clause. The `folio_std14` package declares MIT AND BSD-3-Clause. The fonts are embedded in
  `packages/folio_std14/src/data.pion` and
  (`FoxitSans.pfb`) in `packages/folio_font/program_test.pion`; full licence and notice in
  `packages/folio_std14/LICENSE-foxit.txt`.
- **Test fonts** embedded (base64) in `packages/folio_font/program_test.pion`: `NotoSerifYezidi-Regular.otf`
  (Copyright 2020 Google Inc., SIL Open Font License 1.1: `packages/folio_font/licenses/OFL-1.1-NotoSerifYezidi.txt`),
  `KaTeX_Size3-Regular.ttf` (Copyright 2009-2010 Design Science, Inc., 2014-2018 Khan Academy, SIL Open Font
  License 1.1 with Reserved Font Name KaTeX_Size3: `packages/folio_font/licenses/OFL-1.1-KaTeX.txt`), and
  `FoxitSans.pfb` (the Foxit/PDFium licence below). The fonts are unmodified and used only as test data.
- **Test fonts and expected values** embedded in `packages/folio_font/hint_test.pion`, from font-test-data 0.10.1 and the
  unit tests of skrifa 0.49.0 (`googlefonts/fontations`, MIT OR Apache-2.0): subsets of Noto Serif Hebrew (Copyright 2022
  The Noto Project Authors), Noto Serif TC (Copyright 2017-2023 Adobe) and Noto Serif (Copyright 2015-2021 Google LLC),
  SIL Open Font License 1.1: `packages/folio_font/licenses/OFL-1.1-Noto-subsets.txt`; the Ahem font (public domain, CC0);
  and the synthetic `autohint_cmap.ttf`. They are unmodified and used only as test data.
- **pdftext** (`AFK-surf/invar` `packages/pdftext`, MIT): the selection model (reading order, words, rects) ported to
  `packages/folio_text/src/selection.pion`.

### pic-scale 0.7.14 (`packages/folio_render/src/image_resample.pion`)

The Hermite resampling port follows [pic-scale](https://github.com/awxkee/pic-scale), BSD-3-Clause.

```text
Copyright (c) Radzivon Bartoshyk. All rights reserved.

Redistribution and use in source and binary forms, with or without modification,
are permitted provided that the following conditions are met:

1.  Redistributions of source code must retain the above copyright notice, this
    list of conditions and the following disclaimer.

2.  Redistributions in binary form must reproduce the above copyright notice,
    this list of conditions and the following disclaimer in the documentation
    and/or other materials provided with the distribution.

3.  Neither the name of the copyright holder nor the names of its
    contributors may be used to endorse or promote products derived from
    this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

---

## `packages/dmath`

`packages/dmath` includes pure-Pion ports of transcendental math algorithms derived from International Digital Economy Academy's standard math library (Apache-2.0) and FreeBSD `msun` / SunPro `fdlibm` (SunPro license).

```text
Copyright 2025 International Digital Economy Academy

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
```

```text
Copyright (C) 1993 by Sun Microsystems, Inc. All rights reserved.

Developed at SunPro, a Sun Microsystems, Inc. business.
Permission to use, copy, modify, and distribute this software is freely
granted, provided that this notice is preserved.
```

### `ansi`, `table` and `progress` test vectors (`packages/ansi/`, `packages/table/`, `packages/progress/`)

- `packages/ansi/src/vectors_*_test.pion` record the calls and results of the test suites of ansi-regex 6.6.0, string-width 9.0.0, slice-ansi 10.0.1, wrap-ansi 10.0.2 and cli-truncate 6.2.0 (Copyright (c) Sindre Sorhus; slice-ansi also Copyright (c) DC), MIT. `packages/ansi/src/style_test.pion` adapts chalk 6.0.1 `test/chalk.js` and `packages/ansi/src/detect_test.pion` adapts supports-color 11.0.0 `test.js` (Copyright (c) Sindre Sorhus, MIT). The escape-sequence grammar in `packages/ansi/src/escape.pion` follows ansi-regex and `packages/ansi/src/wrap.pion` / `truncate.pion` port wrap-ansi and cli-truncate (MIT).
- `packages/table/src/vectors_comfy_test.pion` holds scenarios transcribed from comfy-table `tests/all/*.rs` with comfy-table's output, and `packages/table/src/render.pion` / `split.pion` port its arrangement and line splitting; Copyright (c) 2019 Arne Beer, MIT. `packages/table/src/vectors_tabwriter_test.pion` records the output of Go's `text/tabwriter` (Copyright 2009 The Go Authors, [BSD-3-Clause](LICENSES/Go-BSD-3-Clause.txt)); `packages/table/src/tabwriter.pion` ports its column-block algorithm.
- `packages/progress/src/progress_test.pion` adapts the unit tests of indicatif `src/format.rs`, `src/state.rs` and `src/style.rs`, `packages/progress/src/vectors_indicatif_test.pion` records indicatif's rendering, and the estimator, template parser, bar layout and rate limiter port indicatif; Copyright (c) 2017 Armin Ronacher, MIT. Template styles follow console's `Style::from_dotted_str` (Copyright (c) 2017 Armin Ronacher, MIT).

### swarm-discovery 0.6.3 and iroh-mdns-address-lookup 0.4.0 (`packages/mdns/`)

- `packages/mdns/src/` ports the discovery logic (query / response cadence, receiver, updater, multi-interface sockets) of swarm-discovery 0.6.3 (<https://github.com/rkuhn/swarm-discovery>, Copyright (c) Roland Kuhn, [Apache-2.0](LICENSES/Apache-2.0.txt)) and the address lookup of iroh-mdns-address-lookup 0.4.0 (<https://github.com/n0-computer/iroh>, Copyright (c) number 0, MIT or Apache-2.0). `packages/mdns/discovery_test.pion` and `packages/mdns/lookup_test.pion` adapt their tests (swarm-discovery `tests/discovery.rs` and `src/lib.rs`, iroh-mdns-address-lookup `src/lib.rs`). `packages/mdns/bench/rust/src/main.rs` reproduces swarm-discovery's `receiver::handle_msg` (Apache-2.0).

### n0-mainline 0.6.0 (`packages/mainline_dht/`)

- `packages/mainline_dht/src/` ports n0-mainline 0.6.0 (<https://github.com/n0-computer/n0-mainline>, itself derived from nuhvi/mainline; Copyright (c) the mainline and n0-mainline authors, MIT or Apache-2.0), and its `*_test.pion` files adapt its unit and integration tests, including the BEP 42 vectors and the 100-id routing table vectors. `packages/mainline_dht/bench/rust/src/messages.rs` and `internal.rs` copy its KRPC codec (MIT or Apache-2.0), which in turn credits rustydht-lib. BEP 44 test vectors are from the BitTorrent Enhancement Proposal 44 (<https://www.bittorrent.org/beps/bep_0044.html>).

### Unicode 16.0.0 normalization and character properties

- **Packages** `unicode_norm` and `unicode_props`.
- **Source** [Unicode Character Database 16.0.0](https://www.unicode.org/Public/16.0.0/ucd/). Normalization uses `UnicodeData.txt`, `DerivedNormalizationProps.txt` and `NormalizationTest.txt`. Character properties use `UnicodeData.txt`, `Scripts.txt`, `ScriptExtensions.txt` and `PropertyValueAliases.txt`. Each package's generator records the input digests and produces the tables and test samples from the official files.
- **Copyright** © 1991–2024 Unicode, Inc. **License** [Unicode License v3 (Unicode-3.0)](LICENSES/Unicode-3.0.txt).

### strsim-rs (`packages/strsim/src/upstream_test.pion` and algorithm reference)
- **Upstream**: `rapidfuzz/strsim-rs` 0.11.1 (<https://github.com/rapidfuzz/strsim-rs>)
- **Copyright**: Copyright (c) 2015 Danny Guo, (c) 2016 Titus Wormer, (c) 2018 Akash Kurdekar
- **License**: MIT (full text in `LICENSE`)

### roaring-rs and RoaringFormatSpec (`packages/roaring/src/`)
- **Upstream**: `RoaringBitmap/roaring-rs` 0.11.5 (<https://github.com/RoaringBitmap/roaring-rs>)
- **Copyright**: Copyright (c) 2016 The roaring-rs developers
- **License**: MIT (upstream is dual-licensed MIT OR Apache-2.0)
- **Use** The algorithms and container semantics in `packages/roaring/src/` reference roaring-rs. Integration tests and generated vectors also use this upstream.
- **Portable format** [RoaringFormatSpec](https://github.com/RoaringBitmap/RoaringFormatSpec) ([Apache-2.0](LICENSES/Apache-2.0.txt)). `packages/roaring/src/format_test.pion` records the lengths and FNV-1a checksums of the upstream `bitmapwithruns.bin` and `bitmapwithoutruns.bin` fixtures.

### Single-character Hanyu Pinyin data and vectors (`packages/pinyin/`)

- `data/pinyin_basic.bin` and `data/pinyin_ext.bin` derive from [mozillazg/pinyin-data 0.15.0](https://github.com/mozillazg/pinyin-data/tree/fa9761fff402f8560196b1ba085c437c52b56d7c), Copyright (c) 2016 mozillazg, [MIT](packages/pinyin/LICENSE). The [pinned source file](https://raw.githubusercontent.com/mozillazg/pinyin-data/fa9761fff402f8560196b1ba085c437c52b56d7c/pinyin.txt) has SHA-256 `6170ab4ff7c9740fe765b1d35e6d3ad43554dd02874199388db513c44dcddf9d`.
- The pinned upstream merge includes Unicode 16.0.0 Unihan readings. Copyright © 1991–2026 Unicode, Inc., [Unicode-3.0](packages/pinyin/data/Unicode-3.0.txt).
- `testdata/rust-pinyin/` and the heteronym vectors in `pinyin_test.pion` come from [rust-pinyin 0.11.0](https://github.com/mozillazg/rust-pinyin/tree/76fc7d30de40c85f4cc7e8e138da677a172a78b4/tests), Copyright (c) 2016 mozillazg, [MIT](packages/pinyin/LICENSE).

### QuickJS `libregexp` and ECMA-262 Unicode property tables (`packages/ecma_regex/`)

- **Upstream**: [quickjs-ng/quickjs v0.18.0](https://github.com/quickjs-ng/quickjs/tree/v0.18.0) (`libregexp.c`, `libregexp.h`, `libregexp-opcode.h`, `lre-test.c`, `tests/test_builtin.js`)
- **Copyright**: Copyright (c) 2017–2018 Fabrice Bellard; QuickJS-ng contributors (Charlie Gordon, Ben Noordhuis, Saúl Ibarra Corretgé, Marcin Kolny)
- **License**: MIT (full text in `LICENSE`)
- **Unicode tables**: `packages/ecma_regex/src/unicode_tables.pion` contains compact ECMA-262 case-folding and Unicode binary property tables derived from the Unicode Character Database under [Unicode License v3 (Unicode-3.0)](LICENSES/Unicode-3.0.txt); General_Category, Script, and Script_Extensions reuse `packages/unicode_props`.

### QuickJS-ng (`packages/js/`)

- **Upstream**: [quickjs-ng/quickjs](https://github.com/quickjs-ng/quickjs) (`v0.18.0`, MIT License; Copyright (c) 2017-2021 Fabrice Bellard, Charlie Gordon, and QuickJS-ng contributors)
- **Usage**: Clean-room pure Pion ES5+ES6 bytecode VM (`packages/js/src/`) referencing QuickJS-ng semantics and verified via differential testing and head-to-head benchmarking against `libqjs.a` (`packages/js/audit/` and `packages/js/bench/`).
