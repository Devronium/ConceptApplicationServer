/* regular expressions: the engine of the interpreter (builtin/regexp.c, ISC license), used only by programs that use RegExp */
#include <setjmp.h>
#include <stdint.h>

typedef struct Reprog Reprog;
typedef struct Resub Resub;

static Reprog *JS_regcomp(const char *pattern, int cflags, const char **errorp);
static int JS_regexec(Reprog *prog, const char *string, Resub *sub, int eflags);
static void JS_regfree(Reprog *prog);
static int JS_reglastindex(Reprog *prog);
static void JS_setreglastindex(Reprog *prog, int offset);

enum {
	/* regcomp flags */
	REG_ICASE = 1,
	REG_NEWLINE = 2,
	REG_GLOBAL = 8,

	/* regexec flags */
	REG_NOTBOL = 4,

	/* limits */
	REG_MAXSUB = 32
};

struct Resub {
	unsigned int nsub;
	struct {
		const char *sp;
		const char *ep;
	} sub[REG_MAXSUB];
};





#define nelem(a) (sizeof (a) / sizeof (a)[0])

typedef unsigned int Rune;

/* Unicode support. Strings are UTF-8; a byte sequence that is not valid UTF-8 is read as single bytes (Latin-1 values), so old
   binary data still works. Case mapping covers Latin (including Romanian), Greek, Cyrillic, Armenian and fullwidth letters. */

static int re_isalpharune(Rune c)
{
	if (c < 128)
		return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
	return c == 0xAA || c == 0xB5 || c == 0xBA ||
		(c >= 0xC0 && c <= 0x24F && c != 0xD7 && c != 0xF7) ||
		(c >= 0x250 && c <= 0x2AF) ||
		(c >= 0x370 && c <= 0x3FF && c != 0x375 && c != 0x37E && c != 0x384 && c != 0x385 && c != 0x387) ||
		(c >= 0x400 && c <= 0x481) || (c >= 0x48A && c <= 0x52F) ||
		(c >= 0x531 && c <= 0x556) || (c >= 0x561 && c <= 0x587) ||
		(c >= 0x5D0 && c <= 0x5EA) || (c >= 0x620 && c <= 0x64A) || (c >= 0x671 && c <= 0x6D3) ||
		(c >= 0x904 && c <= 0x939) || (c >= 0xE01 && c <= 0xE30) ||
		(c >= 0x10A0 && c <= 0x10FF) || (c >= 0x1100 && c <= 0x11FF) ||
		(c >= 0x1E00 && c <= 0x1FFF) || (c >= 0x2C00 && c <= 0x2DFF) ||
		(c >= 0x3041 && c <= 0x3096) || (c >= 0x30A1 && c <= 0x30FA) || (c >= 0x3105 && c <= 0x312F) ||
		(c >= 0x3400 && c <= 0x4DBF) || (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0xAC00 && c <= 0xD7A3) ||
		(c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF21 && c <= 0xFF3A) || (c >= 0xFF41 && c <= 0xFF5A) ||
		(c >= 0xFF66 && c <= 0xFFDC) || (c >= 0x20000 && c <= 0x2FA1F);
}

/* The 0x300-0x36F combining marks and the digits of other scripts are parts of words too. */
static int re_iswordrune(Rune c)
{
	if (c < 128)
		return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
	return re_isalpharune(c) || (c >= 0x300 && c <= 0x36F) || (c >= 0x660 && c <= 0x669) || (c >= 0x966 && c <= 0x96F) ||
		(c >= 0xFF10 && c <= 0xFF19) || c == 0x200C || c == 0x200D;
}

static Rune re_toupperrune(Rune c)
{
	if (c < 128) {
		if (c >= 'a' && c <= 'z')
			return c - 'a' + 'A';
		return c;
	}
	if (c < 0x100) {
		if (c == 0xB5) return 0x39C;
		if (c == 0xFF) return 0x178;
		if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return c - 32;
		return c;
	}
	if (c < 0x250) {
		if (c == 0x131) return 'I';
		if (c == 0x17F) return 'S';
		if ((c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177) || (c >= 0x1DE && c <= 0x1EF) ||
			(c >= 0x1F8 && c <= 0x21F) || (c >= 0x222 && c <= 0x233) || (c >= 0x246 && c <= 0x24F))
			return c & 1 ? c - 1 : c;
		if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E) || (c >= 0x1CD && c <= 0x1DC))
			return c & 1 ? c : c - 1;
		return c;
	}
	if (c >= 0x370 && c < 0x400) {
		if (c == 0x3C2) return 0x3A3;
		if (c >= 0x3B1 && c <= 0x3CB) return c - 32;
		if (c == 0x3AC) return 0x386;
		if (c >= 0x3AD && c <= 0x3AF) return c - 37;
		if (c == 0x3CC) return 0x38C;
		if (c == 0x3CD || c == 0x3CE) return c - 63;
		if (c >= 0x3D8 && c <= 0x3EF) return c & 1 ? c - 1 : c;
		return c;
	}
	if (c >= 0x400 && c < 0x530) {
		if (c >= 0x430 && c <= 0x44F) return c - 32;
		if (c >= 0x450 && c <= 0x45F) return c - 80;
		if ((c >= 0x460 && c <= 0x481) || (c >= 0x48A && c <= 0x4BF) || (c >= 0x4D0 && c <= 0x52F))
			return c & 1 ? c - 1 : c;
		if (c >= 0x4C1 && c <= 0x4CE) return c & 1 ? c : c - 1;
		if (c == 0x4CF) return 0x4C0;
		return c;
	}
	if (c >= 0x561 && c <= 0x586) return c - 48;
	if (c >= 0x1E00 && c <= 0x1EFF) {
		if (c >= 0x1E96 && c <= 0x1E9F) return c;
		return c & 1 ? c - 1 : c;
	}
	if (c >= 0xFF41 && c <= 0xFF5A) return c - 32;
	return c;
}

