# Third-party notices

## Project code

The original price-app code is distributed under the [MIT license](LICENSE),
copyright 2019-2026 Zac Walker.

The C11 Binance implementation in [src/binance](src/binance) and its synthetic
regression fixtures were developed in libfindata (then libcfindata) by the same copyright holder
and remain MIT licensed as application-owned code.

## Pinned source libraries

CMake fetches these at the commits recorded in
[cmake/dd-dependencies.json](cmake/dd-dependencies.json) when the project is
configured. Their sources are not vendored in this repository.

| Library | Licensing |
|---|---|
| [libnncpu](https://github.com/ZacWalk/libnncpu) | MIT; its mlp library alone is built and linked into the CLI |
| [libfindata](https://github.com/ZacWalk/libfindata) | MIT; its [notices](https://github.com/ZacWalk/libfindata/blob/main/THIRD_PARTY_NOTICES.md) cover its own dependencies |
| [libcandledb](https://github.com/ZacWalk/libcandledb) | MIT; storage benchmark only |
| [libdesktop](https://github.com/ZacWalk/libdesktop) | Mozilla Public License 2.0; viewer only. Anyone distributing the viewer must tell its recipients where to get libdesktop's source code, including any changes made to it. It builds RapidJSON in, and SDL3 on Linux, each under its own licence |

## External dependencies

External code is not relicensed under price-app's MIT license, and its sources
are not vendored in this repository.

| Dependency | Licensing |
|---|---|
| [zlib](https://zlib.net/zlib_license.html) 1.4 | zlib license; fetched as its release archive at a pinned SHA-256 and linked statically into the CLI |
| [OpenSSL](https://www.openssl.org/source/license.html) libcrypto | Apache-2.0 (OpenSSL 3.x); Linux only, the distribution's shared library, for SHA-256. Windows uses its own BCrypt |
| [libcurl](https://curl.se/docs/copyright.html) | curl's permissive copyright and permission notice; the distribution's shared library, used by libfindata's Linux transport. Windows uses WinHTTP |

When distributing binaries, include the license texts and notices required by
every bundled dependency, not just this summary: zlib's notice for the CLI, and
libdesktop's terms for the viewer. Distribution packages provide their own
copyright files. Windows system libraries remain subject to the applicable
Microsoft terms.

## Market data

The software license does not grant rights to market data, provider accounts,
provider trademarks or redistribution of downloaded records. Users must comply
with each provider's terms, including Binance's for archives fetched by
`cli download`. The tracked test fixtures and the README screenshot use
synthetic prices, not a licensed market dataset.
