# what flags you want to pass to the C compiler & linker
AM_CFLAGS = -Wall -std=c99 -O2 -fPIC
AM_CXXFLAGS = -Wall -O2 -fPIC
AM_LDFLAGS = -shared

# this lists the binaries to produce, the (non-PHONY, binary) targets in
# the previous manual Makefile
libexecdir=@libexecdir@/concept
libexec_PROGRAMS = standard.search.fulltext.so
standard_search_fulltext_so_SOURCES = stdlibrary.cpp stdlibrary.h main.cpp AnsiTypes.h fulltext.c stemmers/api.c stemmers/stem_norwegian.c stemmers/snowball_runtime.c stemmers/stem_polish.c stemmers/stem_arabic.c stemmers/stem_portuguese.c stemmers/stem_english.c stemmers/stem_romanian.c stemmers/stem_finnish.c stemmers/stem_russian.c stemmers/stem_french.c stemmers/stem_spanish.c stemmers/stem_german.c stemmers/stem_swedish.c stemmers/stem_hungarian.c stemmers/stem_turkish.c stemmers/stem_danish.c stemmers/stem_greek.c stemmers/stem_serbian.c stemmers/stem_czech.c stemmers/stem_dutch.c stemmers/stem_italian.c