/* the inverse of re_toupperrune() for the same alphabets (only used to compare case insensitively) */
static Rune re_tolowerrune(Rune c)
{
	if (c < 128) {
		if (c >= 'A' && c <= 'Z')
			return c - 'A' + 'a';
		return c;
	}
	if (c < 0x100) {
		if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 32;
		return c;
	}
	if (c < 0x250) {
		if (c == 0x178) return 0xFF;
		if (c == 0x130) return 'i';
		if ((c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177) || (c >= 0x1DE && c <= 0x1EF) ||
			(c >= 0x1F8 && c <= 0x21F) || (c >= 0x222 && c <= 0x233) || (c >= 0x246 && c <= 0x24F))
			return c & 1 ? c : c + 1;
		if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E) || (c >= 0x1CD && c <= 0x1DC))
			return c & 1 ? c + 1 : c;
		return c;
	}
	if (c >= 0x370 && c < 0x400) {
		if (c >= 0x391 && c <= 0x3AB && c != 0x3A2) return c + 32;
		if (c == 0x386) return 0x3AC;
		if (c >= 0x388 && c <= 0x38A) return c + 37;
		if (c == 0x38C) return 0x3CC;
		if (c == 0x38E || c == 0x38F) return c + 63;
		if (c >= 0x3D8 && c <= 0x3EF) return c & 1 ? c : c + 1;
		return c;
	}
	if (c >= 0x400 && c < 0x530) {
		if (c >= 0x410 && c <= 0x42F) return c + 32;
		if (c >= 0x400 && c <= 0x40F) return c + 80;
		if ((c >= 0x460 && c <= 0x481) || (c >= 0x48A && c <= 0x4BF) || (c >= 0x4D0 && c <= 0x52F))
			return c & 1 ? c : c + 1;
		if (c >= 0x4C1 && c <= 0x4CE) return c & 1 ? c + 1 : c;
		if (c == 0x4C0) return 0x4CF;
		return c;
	}
	if (c >= 0x531 && c <= 0x556) return c + 48;
	if (c >= 0x1E00 && c <= 0x1EFF) {
		if (c >= 0x1E96 && c <= 0x1E9F) return c;
		return c & 1 ? c : c + 1;
	}
	if (c >= 0xFF21 && c <= 0xFF3A) return c + 32;
	return c;
}

/* Decodes the UTF-8 character at s into *r and returns its length in bytes (1 at the end of the string and for invalid input). */
static int re_chartorune(Rune *r, const char *s)
{
	const unsigned char *u = (const unsigned char *)s;
	unsigned int c = u[0];
	if (c < 0x80) {
		*r = c;
		return 1;
	}
	if (c >= 0xC2 && c <= 0xDF && (u[1] & 0xC0) == 0x80) {
		*r = ((c & 0x1F) << 6) | (u[1] & 0x3F);
		return 2;
	}
	if (c >= 0xE0 && c <= 0xEF && (u[1] & 0xC0) == 0x80 && (u[2] & 0xC0) == 0x80) {
		unsigned int v = ((c & 0x0F) << 12) | ((u[1] & 0x3F) << 6) | (u[2] & 0x3F);
		if (v >= 0x800 && (v < 0xD800 || v > 0xDFFF)) {
			*r = v;
			return 3;
		}
	}
	if (c >= 0xF0 && c <= 0xF4 && (u[1] & 0xC0) == 0x80 && (u[2] & 0xC0) == 0x80 && (u[3] & 0xC0) == 0x80) {
		unsigned int v = ((c & 0x07) << 18) | ((u[1] & 0x3F) << 12) | ((u[2] & 0x3F) << 6) | (u[3] & 0x3F);
		if (v >= 0x10000 && v <= 0x10FFFF) {
			*r = v;
			return 4;
		}
	}
	*r = c;
	return 1;
}

/* The character that ends right before sp (not before bol). */
static Rune re_prevrune(const char *bol, const char *sp)
{
	const char *p = sp;
	Rune r;
	int n = 0;
	while (p > bol && n < 4 && (((unsigned char)p[-1]) & 0xC0) == 0x80) {
		p--;
		n++;
	}
	if (p > bol && (((unsigned char)p[-1]) & 0xC0) != 0x80)
		p--;
	else if (n)
		p = sp - 1; /* stray continuation bytes: one byte */
	if (re_chartorune(&r, p) != sp - p) {
		r = (unsigned char)sp[-1];
	}
	return r;
}

#define REPINF 255
#define MAXTHREAD 1000
#define MAXSUB REG_MAXSUB

typedef struct Reclass Reclass;
typedef struct Renode Renode;
typedef struct Reinst Reinst;
typedef struct Rethread Rethread;

struct Reclass {
	int word;	/* 1: contains \w (all the word characters), 2: \W, 4: \s, 8: \S */
	Rune *end;
	Rune spans[64];
};

struct Reprog {
	Reinst *start, *end;
	int flags;
    int lastIndex;
	unsigned int nsub;
	Reclass cclass[16];
};

struct reg_thread_data {
	Reprog *prog;
	Renode *pstart, *pend;

	const char *source;
	unsigned int ncclass;
	unsigned int nsub;
	Renode *sub[MAXSUB];

	int lookahead;
	Rune yychar;
	Reclass *yycc;
	int yymin, yymax;

	const char *error;
	jmp_buf kaboom;
};


static void re_die(struct reg_thread_data *g, const char *message)
{
	g->error = message;
	longjmp(g->kaboom, 1);
}

static Rune re_canon(Rune c)
{
	Rune u = re_toupperrune(c);
	if (c >= 128 && u < 128)
		return c;
	return u;
}

/* Scan */

enum {
	L_CHAR = 256,
	L_CCLASS,	/* character class */
	L_NCCLASS,	/* negative character class */
	L_NC,		/* "(?:" no capture */
	L_PLA,		/* "(?=" positive lookahead */
	L_NLA,		/* "(?!" negative lookahead */
	L_WORD,		/* "\b" word boundary */
	L_NWORD,	/* "\B" non-word boundary */
	L_REF,		/* "\1" back-reference */
	L_COUNT		/* {M,N} */
};

static int re_hex(struct reg_thread_data *g, int c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 0xA;
	if (c >= 'A' && c <= 'F') return c - 'A' + 0xA;
	re_die(g, "invalid escape sequence");
	return 0;
}

static int re_dec(struct reg_thread_data *g, int c)
{
	if (c >= '0' && c <= '9') return c - '0';
	re_die(g, "invalid quantifier");
	return 0;
}

#define ESCAPES "BbDdSsWw^$\\.*+?()[]{}|0123456789"

