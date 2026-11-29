#!/bin/bash

set -e

if [[ -z $CC || -z $FREETYPE_SRC_DIR || -z $FREETYPE_INSTALL_DIR || \
      -z $LIBPNG_INSTALL_DIR || -z $ZLIB_INSTALL_DIR ]] ; then
    echo "FreeType, libpng and zlib build paths are required"
    exit 1
fi

if [[ -f $FREETYPE_INSTALL_DIR/include/freetype/config/ftoption.h ]] &&
        grep -q '^#define FT_CONFIG_OPTION_USE_PNG$' \
            "$FREETYPE_INSTALL_DIR/include/freetype/config/ftoption.h" ; then
    exit 0
fi
rm -rf "$FREETYPE_INSTALL_DIR"

pushd $FREETYPE_SRC_DIR

source_dir=$(pwd)
build_dir="$FREETYPE_INSTALL_DIR/build"
mkdir -p "$build_dir"

# FreeType prefers modules.cfg from the out-of-tree object directory.  Keep
# only the SFNT/TrueType/CFF drivers and their required raster/PostScript code.
cat > "$build_dir/modules.cfg" <<'EOF'
FONT_MODULES += truetype
FONT_MODULES += cff
FONT_MODULES += sfnt
HINTING_MODULES += pshinter
RASTER_MODULES += smooth
AUX_MODULES += psaux
AUX_MODULES += psnames
# The selected SFNT drivers call these helpers for embedded bitmaps, variable
# font instances, and compressed font tables.
BASE_EXTENSIONS += ftbitmap.c
BASE_EXTENSIONS += ftmm.c
AUX_MODULES += gzip
EOF

pushd "$build_dir"

export CC
export CFLAGS="-c -ggdb ${OPTIMIZE} -fno-omit-frame-pointer \
	-DFT_CONFIG_MODULES_H='<ftmodule.h>' \
	-DFT_CONFIG_OPTION_USE_PNG \
	-I$LIBPNG_INSTALL_DIR/include -I$ZLIB_INSTALL_DIR/include"
# The Unix backend invokes autotools and probes host libraries.  Its ANSI
# backend builds a static archive directly, avoiding accidental host deps.
cp "$source_dir/builds/ansi/ansi.mk" config.mk
make -f "$source_dir/Makefile" \
    TOP_DIR="$source_dir" OBJ_DIR="$build_dir" CC="$CC" AR="ar -D" \
    CFLAGS="$CFLAGS" -j "${JOBS:-1}"
ranlib -D libfreetype.a

mkdir -p "$FREETYPE_INSTALL_DIR/lib" \
         "$FREETYPE_INSTALL_DIR/include/freetype/config"
cp libfreetype.a "$FREETYPE_INSTALL_DIR/lib/"
cp "$source_dir/include/ft2build.h" "$FREETYPE_INSTALL_DIR/include/"
cp -R "$source_dir/include/freetype/." "$FREETYPE_INSTALL_DIR/include/freetype/"
cp ftmodule.h "$FREETYPE_INSTALL_DIR/include/freetype/config/"
sed -i 's@^/\* #define FT_CONFIG_OPTION_USE_PNG \*/@#define FT_CONFIG_OPTION_USE_PNG@' \
	"$FREETYPE_INSTALL_DIR/include/freetype/config/ftoption.h"

popd

popd
