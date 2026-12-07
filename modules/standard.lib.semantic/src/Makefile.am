# what flags you want to pass to the C compiler & linker
AM_CFLAGS = -Wall -std=c99 -O2 -fPIC -DPHRASE_VOCAB_EMBED
AM_CXXFLAGS = -Wall -O2 -fPIC -DPHRASE_VOCAB_EMBED
AM_LDFLAGS = -shared

# this lists the binaries to produce, the (non-PHONY, binary) targets in
# the previous manual Makefile
libexecdir=@libexecdir@/concept
libexec_PROGRAMS = standard.lib.semantic.so
standard_lib_semantic_so_SOURCES = stdlibrary.cpp stdlibrary.h main.cpp AnsiTypes.h phrase_curve.c