static int re_nextrune(struct reg_thread_data *g)
{
	g->source += re_chartorune(&g->yychar, g->source);
	if (g->yychar == '\\') {
		g->source += re_chartorune(&g->yychar, g->source);
		switch (g->yychar) {
		case 0: re_die(g, "unterminated escape sequence");
		case 'f': g->yychar = '\f'; return 0;
		case 'n': g->yychar = '\n'; return 0;
		case 'r': g->yychar = '\r'; return 0;
		case 't': g->yychar = '\t'; return 0;
		case 'v': g->yychar = '\v'; return 0;
		case 'c':
			if (!*g->source)
				re_die(g, "unterminated escape sequence");
			g->yychar = (*g->source++) & 31;
			return 0;
		case 'x':
			g->yychar = re_hex(g, *g->source++) << 4;
			g->yychar += re_hex(g, *g->source++);
			if (g->yychar == 0) {
				g->yychar = '0';
				return 1;
			}
			return 0;
		case 'u':
			if (*g->source == '{') { /* \u{1F600}: any code point */
				g->source++;
				g->yychar = re_hex(g, *g->source++);
				while (*g->source != '}') {
					g->yychar = g->yychar * 16 + re_hex(g, *g->source++);
					if (g->yychar > 0x10FFFF)
						re_die(g, "invalid escape sequence");
				}
				g->source++;
			} else {
				g->yychar = re_hex(g, *g->source++) << 12;
				g->yychar += re_hex(g, *g->source++) << 8;
				g->yychar += re_hex(g, *g->source++) << 4;
				g->yychar += re_hex(g, *g->source++);
				if (g->yychar >= 0xD800 && g->yychar <= 0xDBFF && g->source[0] == '\\' && g->source[1] == 'u') { /* surrogate pair */
					const char *save = g->source;
					Rune lo;
					g->source += 2;
					lo = re_hex(g, *g->source++) << 12;
					lo += re_hex(g, *g->source++) << 8;
					lo += re_hex(g, *g->source++) << 4;
					lo += re_hex(g, *g->source++);
					if (lo >= 0xDC00 && lo <= 0xDFFF)
						g->yychar = 0x10000 + ((g->yychar - 0xD800) << 10) + (lo - 0xDC00);
					else
						g->source = save;
				}
			}
			if (g->yychar == 0) {
				g->yychar = '0';
				return 1;
			}
			return 0;
		}
		if (g->yychar < 128 && strchr(ESCAPES, g->yychar))
			return 1;
		if (re_isalpharune(g->yychar) || g->yychar == '_') /* check identity escape */
			re_die(g, "invalid escape character");
		return 0;
	}
	return 0;
}

static int re_lexcount(struct reg_thread_data *g)
{
	g->yychar = *g->source++;

	g->yymin = re_dec(g, g->yychar);
	g->yychar = *g->source++;
	while (g->yychar != ',' && g->yychar != '}') {
		g->yymin = g->yymin * 10 + re_dec(g, g->yychar);
		g->yychar = *g->source++;
	}
	if (g->yymin >= REPINF)
		re_die(g, "numeric overflow");

	if (g->yychar == ',') {
		g->yychar = *g->source++;
		if (g->yychar == '}') {
			g->yymax = REPINF;
		} else {
			g->yymax = re_dec(g, g->yychar);
			g->yychar = *g->source++;
			while (g->yychar != '}') {
				g->yymax = g->yymax * 10 + re_dec(g, g->yychar);
				g->yychar = *g->source++;
			}
			if (g->yymax >= REPINF)
				re_die(g, "numeric overflow");
		}
	} else {
		g->yymax = g->yymin;
	}

	return L_COUNT;
}

static void re_newcclass(struct reg_thread_data *g)
{
	if (g->ncclass >= nelem(g->prog->cclass))
		re_die(g, "too many character classes");
	g->yycc = g->prog->cclass + g->ncclass++;
	g->yycc->end = g->yycc->spans;
	g->yycc->word = 0;
}

static void re_addrange(struct reg_thread_data *g, Rune a, Rune b)
{
	if (a > b)
		re_die(g, "invalid character class range");
	if (g->yycc->end + 2 == g->yycc->spans + nelem(g->yycc->spans))
		re_die(g, "too many character class ranges");
	*g->yycc->end++ = a;
	*g->yycc->end++ = b;
}

static void re_addranges_d(struct reg_thread_data *g)
{
	re_addrange(g, '0', '9');
}

static void re_addranges_D(struct reg_thread_data *g)
{
	re_addrange(g, 0, '0'-1);
	re_addrange(g, '9'+1, 0x10FFFF);
}

/* \s and \S are flags of the class too (see isspacerune); a negated range list would not fit in the class */
static void re_addranges_s(struct reg_thread_data *g)
{
	g->yycc->word |= 4;
}

static void re_addranges_S(struct reg_thread_data *g)
{
	g->yycc->word |= 8;
}

/* \w and \W are not stored as ranges: the class just remembers them (see iswordrune) */
static void re_addranges_w(struct reg_thread_data *g)
{
	g->yycc->word |= 1;
}

static void re_addranges_W(struct reg_thread_data *g)
{
	g->yycc->word |= 2;
}

static int re_lexclass(struct reg_thread_data *g)
{
	int type = L_CCLASS;
	int quoted, havesave, havedash;
	Rune save = 0;

	re_newcclass(g);

	quoted = re_nextrune(g);
	if (!quoted && g->yychar == '^') {
		type = L_NCCLASS;
		quoted = re_nextrune(g);
	}

	havesave = havedash = 0;
	for (;;) {
		if (g->yychar == 0)
			re_die(g, "unterminated character class");
		if (!quoted && g->yychar == ']')
			break;

		if (!quoted && g->yychar == '-') {
			if (havesave) {
				if (havedash) {
					re_addrange(g, save, '-');
					havesave = havedash = 0;
				} else {
					havedash = 1;
				}
			} else {
				save = '-';
				havesave = 1;
			}
		} else if (quoted && g->yychar < 128 && g->yychar && strchr("DSWdsw", g->yychar)) {
			if (havesave) {
				re_addrange(g, save, save);
				if (havedash)
					re_addrange(g, '-', '-');
			}
			switch (g->yychar) {
			case 'd': re_addranges_d(g); break;
			case 's': re_addranges_s(g); break;
			case 'w': re_addranges_w(g); break;
			case 'D': re_addranges_D(g); break;
			case 'S': re_addranges_S(g); break;
			case 'W': re_addranges_W(g); break;
			}
			havesave = havedash = 0;
		} else {
			if (quoted) {
				if (g->yychar == 'b')
					g->yychar = '\b';
				else if (g->yychar == '0')
					g->yychar = 0;
				/* else identity escape */
			}
			if (havesave) {
				if (havedash) {
					re_addrange(g, save, g->yychar);
					havesave = havedash = 0;
				} else {
					re_addrange(g, save, save);
					save = g->yychar;
				}
			} else {
				save = g->yychar;
				havesave = 1;
			}
		}

		quoted = re_nextrune(g);
	}

	if (havesave) {
		re_addrange(g, save, save);
		if (havedash)
			re_addrange(g, '-', '-');
	}

	return type;
}

