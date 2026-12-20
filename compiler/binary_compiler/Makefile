CONCEPTC ?= ./conceptc
# Build conceptc with any C99 compiler:  make        (or:  cc -O2 -o conceptc conceptc.c)
CC ?= cc
all: conceptc
rt_embed.h native_embed.h builtin_embed.h regex_embed.h async_embed.h: conceptc_rt.h conceptc_native.h conceptc_builtin.con conceptc_regex.h conceptc_async.h tools/embed.c
	$(CC) -O2 -o tools/embed tools/embed.c
	./tools/embed conceptc_rt.h rt_embed.h
	./tools/embed conceptc_native.h native_embed.h NATIVE_LINES
	./tools/embed conceptc_builtin.con builtin_embed.h BUILTIN_LINES
	./tools/embed conceptc_regex.h regex_embed.h REGEX_LINES
	./tools/embed conceptc_async.h async_embed.h ASYNC_LINES
conceptc: conceptc.c rt_embed.h native_embed.h builtin_embed.h regex_embed.h async_embed.h
	$(CC) -O2 -o conceptc conceptc.c
clean:
	rm -f conceptc
