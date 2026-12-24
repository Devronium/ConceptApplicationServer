# what flags you want to pass to the C compiler & linker
AM_CFLAGS = -O3 -fPIC @SHERPA_CFLAGS@
AM_CXXFLAGS = -O3 -fPIC @SHERPA_CFLAGS@ -std=c++17
AM_LDFLAGS = -shared
standard_lib_sherpa_so_LDADD = -lpthread @SHERPA_LIBS@

libexecdir=@libexecdir@/concept
libexec_PROGRAMS = standard.lib.sherpa.so
standard_lib_sherpa_so_SOURCES = stdlibrary.cpp stdlibrary.h main.cpp library.h pointer_list.h AnsiTypes.h