static int re_lex(struct reg_thread_data *g)
{
	int quoted = re_nextrune(g);
	if (quoted) {
		switch (g->yychar) {
		case 'b': return L_WORD;
		case 'B': return L_NWORD;
		case 'd': re_newcclass(g); re_addranges_d(g); return L_CCLASS;
		case 's': re_newcclass(g); re_addranges_s(g); return L_CCLASS;
		case 'w': re_newcclass(g); re_addranges_w(g); return L_CCLASS;
		case 'D': re_newcclass(g); re_addranges_d(g); return L_NCCLASS;
		case 'S': re_newcclass(g); re_addranges_s(g); return L_NCCLASS;
		case 'W': re_newcclass(g); re_addranges_w(g); return L_NCCLASS;
		case '0': g->yychar = 0; return L_CHAR;
		}
		if (g->yychar >= '0' && g->yychar <= '9') {
			g->yychar -= '0';
			if (*g->source >= '0' && *g->source <= '9')
				g->yychar = g->yychar * 10 + *g->source++ - '0';
			return L_REF;
		}
		return L_CHAR;
	}

	switch (g->yychar) {
	case 0:
	case '$': case ')': case '*': case '+':
	case '.': case '?': case '^': case '|':
		return g->yychar;
	}

	if (g->yychar == '{')
		return re_lexcount(g);
	if (g->yychar == '[')
		return re_lexclass(g);
	if (g->yychar == '(') {
		if (g->source[0] == '?') {
			if (g->source[1] == ':') {
				g->source += 2;
				return L_NC;
			}
			if (g->source[1] == '=') {
				g->source += 2;
				return L_PLA;
			}
			if (g->source[1] == '!') {
				g->source += 2;
				return L_NLA;
			}
		}
		return '(';
	}

	return L_CHAR;
}

/* Parse */

enum {
	P_CAT, P_ALT, P_REP,
	P_BOL, P_EOL, P_WORD, P_NWORD,
	P_PAR, P_PLA, P_NLA,
	P_ANY, P_CHAR, P_CCLASS, P_NCCLASS,
	P_REF
};

struct Renode {
	unsigned char type;
	unsigned char ng, m, n;
	Rune c;
	Reclass *cc;
	Renode *x;
	Renode *y;
};

static Renode *re_newnode(struct reg_thread_data *g, int type)
{
	Renode *node = g->pend++;
	node->type = type;
	node->cc = NULL;
	node->c = 0;
	node->ng = 0;
	node->m = 0;
	node->n = 0;
	node->x = node->y = NULL;
	return node;
}

static int re_empty(Renode *node)
{
	if (!node) return 1;
	switch (node->type) {
	default: return 1;
	case P_CAT: return re_empty(node->x) && re_empty(node->y);
	case P_ALT: return re_empty(node->x) || re_empty(node->y);
	case P_REP: return re_empty(node->x) || node->m == 0;
	case P_PAR: return re_empty(node->x);
	case P_REF: return re_empty(node->x);
	case P_ANY: case P_CHAR: case P_CCLASS: case P_NCCLASS: return 0;
	}
}

static Renode *re_newrep(struct reg_thread_data *g, Renode *atom, int ng, int min, int max)
{
	Renode *rep = re_newnode(g, P_REP);
	if (max == REPINF && re_empty(atom))
		re_die(g, "infinite loop matching the empty string");
	rep->ng = ng;
	rep->m = min;
	rep->n = max;
	rep->x = atom;
	return rep;
}

static void re_next(struct reg_thread_data *g)
{
	g->lookahead = re_lex(g);
}

static int re_accept(struct reg_thread_data *g, int t)
{
	if (g->lookahead == t) {
		re_next(g);
		return 1;
	}
	return 0;
}

static Renode *re_parsealt(struct reg_thread_data *g);

static Renode *re_parseatom(struct reg_thread_data *g)
{
	Renode *atom;
	if (g->lookahead == L_CHAR) {
		atom = re_newnode(g, P_CHAR);
		atom->c = g->yychar;
		re_next(g);
		return atom;
	}
	if (g->lookahead == L_CCLASS) {
		atom = re_newnode(g, P_CCLASS);
		atom->cc = g->yycc;
		re_next(g);
		return atom;
	}
	if (g->lookahead == L_NCCLASS) {
		atom = re_newnode(g, P_NCCLASS);
		atom->cc = g->yycc;
		re_next(g);
		return atom;
	}
	if (g->lookahead == L_REF) {
		atom = re_newnode(g, P_REF);
		if (g->yychar == 0 || g->yychar > g->nsub || !g->sub[g->yychar])
			re_die(g, "invalid back-reference");
		atom->n = g->yychar;
		atom->x = g->sub[g->yychar];
		re_next(g);
		return atom;
	}
	if (re_accept(g, '.'))
		return re_newnode(g, P_ANY);
	if (re_accept(g, '(')) {
		atom = re_newnode(g, P_PAR);
		if (g->nsub == MAXSUB)
			re_die(g, "too many captures");
		atom->n = g->nsub++;
		atom->x = re_parsealt(g);
		g->sub[atom->n] = atom;
		if (!re_accept(g, ')'))
			re_die(g, "unmatched '('");
		return atom;
	}
	if (re_accept(g, L_NC)) {
		atom = re_parsealt(g);
		if (!re_accept(g, ')'))
			re_die(g, "unmatched '('");
		return atom;
	}
	if (re_accept(g, L_PLA)) {
		atom = re_newnode(g, P_PLA);
		atom->x = re_parsealt(g);
		if (!re_accept(g, ')'))
			re_die(g, "unmatched '('");
		return atom;
	}
	if (re_accept(g, L_NLA)) {
		atom = re_newnode(g, P_NLA);
		atom->x = re_parsealt(g);
		if (!re_accept(g, ')'))
			re_die(g, "unmatched '('");
		return atom;
	}
	re_die(g, "syntax error");
	return NULL;
}

