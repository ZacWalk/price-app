# Third-party notices

## Project code

price-app's own code is distributed under the [MIT license](LICENSE),
copyright 2019-2026 Zac Walker.

The Binance acquisition in [src/binance.c](src/binance.c) and [src/binance.h](src/binance.h), and its synthetic
regression fixtures in [tests/fixtures/binance](tests/fixtures/binance), derive from libfindata, whose copyright
holder is the same, and are MIT licensed as price-app's own code.

## Pinned source libraries

CMake fetches these at the commits recorded in [cmake/dd-dependencies.json](cmake/dd-dependencies.json) when the
project is configured, or, where a library's checkout sits beside this repository, builds that checkout in place of
its pin (`DD_SIBLINGS`). Their sources are not vendored in this repository.

| Library | Licensing |
|---|---|
| [libnncpu](https://github.com/ZacWalk/libnncpu) | MIT; its mlp library alone is built, and linked into the CLI and the experiment viewer |
| [libfindata](https://github.com/ZacWalk/libfindata) | MIT; its [notices](../libfindata/THIRD_PARTY_NOTICES.md) cover its own dependencies |
| [libcandledb](https://github.com/ZacWalk/libcandledb) | MIT; the Alpaca viewer's cache, and the storage benchmark |
| [libdesktop](https://github.com/ZacWalk/libdesktop) | Mozilla Public License 2.0; its `base`, `sys` and `text` layers are linked into every program, `web` into the CLI, and `draw`, `ui` and `platform` into the two viewers. Anyone distributing any of the programs must tell its recipients where to get libdesktop's source code, including any changes made to it. Its `text` layer carries code ported from RapidJSON, and on Linux the viewers build SDL3 in, each under its own licence |

## External dependencies

External code is not relicensed under price-app's MIT license, and its sources
are not vendored in this repository.

| Dependency | Licensing |
|---|---|
| [zlib](https://zlib.net/zlib_license.html) 1.4 | zlib license; fetched as its release archive at a pinned SHA-256 and linked statically into the CLI and the experiment viewer |
| [OpenSSL](https://www.openssl.org/source/license.html) libcrypto | Apache-2.0 (OpenSSL 3.x); Linux only, the distribution's shared library, for SHA-256. Windows uses its own BCrypt |
| [libcurl](https://curl.se/docs/copyright.html) | curl's permissive copyright and permission notice; Linux only, the distribution's shared library, used by libdesktop's web client in the CLI and by libfindata's transport in the Alpaca viewer. Windows uses WinHTTP |

When distributing binaries, include the license texts and notices required by
every bundled dependency, not just this summary: zlib's notice for the CLI and
the experiment viewer, and libdesktop's terms, with those of the code it builds
in, for every program. Distribution packages provide their own copyright files.
Windows system libraries remain subject to the applicable Microsoft terms.

## Market data

The software license does not grant rights to market data, provider accounts,
provider trademarks or redistribution of downloaded records. Users must comply
with each provider's terms, including Binance's for archives fetched by
`cli download`. The tracked test fixtures and the README screenshot use
synthetic prices, not a licensed market dataset.
