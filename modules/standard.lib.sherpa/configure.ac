AC_PREREQ(2.59)
AC_INIT(standard.lib.sherpa, 1.0)
AM_INIT_AUTOMAKE([foreign])
AC_CONFIG_SRCDIR([src/main.cpp])

AC_PROG_CXX
AC_PROG_CC

# pkg.m4 is needed by autoreconf (package pkg-config or pkgconf)
m4_ifndef([PKG_PROG_PKG_CONFIG], [m4_fatal([pkg.m4 not found, install pkg-config and run autoreconf again])])
PKG_PROG_PKG_CONFIG

# sherpa-onnx is located in this order:
#   1. --with-sherpa=DIR (folder that contains include/ and lib/)
#   2. pkg-config (sherpa-onnx.pc), or the SHERPA_CFLAGS / SHERPA_LIBS variables
#   3. /usr/local
AC_ARG_WITH([sherpa], [AS_HELP_STRING([--with-sherpa=DIR], [sherpa-onnx folder, overrides pkg-config])], [], [with_sherpa=])
AS_CASE([$with_sherpa], [yes|no], [with_sherpa=])

AC_DEFUN([SHERPA_FROM_DIR], [
    SHERPA_CFLAGS="-I$1/include"
    SHERPA_LIBS="-L$1/lib -Wl,-rpath,$1/lib -lsherpa-onnx-c-api -lonnxruntime"
])

AS_IF([test -n "$with_sherpa"], [
    SHERPA_FROM_DIR([$with_sherpa])
], [
    # sherpa-onnx installs its .pc file in the prefix itself, not in lib/pkgconfig
    PKG_CONFIG_PATH="${PKG_CONFIG_PATH:+$PKG_CONFIG_PATH:}/usr/local"
    export PKG_CONFIG_PATH
    PKG_CHECK_MODULES([SHERPA], [sherpa-onnx], [], [
        AC_MSG_NOTICE([sherpa-onnx.pc not found, using /usr/local])
        SHERPA_FROM_DIR([/usr/local])
    ])
])
AC_SUBST([SHERPA_CFLAGS])
AC_SUBST([SHERPA_LIBS])

AC_CONFIG_FILES([Makefile
                 src/Makefile])
AC_OUTPUT