static Renode *re_parserep(struct reg_thread_data *g)
{
	Renode *atom;

	if (re_accept(g, '^')) return re_newnode(g, P_BOL);
	if (re_accept(g, '$')) return re_newnode(g, P_EOL);
	if (re_accept(g, L_WORD)) return re_newnode(g, P_WORD);
	if (re_accept(g, L_NWORD)) return re_newnode(g, P_NWORD);

	atom = re_parseatom(g);
	if (g->lookahead == L_COUNT) {
		int min = g->yymin, max = g->yymax;
		re_next(g);
		if (max < min)
			re_die(g, "invalid quantifier");
		return re_newrep(g, atom, re_accept(g, '?'), min, max);
	}
	if (re_accept(g, '*')) return re_newrep(g, atom, re_accept(g, '?'), 0, REPINF);
	if (re_accept(g, '+')) return re_newrep(g, atom, re_accept(g, '?'), 1, REPINF);
	if (re_accept(g, '?')) return re_newrep(g, atom, re_accept(g, '?'), 0, 1);
	return atom;
}

static Renode *re_parsecat(struct reg_thread_data *g)
{
	Renode *cat, *x;
	if (g->lookahead && g->lookahead != '|' && g->lookahead != ')') {
		cat = re_parserep(g);
		while (g->lookahead && g->lookahead != '|' && g->lookahead != ')') {
			x = cat;
			cat = re_newnode(g, P_CAT);
			cat->x = x;
			cat->y = re_parserep(g);
		}
		return cat;
	}
	return NULL;
}

static Renode *re_parsealt(struct reg_thread_data *g)
{
	Renode *alt, *x;
	alt = re_parsecat(g);
	while (re_accept(g, '|')) {
		x = alt;
		alt = re_newnode(g, P_ALT);
		alt->x = x;
		alt->y = re_parsecat(g);
	}
	return alt;
}

/* Compile */

enum {
	I_END, I_JUMP, I_SPLIT, I_PLA, I_NLA,
	I_ANYNL, I_ANY, I_CHAR, I_CCLASS, I_NCCLASS, I_REF,
	I_BOL, I_EOL, I_WORD, I_NWORD,
	I_LPAR, I_RPAR
};

struct Reinst {
	unsigned char opcode;
	unsigned char n;
	Rune c;
	Reclass *cc;
	Reinst *x;
	Reinst *y;
};

/* the size of the compiled program; MAXPROG bounds it, also against overflow (nested repetitions multiply) */
#define MAXPROG (64 << 10)
static unsigned int re_count(struct reg_thread_data *g, Renode *node)
{
	unsigned int min, max, n;
	if (!node) return 0;
	switch (node->type) {
	default: return 1;
	case P_CAT: n = re_count(g, node->x) + re_count(g, node->y); break;
	case P_ALT: n = re_count(g, node->x) + re_count(g, node->y) + 2; break;
	case P_REP:
		min = node->m;
		max = node->n;
		n = re_count(g, node->x);
		if (min == max) n = n * min;
		else if (max < REPINF) n = n * max + (max - min);
		else n = n * (min + 1) + 2;
		break;
	case P_PAR: n = re_count(g, node->x) + 2; break;
	case P_PLA: n = re_count(g, node->x) + 2; break;
	case P_NLA: n = re_count(g, node->x) + 2; break;
	}
	if (n > MAXPROG) re_die(g, "regular expression too big");
	return n;
}

static Reinst *re_emit(Reprog *prog, int opcode)
{
	Reinst *inst = prog->end++;
	inst->opcode = opcode;
	inst->n = 0;
	inst->c = 0;
	inst->cc = NULL;
	inst->x = inst->y = NULL;
	return inst;
}

static void re_compile(Reprog *prog, Renode *node)
{
	Reinst *inst, *split, *jump;
	unsigned int i;

	if (!node)
		return;

	inst = NULL;
	split = NULL;
	jump = NULL;

	switch (node->type) {
	case P_CAT:
		re_compile(prog, node->x);
		re_compile(prog, node->y);
		break;

	case P_ALT:
		split = re_emit(prog, I_SPLIT);
		re_compile(prog, node->x);
		jump = re_emit(prog, I_JUMP);
		re_compile(prog, node->y);
		split->x = split + 1;
		split->y = jump + 1;
		jump->x = prog->end;
		break;

	case P_REP:
		for (i = 0; i < node->m; ++i) {
			inst = prog->end;
			re_compile(prog, node->x);
		}
		if (node->m == node->n)
			break;
		if (node->n < REPINF) {
			for (i = node->m; i < node->n; ++i) {
				split = re_emit(prog, I_SPLIT);
				re_compile(prog, node->x);
				if (node->ng) {
					split->y = split + 1;
					split->x = prog->end;
				} else {
					split->x = split + 1;
					split->y = prog->end;
				}
			}
		} else if (node->m == 0) {
			split = re_emit(prog, I_SPLIT);
			re_compile(prog, node->x);
			jump = re_emit(prog, I_JUMP);
			if (node->ng) {
				split->y = split + 1;
				split->x = prog->end;
			} else {
				split->x = split + 1;
				split->y = prog->end;
			}
			jump->x = split;
		} else {
			split = re_emit(prog, I_SPLIT);
			if (node->ng) {
				split->y = inst;
				split->x = prog->end;
			} else {
				split->x = inst;
				split->y = prog->end;
			}
		}
		break;

	case P_BOL: re_emit(prog, I_BOL); break;
	case P_EOL: re_emit(prog, I_EOL); break;
	case P_WORD: re_emit(prog, I_WORD); break;
	case P_NWORD: re_emit(prog, I_NWORD); break;

	case P_PAR:
		inst = re_emit(prog, I_LPAR);
		inst->n = node->n;
		re_compile(prog, node->x);
		inst = re_emit(prog, I_RPAR);
		inst->n = node->n;
		break;
	case P_PLA:
		split = re_emit(prog, I_PLA);
		re_compile(prog, node->x);
		re_emit(prog, I_END);
		split->x = split + 1;
		split->y = prog->end;
		break;
	case P_NLA:
		split = re_emit(prog, I_NLA);
		re_compile(prog, node->x);
		re_emit(prog, I_END);
		split->x = split + 1;
		split->y = prog->end;
		break;

	case P_ANY:
		re_emit(prog, I_ANY);
		break;
	case P_CHAR:
		inst = re_emit(prog, I_CHAR);
		inst->c = (prog->flags & REG_ICASE) ? re_canon(node->c) : node->c;
		break;
	case P_CCLASS:
		inst = re_emit(prog, I_CCLASS);
		inst->cc = node->cc;
		break;
	case P_NCCLASS:
		inst = re_emit(prog, I_NCCLASS);
		inst->cc = node->cc;
		break;
	case P_REF:
		inst = re_emit(prog, I_REF);
		inst->n = node->n;
		break;
	}
}

