# zlib, the inflate the Binance acquisition reads ZIP members with and the deflate its tests write them with: the
# release archive at its SHA-256 (cmake/dd-dependencies.json), compiled from its sources here rather than by zlib's own
# CMakeLists, which renames a header in the source tree. Windows offers no inflate an application may call, so zlib is
# built on every system alike. Every symbol is z_-prefixed (Z_PREFIX), so the system zlib that libcurl loads on Linux
# never meets this copy.

dd_dependency_arguments("${price_dependencies}" zlib price_zlib_acquisition)
FetchContent_Declare(price_zlib ${price_zlib_acquisition} SOURCE_SUBDIR no-cmake-project)
FetchContent_MakeAvailable(price_zlib)

set(price_zlib_sources adler32.c crc32.c deflate.c inffast.c inflate.c inftrees.c trees.c zutil.c)
list(TRANSFORM price_zlib_sources PREPEND "${price_zlib_SOURCE_DIR}/")

add_library(price_zlib STATIC ${price_zlib_sources})
target_include_directories(price_zlib SYSTEM PUBLIC "${price_zlib_SOURCE_DIR}")
target_compile_definitions(price_zlib PUBLIC Z_PREFIX)
# Upstream is not warning-clean at every compiler's highest level, and it is not price-app's to fix.
target_compile_options(price_zlib PRIVATE -w)
