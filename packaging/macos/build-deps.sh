#!/bin/bash
# ---------------------------------------------------------------------------
#  Build FeTerm's libraries from source for macOS, without Homebrew:
#
#      packaging/macos/build-deps.sh PREFIX
#
#  Used for Intel Macs, which Homebrew no longer builds bottles for: there,
#  `brew install` compiles LLVM, cmake, Python and the rest from source, far
#  longer than a CI job may run. This builds just the five libraries FeTerm
#  links (the same versions Homebrew ships), as shared libraries in PREFIX, with
#  Apple's clang. `make dmg` then bundles them like the Homebrew ones.
#
#  Needs: Xcode (clang, gperf), cmake, python3 (for meson and ninja, installed
#  into PREFIX/tools with pip) and pkg-config. Every tarball is pinned by
#  SHA-256 (checked against the upstream signature or checksum and against
#  Homebrew's formula when pinned). PREFIX is safe to cache: CI keys it on this
#  file, so changing a version rebuilds everything.
# ---------------------------------------------------------------------------
set -euo pipefail

die() { echo "build-deps: $*" >&2; exit 1; }

prefix=${1:-}
[[ -n $prefix && $prefix == /* ]] || die "usage: build-deps.sh /absolute/PREFIX"
[[ $(uname -s) == Darwin ]] || die "macOS only"

# name version url sha256
DEPS=(
    "libpng 1.6.59 https://download.sourceforge.net/libpng/libpng-1.6.59.tar.xz d80dd2a38a37f803cb9b6ac7b14bd6e74ddc3b654780a8380bdf93523fdb4389"
    "freetype 2.15.0 https://download.savannah.gnu.org/releases/freetype/freetype-2.15.0.tar.xz 93cd47eb719c325107f2d3cf087d06299e944c3b48a40b55537302304dea1dd5"
    "fontconfig 2.18.4 https://gitlab.freedesktop.org/api/v4/projects/890/packages/generic/fontconfig/2.18.4/fontconfig-2.18.4.tar.xz 95013637eff5f81d4871dd16cd098c273264c16d0f9f0b27cc43b81b2794bee3"
    "pcre2 10.50 https://github.com/PCRE2Project/pcre2/releases/download/pcre2-10.50/pcre2-10.50.tar.bz2 7fab184d17d8f24f52deb4eb3782af7484541913cbc75295c5d292b1cf9e1a1d"
    "SDL3 3.4.22 https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-3.4.22.tar.gz 60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427"
)
MESON_VERSION=1.13.0
NINJA_VERSION=1.13.2

export MACOSX_DEPLOYMENT_TARGET=${MACOS_MIN:-$(sw_vers -productVersion | cut -d. -f1).0}
export CC=${CC:-clang}
export CFLAGS="-O2 -mmacosx-version-min=$MACOSX_DEPLOYMENT_TARGET"
export LDFLAGS="-mmacosx-version-min=$MACOSX_DEPLOYMENT_TARGET -Wl,-headerpad_max_install_names"
# Our .pc files come first; zlib and expat are the system ones.
export PKG_CONFIG_PATH="$prefix/lib/pkgconfig"
jobs=$(sysctl -n hw.ncpu)

command -v cmake >/dev/null || die "cmake not found"
command -v pkg-config >/dev/null || die "pkg-config not found"
command -v python3 >/dev/null || die "python3 not found"

if [[ -f $prefix/.done ]]; then
    echo "== $prefix is already built"
    exit 0
fi
rm -rf "$prefix"
mkdir -p "$prefix/lib/pkgconfig" "$prefix/src"

# meson and ninja (for fontconfig), pinned, in their own venv.
python3 -m venv "$prefix/tools"
"$prefix/tools/bin/pip" install --quiet --disable-pip-version-check "meson==$MESON_VERSION" "ninja==$NINJA_VERSION"
export PATH="$prefix/tools/bin:$PATH"

# The SDK has zlib and expat but no .pc files for them; describe them unless
# pkg-config already knows them (Homebrew's pkg-config does).
sdk=$(xcrun --show-sdk-path)
for lib in zlib:z:1.2 expat:expat:2.0; do
    IFS=: read -r pc l v <<< "$lib"
    pkg-config --exists "$pc" && continue
    printf 'Name: %s\nDescription: system %s\nVersion: %s\nCflags: -I%s/usr/include\nLibs: -l%s\n' \
        "$pc" "$pc" "$v" "$sdk" "$l" > "$prefix/lib/pkgconfig/$pc.pc"
done

fetch() { # fetch URL SHA256 -> path of the checked tarball
    local url=$1 sum=$2 out
    out="$prefix/src/$(basename "$url")"
    curl -fsSL --proto '=https' --tlsv1.2 --retry 3 -o "$out" "$url" || die "download failed: $url"
    echo "$sum  $out" | shasum -a 256 -c --quiet - || die "checksum mismatch: $url"
    echo "$out"
}

cmake_build() { # cmake_build SRCDIR [cmake options...]
    local src=$1; shift
    cmake -S "$src" -B "$src/_build" -G "Unix Makefiles" -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_PREFIX_PATH="$prefix" -DCMAKE_INSTALL_NAME_DIR="$prefix/lib" \
        -DCMAKE_OSX_DEPLOYMENT_TARGET="$MACOSX_DEPLOYMENT_TARGET" -DCMAKE_FIND_FRAMEWORK=LAST \
        -DBUILD_SHARED_LIBS=ON "$@"
    cmake --build "$src/_build" -j"$jobs"
    cmake --install "$src/_build"
}

for dep in "${DEPS[@]}"; do
    read -r name version url sum <<< "$dep"
    echo "== $name $version"
    tarball=$(fetch "$url" "$sum")
    tar -xf "$tarball" -C "$prefix/src"
    src="$prefix/src/$name-$version"
    [[ -d $src ]] || die "unexpected layout in $(basename "$tarball")"
    case $name in
    libpng)
        cmake_build "$src" -DPNG_SHARED=ON -DPNG_STATIC=OFF -DPNG_TESTS=OFF -DPNG_TOOLS=OFF -DPNG_FRAMEWORK=OFF ;;
    freetype)
        # PNG for colour emoji (sbix/CBDT strikes); no HarfBuzz, Brotli or bzip2.
        cmake_build "$src" -DFT_REQUIRE_PNG=ON -DFT_REQUIRE_ZLIB=ON -DFT_DISABLE_HARFBUZZ=ON \
            -DFT_DISABLE_BROTLI=ON -DFT_DISABLE_BZIP2=ON ;;
    fontconfig)
        meson setup "$src/_build" "$src" --prefix="$prefix" --buildtype=release --default-library=shared \
            -Ddoc=disabled -Dnls=disabled -Dtests=disabled -Dtools=disabled -Dcache-build=disabled \
            -Dxml-backend=expat
        meson compile -C "$src/_build" -j "$jobs"
        meson install -C "$src/_build" ;;
    pcre2)
        cmake_build "$src" -DPCRE2_BUILD_PCRE2_8=ON -DPCRE2_SUPPORT_JIT=ON -DPCRE2_BUILD_PCRE2GREP=OFF \
            -DPCRE2_BUILD_TESTS=OFF -DBUILD_STATIC_LIBS=OFF ;;
    SDL3)
        cmake_build "$src" -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF \
            -DSDL_TEST_LIBRARY=OFF ;;
    esac
done

# Nothing may come from a Homebrew that happens to be installed.
if otool -L "$prefix"/lib/*.dylib | grep -E '^[[:space:]]+/(opt/homebrew|usr/local)/'; then
    die "a library links Homebrew's copy of a dependency"
fi
for pc in sdl3 libpcre2-8 freetype2 fontconfig; do
    pkg-config --exists "$pc" || die "$pc.pc missing after the build"
    printf '%-12s %s\n' "$pc" "$(pkg-config --modversion "$pc")"
done
rm -rf "$prefix/src"
touch "$prefix/.done"
echo "== built into $prefix"