#ifdef TEST
static void re_dumpnode(Renode *node)
{
	Rune *p;
	if (!node) { printf("Empty"); return; }
	switch (node->type) {
	case P_CAT: printf("Cat("); re_dumpnode(node->x); printf(", "); re_dumpnode(node->y); printf(")"); break;
	case P_ALT: printf("Alt("); re_dumpnode(node->x); printf(", "); re_dumpnode(node->y); printf(")"); break;
	case P_REP:
		printf(node->ng ? "NgRep(%d,%d," : "Rep(%d,%d,", node->m, node->n);
		re_dumpnode(node->x);
		printf(")");
		break;
	case P_BOL: printf("Bol"); break;
	case P_EOL: printf("Eol"); break;
	case P_WORD: printf("Word"); break;
	case P_NWORD: printf("NotWord"); break;
	case P_PAR: printf("Par(%d,", node->n); re_dumpnode(node->x); printf(")"); break;
	case P_PLA: printf("PLA("); re_dumpnode(node->x); printf(")"); break;
	case P_NLA: printf("NLA("); re_dumpnode(node->x); printf(")"); break;
	case P_ANY: printf("Any"); break;
	case P_CHAR: printf("Char(%c)", node->c); break;
	case P_CCLASS:
		printf("Class(");
		for (p = node->cc->spans; p < node->cc->end; p += 2) printf("%02X-%02X,", p[0], p[1]);
		printf(")");
		break;
	case P_NCCLASS:
		printf("NotClass(");
		for (p = node->cc->spans; p < node->cc->end; p += 2) printf("%02X-%02X,", p[0], p[1]);
		printf(")");
		break;
	case P_REF: printf("Ref(%d)", node->n); break;
	}
}

static void re_dumpprog(Reprog *prog)
{
	Reinst *inst;
	int i;
	for (i = 0, inst = prog->start; inst < prog->end; ++i, ++inst) {
		printf("% 5d: ", i);
		switch (inst->opcode) {
		case I_END: puts("end"); break;
		case I_JUMP: printf("jump %d\n", (int)(inst->x - prog->start)); break;
		case I_SPLIT: printf("split %d %d\n", (int)(inst->x - prog->start), (int)(inst->y - prog->start)); break;
		case I_PLA: printf("pla %d %d\n", (int)(inst->x - prog->start), (int)(inst->y - prog->start)); break;
		case I_NLA: printf("nla %d %d\n", (int)(inst->x - prog->start), (int)(inst->y - prog->start)); break;
		case I_ANY: puts("any"); break;
		case I_ANYNL: puts("anynl"); break;
		case I_CHAR: printf(inst->c >= 32 && inst->c < 127 ? "char '%c'\n" : "char U+%04X\n", inst->c); break;
		case I_CCLASS: puts("cclass"); break;
		case I_NCCLASS: puts("ncclass"); break;
		case I_REF: printf("ref %d\n", inst->n); break;
		case I_BOL: puts("bol"); break;
		case I_EOL: puts("eol"); break;
		case I_WORD: puts("word"); break;
		case I_NWORD: puts("nword"); break;
		case I_LPAR: printf("lpar %d\n", inst->n); break;
		case I_RPAR: printf("rpar %d\n", inst->n); break;
		}
	}
}
#endif

static Reprog *JS_regcomp(const char *pattern, int cflags, const char **errorp)
{
    struct reg_thread_data g;

	Renode *node;
	Reinst *split, *jump;
	int i;

    memset(&g, 0, sizeof(struct reg_thread_data));

	g.prog = malloc(sizeof (Reprog));
	g.pstart = g.pend = malloc(sizeof (Renode) * strlen(pattern) * 2);

	if (setjmp(g.kaboom)) {
		if (errorp) *errorp = g.error;
		free(g.pstart);
		free(g.prog);
		return NULL;
	}

	g.source = pattern;
	g.ncclass = 0;
	g.nsub = 1;
	for (i = 0; i < MAXSUB; ++i)
		g.sub[i] = 0;

	g.prog->flags = cflags;

	re_next(&g);
	node = re_parsealt(&g);
	if (g.lookahead == ')')
		re_die(&g, "unmatched ')'");
	if (g.lookahead != 0)
		re_die(&g, "syntax error");

	g.prog->nsub = g.nsub;
	g.prog->start = g.prog->end = malloc((re_count(&g, node) + 6) * sizeof (Reinst));
    if (cflags & REG_GLOBAL) {
		g.prog->lastIndex = 0;
    } else {
		g.prog->lastIndex = -1;
    }
	split = re_emit(g.prog, I_SPLIT);
	split->x = split + 3;
	split->y = split + 1;
	re_emit(g.prog, I_ANYNL);
	jump = re_emit(g.prog, I_JUMP);
	jump->x = split;
	re_emit(g.prog, I_LPAR);
	re_compile(g.prog, node);
	re_emit(g.prog, I_RPAR);
	re_emit(g.prog, I_END);

#ifdef TEST
	re_dumpnode(node);
	putchar('\n');
	re_dumpprog(g.prog);
#endif

	free(g.pstart);

	if (errorp) *errorp = NULL;
	return g.prog;
}

