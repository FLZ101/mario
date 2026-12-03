#!/bin/bash

set -e

if [[ -z $CC || -z $BASH_SRC_DIR || -z $BASH_INSTALL_DIR || -z $NCURSES_INSTALL_DIR ]] ; then
    echo "CC, BASH_SRC_DIR, BASH_INSTALL_DIR and NCURSES_INSTALL_DIR are not all set"
    exit 1
fi

source_dir=$(realpath "$BASH_SRC_DIR")
build_dir="$source_dir/mario"
rm -rf "$build_dir" "$BASH_INSTALL_DIR"
mkdir "$build_dir"
pushd "$build_dir"

ac_cv_func_wcwidth=yes \
ac_cv_func_pselect=no \
bash_cv_wcwidth_broken=no \
bash_cv_getcwd_malloc=yes \
bash_cv_func_sigsetjmp=present \
bash_cv_printf_a_format=yes \
bash_cv_job_control_missing=present \
bash_cv_sys_named_pipes=present \
bash_cv_dev_fd=absent \
bash_cv_unusable_rtsigs=no \
bash_cv_termcap_lib=libncurses \
CPPFLAGS="-I${NCURSES_INSTALL_DIR}/include -I${NCURSES_INSTALL_DIR}/include/ncursesw" \
LDFLAGS="-static -L${NCURSES_INSTALL_DIR}/lib" \
"$source_dir/configure" \
    --build="$(sh "$source_dir/support/config.guess")" --host=i686-linux-musl \
    --prefix=/usr \
    --without-bash-malloc --without-installed-readline \
    --with-curses --enable-static-link --enable-readline --enable-history \
    --enable-bang-history --enable-progcomp --enable-multibyte \
    --enable-job-control --enable-alias --enable-arith-for-command \
    --enable-array-variables --enable-brace-expansion \
    --enable-casemod-attributes --enable-casemod-expansions \
    --enable-command-timing --enable-cond-command --enable-cond-regexp \
    --enable-directory-stack --enable-dparen-arithmetic --enable-extended-glob \
    --enable-help-builtin --enable-prompt-string-decoding \
    --disable-nls --disable-net-redirections \
    CC="$CC" LD="$CC" AR=ar RANLIB=ranlib \
    CC_FOR_BUILD=gcc CFLAGS_FOR_BUILD="-O2 -std=gnu11" \
    CFLAGS="-ggdb ${OPTIMIZE:--O0} -fno-omit-frame-pointer -std=gnu11"

make LD="$CC" CC_FOR_BUILD=gcc -j "${JOBS:-1}" bash
install -Dm755 bash "$BASH_INSTALL_DIR/bin/bash"

popd