static void JS_regfree(Reprog *prog)
{
	if (prog) {
		free(prog->start);
		free(prog);
	}
}

/* Match */

static int re_isnewline(int c)
{
	return c == 0xA || c == 0xD || c == 0x2028 || c == 0x2029;
}

static int re_isspacerune(Rune c)
{
	return (c >= 0x9 && c <= 0xD) || c == 0x20 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) ||
		c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000 || c == 0xFEFF;
}

static int re_iswordchar(Rune c)
{
	return re_iswordrune(c);
}

static int re_incclass(Reclass *cc, Rune c)
{
	Rune *p;
	if (cc->word) {
		int w = re_iswordrune(c), sp = re_isspacerune(c);
		if (((cc->word & 1) && w) || ((cc->word & 2) && !w) || ((cc->word & 4) && sp) || ((cc->word & 8) && !sp))
			return 1;
	}
	for (p = cc->spans; p < cc->end; p += 2)
		if (p[0] <= c && c <= p[1])
			return 1;
	return 0;
}

/* case insensitive: c is in the class when one of its case variants is */
static int re_incclasscanon(Reclass *cc, Rune c)
{
	return re_incclass(cc, c) || re_incclass(cc, re_tolowerrune(c)) || re_incclass(cc, re_toupperrune(c));
}

/* Compares, ignoring the case, the n bytes of the text at b with the text at a. Returns the number of bytes of a that are equal
   to them, or -1 when they are different. */
static int re_refmatchcanon(const char *a, const char *b, unsigned int n)
{
	const char *a0 = a, *bend = b + n;
	Rune ra, rb;
	while (b < bend) {
		if (!*a) return -1;
		a += re_chartorune(&ra, a);
		b += re_chartorune(&rb, b);
		if (re_canon(ra) != re_canon(rb))
			return -1;
	}
	return (int)(a - a0);
}

struct Rethread {
	Reinst *pc;
	const char *sp;
	Resub sub;
};

static void re_spawn(Rethread *t, Reinst *pc, const char *sp, Resub *sub)
{
	t->pc = pc;
	t->sp = sp;
	memcpy(&t->sub, sub, sizeof t->sub);
}

static int re_match(Reinst *pc, const char *sp, const char *bol, int flags, Resub *out);

/* ready is the stack of the pending threads; it is on the heap because it is large (more than 500 KB), too large for the stack of
   a worker thread, and lookaheads call re_match() again */
static int re_match_run(Rethread *ready, Reinst *pc, const char *sp, const char *bol, int flags, Resub *out)
{
	Resub scratch;
	Resub sub;
	Rune c;
	unsigned int nready;
	int i;

	/* queue initial thread */
	re_spawn(ready + 0, pc, sp, out);
	nready = 1;

	/* run threads in stack order */
	while (nready > 0) {
		--nready;
		pc = ready[nready].pc;
		sp = ready[nready].sp;
		memcpy(&sub, &ready[nready].sub, sizeof sub);
		for (;;) {
			switch (pc->opcode) {
			case I_END:
				for (i = 0; i < MAXSUB; ++i) {
					out->sub[i].sp = sub.sub[i].sp;
					out->sub[i].ep = sub.sub[i].ep;
				}
				return 1;
			case I_JUMP:
				pc = pc->x;
				continue;
			case I_SPLIT:
				if (nready >= MAXTHREAD) {
					fprintf(stderr, "regexec: backtrack overflow!\n");
					return 0;
				}
				re_spawn(&ready[nready++], pc->y, sp, &sub);
				pc = pc->x;
				continue;

			case I_PLA:
				if (!re_match(pc->x, sp, bol, flags, &sub))
					goto dead;
				pc = pc->y;
				continue;
			case I_NLA:
				memcpy(&scratch, &sub, sizeof scratch);
				if (re_match(pc->x, sp, bol, flags, &scratch))
					goto dead;
				pc = pc->y;
				continue;

			case I_ANYNL:
				sp += re_chartorune(&c, sp);
				if (c == 0)
					goto dead;
				break;
			case I_ANY:
				sp += re_chartorune(&c, sp);
				if (c == 0)
					goto dead;
				if (re_isnewline(c))
					goto dead;
				break;
			case I_CHAR:
				sp += re_chartorune(&c, sp);
				if (c == 0)
					goto dead;
				if (flags & REG_ICASE)
					c = re_canon(c);
				if (c != pc->c)
					goto dead;
				break;
			case I_CCLASS:
				sp += re_chartorune(&c, sp);
				if (c == 0)
					goto dead;
				if (flags & REG_ICASE) {
					if (!re_incclasscanon(pc->cc, re_canon(c)))
						goto dead;
				} else {
					if (!re_incclass(pc->cc, c))
						goto dead;
				}
				break;
			case I_NCCLASS:
				sp += re_chartorune(&c, sp);
				if (c == 0)
					goto dead;
				if (flags & REG_ICASE) {
					if (re_incclasscanon(pc->cc, re_canon(c)))
						goto dead;
				} else {
					if (re_incclass(pc->cc, c))
						goto dead;
				}
				break;
			case I_REF:
				if (!sub.sub[pc->n].sp || !sub.sub[pc->n].ep)
					break; /* a group that did not match: matches the empty string */
				i = sub.sub[pc->n].ep - sub.sub[pc->n].sp;
				if (i < 0)
					goto dead;
				if (flags & REG_ICASE) {
					i = re_refmatchcanon(sp, sub.sub[pc->n].sp, i);
					if (i < 0)
						goto dead;
				} else {
					if (strncmp(sp, sub.sub[pc->n].sp, i))
						goto dead;
				}
				if (i > 0)
					sp += i;
				break;

			case I_BOL:
				if (sp == bol && !(flags & REG_NOTBOL))
					break;
				if (flags & REG_NEWLINE)
					if (sp > bol && re_isnewline(re_prevrune(bol, sp)))
						break;
				goto dead;
			case I_EOL:
				if (*sp == 0)
					break;
				if (flags & REG_NEWLINE) {
					re_chartorune(&c, sp);
					if (re_isnewline(c))
						break;
				}
				goto dead;
			case I_WORD:
				re_chartorune(&c, sp);
				i = sp > bol && re_iswordchar(re_prevrune(bol, sp));
				i ^= re_iswordchar(c);
				if (i)
					break;
				goto dead;
			case I_NWORD:
				re_chartorune(&c, sp);
				i = sp > bol && re_iswordchar(re_prevrune(bol, sp));
				i ^= re_iswordchar(c);
				if (!i)
					break;
				goto dead;

			case I_LPAR:
				sub.sub[pc->n].sp = sp;
				break;
			case I_RPAR:
				sub.sub[pc->n].ep = sp;
				break;
			default:
				goto dead;
			}
			pc = pc + 1;
		}
dead: ;
	}
	return 0;
}

static int re_match(Reinst *pc, const char *sp, const char *bol, int flags, Resub *out)
{
	int r;
	Rethread *ready = (Rethread *)malloc(MAXTHREAD * sizeof (Rethread));
	if (!ready)
		return 0;
	r = re_match_run(ready, pc, sp, bol, flags, out);
	free(ready);
	return r;
}

static int JS_regexec(Reprog *prog, const char *sp, Resub *sub, int eflags)
{
	Resub scratch;
	int i;

	if (!sub)
		sub = &scratch;

	sub->nsub = prog->nsub;
	for (i = 0; i < MAXSUB; ++i)
		sub->sub[i].sp = sub->sub[i].ep = NULL;

	return !re_match(prog->start, sp, sp, prog->flags | eflags, sub);
}

static void JS_setreglastindex(Reprog *prog, int offset) {
    prog->lastIndex = offset;
}

static int JS_reglastindex(Reprog *prog) {
    return prog->lastIndex;
}

/* ---- RE_* functions of the built-in class RegExp (same behaviour as the interpreter, which uses this engine by default) ---- */
static V bf0_RE_create(int argc, V *argv) {
    const char *err = NULL; Reprog *p;
    BF_NEED(2, "RE_create");
    p = JS_regcomp(rt_cstr(argv[0], "RE_create"), (int)nr(argv[1]), &err);
    if (!p) { char m[200]; snprintf(m, sizeof m, "RegExp: %s", err ? err : "invalid regular expression"); rt_soft(m); return mk(0); }
    return mk((double)(uintptr_t)p);
}
static V re_sub(const char *p, size_t n) { return mkp(T_S, str_new(p, n)); }
static V bf0_RE_exec(int argc, V *argv) {
    Reprog *reg; Resub sub; const char *str, *s; long len, offset; int res;
    BF_NEED(2, "RE_exec");
    reg = (Reprog *)(uintptr_t)nr(argv[0]); str = rt_cstr(argv[1], "RE_exec"); len = argv[1].t == T_S ? (long)((Str *)argv[1].u.p)->len : 0;
    if (!reg) { rt_soft("RE_exec: invalid regular expression"); return mk(0); }
    offset = JS_reglastindex(reg); s = str;
    if (offset >= 0) { if (offset >= len) { JS_setreglastindex(reg, 0); return mk(0); } s += offset; }
    res = JS_regexec(reg, s, &sub, 0);
    if (res) { JS_setreglastindex(reg, 0); return mk(0); }
    {
        const char *sp = sub.sub[0].sp, *ep = sub.sub[0].ep; V r;
        if (sp && ep && sp != ep) {
            const char *maxep = ep; size_t delta = (size_t)(ep - sp);
            if (sub.sub[1].sp && sub.sub[1].ep) {
                unsigned index = 0;
                r = arr_lit();
                do {
                    delta = (size_t)(ep - sp);
                    arr_add(r, re_sub(delta ? sp : "", delta));
                    if (ep > maxep) maxep = ep;
                    index++;
                    if (index >= REG_MAXSUB) break;
                    sp = sub.sub[index].sp; ep = sub.sub[index].ep;
                } while (index < sub.nsub);
            } else r = re_sub(sp, delta);
            if (offset >= 0) { long rel = (long)(maxep - str); if (rel < 0) rel = len; JS_setreglastindex(reg, (int)rel); }
            return r;
        }
        JS_setreglastindex(reg, 0);
        return re_sub("", 0);
    }
}
static V bf0_RE_test(int argc, V *argv) {
    Reprog *reg; Resub sub; const char *str, *s; long len, offset; int res;
    BF_NEED(2, "RE_test");
    reg = (Reprog *)(uintptr_t)nr(argv[0]); str = rt_cstr(argv[1], "RE_test"); len = argv[1].t == T_S ? (long)((Str *)argv[1].u.p)->len : 0;
    if (!reg) { rt_soft("RE_test: invalid regular expression"); return mk(0); }
    offset = JS_reglastindex(reg); s = str;
    if (offset >= 0) { if (offset >= len) { JS_setreglastindex(reg, 0); return mk(0); } s += offset; }
    res = JS_regexec(reg, s, &sub, 0);
    if (!res && offset >= 0) {
        const char *sp = sub.sub[0].sp, *ep = sub.sub[0].ep;
        if (sp && ep && sp != ep) { long rel = (long)(ep - str); if (rel < 0) rel = len; JS_setreglastindex(reg, (int)rel); }
        else JS_setreglastindex(reg, 0);
    } else JS_setreglastindex(reg, 0);
    return mk((double)!res);
}
static V bf0_RE_lastindex(int argc, V *argv) {
    Reprog *reg; int li;
    BF_NEED(1, "RE_lastindex");
    reg = (Reprog *)(uintptr_t)nr(argv[0]);
    if (!reg) { rt_soft("RE_lastindex: invalid regular expression"); return mk(0); }
    li = JS_reglastindex(reg); if (li < 0) li = 0;
    if (argc > 1) { int ix = (int)nr(argv[1]); if (ix >= 0) JS_setreglastindex(reg, ix); }
    return mk(li);
}
static V bf0_RE_done(int argc, V *argv) {
    Reprog *reg;
    BF_NEED(1, "RE_done");
    reg = (Reprog *)(uintptr_t)nr(argv[0]);
    if (reg) JS_regfree(reg);
    return mk(0);
}
BFW(RE_create) BFW(RE_exec) BFW(RE_test) BFW(RE_lastindex) BFW(RE_done)
