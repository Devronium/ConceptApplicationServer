/* localtime_r() with -std=c99 */
#if defined(__STRICT_ANSI__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200112L
#endif

#include "phrase_curve.h"
#include "english_words.h"

/* The default word vectors, compiled in (see phrase_vectors_load() in
 * phrase_curve.h). Made by tools/embed_vectors.py; build with
 * -DPHRASE_VECTORS_NO_EMBED to leave them out. */
#ifndef PHRASE_VECTORS_NO_EMBED
#include "phrase_vectors_data.h"
#if PHRASE_VECTORS_EMBEDDED_COUNT != ENGLISH_WORD_COUNT
#error "phrase_vectors_data.h was made for a different dictionary: regenerate it"
#endif
#endif

/* Optional compiled-in vocabulary (words without a dictionary entry): build
 * with -DPHRASE_VOCAB_EMBED and a phrase_vocab_data.h made by
 * tools/embed_vectors.py from the .pcw file of build_vectors.py. */
#ifdef PHRASE_VOCAB_EMBED
#include "phrase_vocab_data.h"
#endif

#if BASIC_WORD_NOUN != CURVE_POS_NOUN || BASIC_WORD_VERB != CURVE_POS_VERB
#error "CURVE_POS_* must equal BASIC_WORD_NOUN / BASIC_WORD_VERB"
#endif

#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ====================================================================== */
/*  Thread safety                                                         */
/* ====================================================================== */
/*
 * The dictionary hash table, the per-language tables, the link table, the
 * per-entry caches and the embedded vectors / vocabulary are built lazily.
 * To make that safe, all of it is built ONCE, under a lock, by the first
 * call of any function that needs it (or earlier, by phrase_curve_init()).
 * pc_init() is the guard: after it returns every one of these structures
 * is read-only, so any number of threads can compare phrases at the same
 * time (the only per-call mutable state, the lookup memo, is thread-local).
 * The configuration functions (phrase_vectors_load*, phrase_vocab_load*,
 * ...) take the same lock, so they cannot interleave with the
 * initialisation or with each other; they replace data that comparisons
 * read, so they must not run while other threads compare (phrase_curve.h).
 *
 * -DPHRASE_CURVE_SINGLE_THREAD removes the atomics and the lock (and is
 * required on a compiler without them / without thread-local storage).
 */
#if defined(PHRASE_CURVE_SINGLE_THREAD)
typedef int pc_atomic;
static int  pc_aload(pc_atomic *p) { return *p; }
static void pc_astore(pc_atomic *p, int v) { *p = v; }
static int  pc_acas(pc_atomic *p, int expect, int desire)
{
    if (*p != expect)
        return 0;
    *p = desire;
    return 1;
}
static void pc_yield(void) { }
#elif defined(__GNUC__) || defined(__clang__)
typedef int pc_atomic;
static int  pc_aload(pc_atomic *p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
static void pc_astore(pc_atomic *p, int v) { __atomic_store_n(p, v, __ATOMIC_RELEASE); }
static int  pc_acas(pc_atomic *p, int expect, int desire)
{
    return __atomic_compare_exchange_n(p, &expect, desire, 0,
                                       __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
#if defined(__unix__) || defined(__APPLE__)
#include <sched.h>
static void pc_yield(void) { (void)sched_yield(); }
#else
static void pc_yield(void) { __asm__ __volatile__("" ::: "memory"); }
#endif
#elif defined(_MSC_VER)
#include <intrin.h>
typedef volatile long pc_atomic;
static int  pc_aload(pc_atomic *p) { return (int)_InterlockedCompareExchange(p, 0, 0); }
static void pc_astore(pc_atomic *p, int v) { (void)_InterlockedExchange(p, v); }
static int  pc_acas(pc_atomic *p, int expect, int desire)
{
    return _InterlockedCompareExchange(p, desire, expect) == expect;
}
__declspec(dllimport) int __stdcall SwitchToThread(void);
static void pc_yield(void) { (void)SwitchToThread(); }
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && \
      !defined(__STDC_NO_ATOMICS__)
#include <stdatomic.h>
typedef atomic_int pc_atomic;
static int  pc_aload(pc_atomic *p) { return atomic_load_explicit(p, memory_order_acquire); }
static void pc_astore(pc_atomic *p, int v) { atomic_store_explicit(p, v, memory_order_release); }
static int  pc_acas(pc_atomic *p, int expect, int desire)
{
    return atomic_compare_exchange_strong_explicit(p, &expect, desire,
                                                   memory_order_acq_rel,
                                                   memory_order_acquire);
}
static void pc_yield(void) { }
#else
#error "no atomic operations on this compiler: define PHRASE_CURVE_SINGLE_THREAD (the library is then not thread-safe)"
#endif

static pc_atomic pc_state;    /* 0 = not initialised, 1 = being initialised, 2 = ready */
static pc_atomic pc_cfg;      /* 0 / 1: lock of the configuration functions */

static void pc_init_slow(void);

/* Fast path: one acquire load. */
static void pc_init(void)
{
    if (pc_aload(&pc_state) != 2)
        pc_init_slow();
}

static void pc_lock(void)
{
    while (!pc_acas(&pc_cfg, 0, 1))
        pc_yield();
}

static void pc_unlock(void)
{
    pc_astore(&pc_cfg, 0);
}

/* Loops worth vectorising even at -O2. */
#if defined(__GNUC__) && !defined(__clang__)
#define PC_HOT __attribute__((optimize("O3")))
#else
#define PC_HOT
#endif
#if defined(_MSC_VER)
#define PC_RESTRICT __restrict
#else
#define PC_RESTRICT restrict
#endif

typedef enum { L_EN = 0, L_RO = 1, L_FR = 2, L_DE = 3, L_ES = 4, L_HU = 5, L_SV = 6, L_TR = 7, L_NL = 8, L_PT = 9, L_AR = 10,
       L_COUNT = 11 } Lang;

/* The word of entry `b` in language L ("" when it has no equivalent). */
static const char *lang_word(const BasicWord *b, Lang L)
{
    switch (L) {
    case L_RO: return b->word_ro;
    case L_FR: return b->word_fr;
    case L_DE: return b->word_de;
    case L_ES: return b->word_es;
    case L_HU: return b->word_hu;
    case L_SV: return b->word_sv;
    case L_TR: return b->word_tr;
    case L_NL: return b->word_nl;
    case L_PT: return b->word_pt;
    case L_AR: return b->word_ar;
    default:   return b->word;
    }
}

/* Size of the square SVG canvas drawn by phrase_curves_to_svg(). */
#define SVG_PLANE_SIZE_STR "850"

/* ---------- helpers ---------- */

static int is_letter(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static char lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

/* Case-insensitive compare of a word (not NUL terminated, length len)
 * with a C string. */
static int word_equals(const char *w, size_t len, const char *s)
{
    size_t i;
    for (i = 0; i < len; i++) {
        if (s[i] == '\0' || lower(w[i]) != lower(s[i]))
            return 0;
    }
    return s[len] == '\0';
}

static int is_vowel(char c)
{
    return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u';
}

#define HASH_BITS 15                       /* 32768 slots for ~10000 words */
#if ENGLISH_WORD_COUNT > (1 << HASH_BITS) * 3 / 4
#error "english_words.h has outgrown the word hash: raise HASH_BITS"
#endif
#define HASH_SIZE (1u << HASH_BITS)
#define HASH_MASK (HASH_SIZE - 1u)

/* ====================================================================== */
/*  ENGLISH: hash index + stemmer                                         */
/* ====================================================================== */

/* slot value = index + 1; 0 means empty */
static unsigned short hash_table[HASH_SIZE];
static int hash_ready = 0;

/* Case-insensitive FNV-1a. */
static unsigned hash_word(const char *w, size_t len)
{
    unsigned h = 2166136261u;
    size_t i;
    for (i = 0; i < len; i++) {
        h ^= (unsigned char)lower(w[i]);
        h *= 16777619u;
    }
    return h;
}

static void build_index(void)
{
    size_t i;
    for (i = 0; i < RO_ONLY_START; i++) {      /* Romanian-only entries are not English */
        const char *s = english_words[i].word;
        size_t len = strlen(s);
        unsigned slot = hash_word(s, len) & HASH_MASK;
        int dup = 0;

        while (hash_table[slot]) {
            if (word_equals(s, len, english_words[hash_table[slot] - 1].word)) {
                dup = 1;               /* keep the first entry, as the old scan did */
                break;
            }
            slot = (slot + 1) & HASH_MASK;
        }
        if (!dup)
            hash_table[slot] = (unsigned short)(i + 1);
    }
    hash_ready = 1;
}

static const BasicWord *lookup_exact(const char *w, size_t len)
{
    unsigned slot;

    if (!hash_ready)
        build_index();
    slot = hash_word(w, len) & HASH_MASK;
    while (hash_table[slot]) {
        const BasicWord *bw = &english_words[hash_table[slot] - 1];
        if (word_equals(w, len, bw->word))
            return bw;
        slot = (slot + 1) & HASH_MASK;
    }
    return NULL;
}

/* Irregular forms -> base word. */
static const char *const IRREGULAR[][2] = {
    {"is", "be"}, {"are", "be"}, {"am", "be"}, {"was", "be"},
    {"were", "be"}, {"been", "be"}, {"being", "be"},
    {"has", "have"}, {"had", "have"}, {"does", "do"}, {"did", "do"},
    {"done", "do"}, {"went", "go"}, {"gone", "go"}, {"goes", "go"},
    {"took", "take"}, {"taken", "take"}, {"gave", "give"},
    {"given", "give"}, {"came", "come"}, {"saw", "see"}, {"seen", "see"},
    {"said", "say"}, {"made", "make"}, {"got", "get"}, {"kept", "keep"},
    {"sent", "send"}, {"men", "man"}, {"women", "woman"},
    {"feet", "foot"}, {"teeth", "tooth"}, {"children", "boy"},
    {"better", "good"}, {"best", "good"}, {"worse", "bad"},
    {"worst", "bad"}, {NULL, NULL}
};

/* Suffix rules: strip `suf`, then try each replacement. If `undouble`,
 * also try with a doubled final consonant collapsed (stopped -> stop). */
static const struct {
    const char *suf;
    const char *rep[4];
    int undouble;
} STEM_RULES[] = {
    {"iness", {"y", NULL},       0},
    {"iest",  {"y", NULL},       0},
    {"ies",   {"y", NULL},       0},
    {"ied",   {"y", NULL},       0},
    {"ier",   {"y", NULL},       0},
    {"ily",   {"y", NULL},       0},
    {"ves",   {"f", "fe", NULL}, 0},
    {"ness",  {"", NULL},        0},
    {"ings",  {"", "e", NULL},   1},
    {"ing",   {"", "e", NULL},   1},
    {"ers",   {"", "e", NULL},   1},
    {"er",    {"", "e", NULL},   1},
    {"est",   {"", "e", NULL},   1},
    {"ed",    {"", "e", NULL},   1},
    {"ly",    {"", "le", NULL},  0},
    {"es",    {"", NULL},        0},
    {"s",     {"", NULL},        0},
    {NULL,    {NULL},            0}
};

static const BasicWord *try_candidate(const char *buf, size_t stem,
                                      const char *add)
{
    char c[40];
    size_t al = strlen(add);

    if (stem < 2 || stem + al >= sizeof c)
        return NULL;
    memcpy(c, buf, stem);
    memcpy(c + stem, add, al);
    return lookup_exact(c, stem + al);
}

static const BasicWord *stem_lookup(const char *buf, size_t len)
{
    size_t r, k;

    for (r = 0; STEM_RULES[r].suf; r++) {
        size_t sl = strlen(STEM_RULES[r].suf), stem;
        if (len <= sl || memcmp(buf + len - sl, STEM_RULES[r].suf, sl) != 0)
            continue;
        stem = len - sl;
        for (k = 0; STEM_RULES[r].rep[k]; k++) {
            const BasicWord *bw = try_candidate(buf, stem, STEM_RULES[r].rep[k]);
            if (bw)
                return bw;
            if (STEM_RULES[r].undouble && stem >= 3 &&
                buf[stem - 1] == buf[stem - 2] && !is_vowel(buf[stem - 1])) {
                bw = try_candidate(buf, stem - 1, STEM_RULES[r].rep[k]);
                if (bw)
                    return bw;
            }
        }
    }
    return NULL;
}

/* exact (optional): set to 1 when the word was found as written (dictionary
 * form), 0 when it needed the irregular table or stemming. */
static const BasicWord *alias_find(Lang L, const char *f, size_t len);

static const BasicWord *find_word_en_q(const char *w, size_t len, int *exact)
{
    const BasicWord *bw;
    char buf[32];
    size_t i;

    if (exact)
        *exact = 0;
    if (len == 0)
        return NULL;
    bw = lookup_exact(w, len);              /* 1. exact match wins */
    if (bw && exact)
        *exact = 1;
    if (bw || len >= sizeof buf)
        return bw;

    for (i = 0; i < len; i++)
        buf[i] = lower(w[i]);
    buf[len] = '\0';

    for (i = 0; IRREGULAR[i][0]; i++)       /* 2. irregular forms */
        if (strcmp(buf, IRREGULAR[i][0]) == 0)
            return lookup_exact(IRREGULAR[i][1], strlen(IRREGULAR[i][1]));

    bw = alias_find(L_EN, buf, len);        /* 3. linked words: explicit, so */
    return bw ? bw : stem_lookup(buf, len); /*    before 4. suffix stripping  */
}

static const BasicWord *find_word_en(const char *w, size_t len)
{
    return find_word_en_q(w, len, NULL);
}

/* ====================================================================== */
/*  ROMANIAN: UTF-8 handling, normalization, hash indexes, stemmer        */
/* ====================================================================== */

/* Decodes one UTF-8 code point. Invalid input yields U+FFFD, length 1. */
static unsigned utf8_decode(const char *s, size_t avail, int *len)
{
    const unsigned char *u = (const unsigned char *)s;
    unsigned c = u[0];

    if (c < 0x80) {
        *len = 1;
        return c;
    }
    if (c >= 0xC2 && c <= 0xDF && avail >= 2 && (u[1] & 0xC0) == 0x80) {
        *len = 2;
        return ((c & 0x1Fu) << 6) | (u[1] & 0x3Fu);
    }
    if ((c & 0xF0) == 0xE0 && avail >= 3 && (u[1] & 0xC0) == 0x80 &&
        (u[2] & 0xC0) == 0x80) {
        *len = 3;
        return ((c & 0x0Fu) << 12) | ((u[1] & 0x3Fu) << 6) | (u[2] & 0x3Fu);
    }
    if ((c & 0xF8) == 0xF0 && avail >= 4 && (u[1] & 0xC0) == 0x80 &&
        (u[2] & 0xC0) == 0x80 && (u[3] & 0xC0) == 0x80) {
        *len = 4;
        return ((c & 0x07u) << 18) | ((u[1] & 0x3Fu) << 12) |
               ((u[2] & 0x3Fu) << 6) | (u[3] & 0x3Fu);
    }
    *len = 1;
    return 0xFFFDu;
}

static size_t utf8_encode(unsigned cp, char *out)
{
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* Latin letters: ASCII, Latin-1 Supplement / Latin Extended A+B, and
 * Latin Extended Additional. Everything else (punctuation, quotes,
 * dashes, NBSP, ...) is a separator. */
static int is_letter_cp(unsigned cp)
{
    if (cp < 0x80)
        return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z');
    return (cp >= 0xC0 && cp <= 0x24F && cp != 0xD7 && cp != 0xF7) ||
           (cp >= 0x1E00 && cp <= 0x1EFF) ||
           (cp >= 0x621 && cp <= 0x65F) || (cp >= 0x66E && cp <= 0x6D3) ||
           (cp >= 0x6FA && cp <= 0x6FF);               /* Arabic script */
}

/* Lowercase; Romanian cedilla letters are mapped to the correct
 * comma-below ones (the dictionary uses the comma-below forms). */
static unsigned lower_cp(unsigned cp)
{
    if (cp >= 'A' && cp <= 'Z')
        return cp + 32;
    if (cp >= 0xC0 && cp <= 0xDE && cp != 0xD7)
        return cp + 32;                      /* À-Þ -> à-þ (incl. Â, Î) */
    switch (cp) {
    case 0x102: return 0x103;                /* Ă -> ă */
    case 0x11E: return 0x11F;                /* Ğ -> ğ */
    case 0x130: return 'i';                  /* İ -> i (Turkish) */
    case 0x150: return 0x151;                /* Ő -> ő */
    case 0x170: return 0x171;                /* Ű -> ű */
    case 0x152: return 0x153;                /* Œ -> œ */
    case 0x1E9E: return 0xDF;                /* ẞ -> ß */
    case 0x218: return 0x219;                /* Ș -> ș */
    case 0x21A: return 0x21B;                /* Ț -> ț */
    case 0x15E: case 0x15F: return 0x219;    /* Ş ş (cedilla) -> ș */
    case 0x162: case 0x163: return 0x21B;    /* Ţ ţ (cedilla) -> ț */
    }
    return cp;
}

/* ASCII base letter of a lowercase accented letter, or 0. */
static char fold_cp(unsigned cp)
{
    static const char latin1[32] = {         /* U+00E0 .. U+00FF */
        'a','a','a','a','a','a','a','c','e','e','e','e','i','i','i','i',
        'd','n','o','o','o','o','o', 0 ,'o','u','u','u','u','y','t','y'
    };
    switch (cp) {
    case 0x103: return 'a';                  /* ă */
    case 0x11F: return 'g';                  /* ğ */
    case 0x131: return 'i';                  /* ı */
    case 0x151: return 'o';                  /* ő */
    case 0x171: return 'u';                  /* ű */
    case 0x219: return 's';                  /* ș */
    case 0x21B: return 't';                  /* ț */
    }
    if (cp >= 0xE0 && cp <= 0xFF)
        return latin1[cp - 0xE0];
    return 0;
}

/* Lowercases the UTF-8 string src[0..n) into dst.
 *   fold == 0: normalized form (lowercase, comma-below s/t, diacritics kept)
 *   fold == 1: diacritics removed (ă â î ș ț -> a a i s t)
 * Returns the length written (dst is NUL terminated), or 0 if it does not
 * fit. */
/* Arabic normalization: vowel marks, tatweel and Quranic signs are dropped;
 * with fold also alef/hamza forms, alef maqsura, ta marbuta and the Persian
 * letter forms are unified. Returns 0 for a dropped mark. */
static unsigned ar_norm(unsigned cp, int fold)
{
    if ((cp >= 0x64B && cp <= 0x65F) || cp == 0x640 || cp == 0x670 ||
        (cp >= 0x6D6 && cp <= 0x6ED))
        return 0;
    if (!fold)
        return cp;
    switch (cp) {
    case 0x622: case 0x623: case 0x625: case 0x671: return 0x627;  /* آ أ إ ٱ -> ا */
    case 0x649: case 0x626: case 0x6CC: return 0x64A;              /* ى ئ ی -> ي */
    case 0x629: case 0x6BE: case 0x6C1: return 0x647;              /* ة -> ه */
    case 0x624: return 0x648;                                      /* ؤ -> و */
    case 0x6A9: return 0x643;                                      /* ک -> ك */
    }
    return cp;
}

static size_t lang_normalize(const char *src, size_t n, char *dst, size_t cap,
                             int fold)
{
    size_t i = 0, o = 0;

    while (i < n) {
        int l;
        unsigned cp;
        char f;

        if ((unsigned char)src[i] < 0x80) {   /* ASCII: lowercase only */
            char ch = src[i++];

            if (o + 5 > cap)
                return 0;
            dst[o++] = (ch >= 'A' && ch <= 'Z') ? (char)(ch + 32) : ch;
            continue;
        }
        cp = utf8_decode(src + i, n - i, &l);
        i += (size_t)l;
        if (cp >= 0x600 && cp <= 0x6FF) {      /* Arabic: marks out, letters unified */
            if (o + 5 > cap)
                return 0;
            cp = ar_norm(cp, fold);
            if (cp)
                o += utf8_encode(cp, dst + o);
            continue;
        }
        cp = lower_cp(cp);
        if (cp == 0x2019 || cp == 0x2018)
            cp = '\'';                      /* typographic apostrophe */
        if (o + 5 > cap)
            return 0;
        if (fold && cp == 0xDF) {            /* German sharp s -> ss */
            dst[o++] = 's';
            dst[o++] = 's';
        } else if (fold && cp == 0x153) {    /* oe ligature -> oe */
            dst[o++] = 'o';
            dst[o++] = 'e';
        } else if (fold && cp >= 0x80 && (f = fold_cp(cp)) != 0) {
            dst[o++] = f;
        } else {
            o += utf8_encode(cp, dst + o);
        }
    }
    dst[o] = '\0';
    return o;
}

/* FNV-1a over raw bytes (keys are already normalized). */
static unsigned hash_bytes(const char *s, size_t n)
{
    unsigned h = 2166136261u;
    size_t i;
    for (i = 0; i < n; i++) {
        h ^= (unsigned char)s[i];
        h *= 16777619u;
    }
    return h;
}

static unsigned short lang_exact_table[L_COUNT][HASH_SIZE]; /* diacritics kept    */
static unsigned short lang_fold_table[L_COUNT][HASH_SIZE];  /* diacritics removed */
/* Full hash of the key stored in every slot above: a probe compares it first
 * and only re-normalizes the dictionary word when the hashes are equal. */
static unsigned lang_exact_h[L_COUNT][HASH_SIZE];
static unsigned lang_fold_h[L_COUNT][HASH_SIZE];
/* Homographs: the next entry (index + 1, 0 = end) whose word has the same
 * folded spelling. The tables above hold the first entry of every chain, the
 * others are its alternative senses (mare = sea / great / big). */
static unsigned short lang_next[L_COUNT][ENGLISH_WORD_COUNT];
static int lang_ready[L_COUNT];

static const BasicWord *lang_lookup(Lang L, const unsigned short *table,
                                    const char *key, size_t len, int fold)
{
    const unsigned *hs = fold ? lang_fold_h[L] : lang_exact_h[L];
    unsigned h = hash_bytes(key, len);
    unsigned slot = h & HASH_MASK;

    while (table[slot]) {
        if (hs[slot] == h) {
            const BasicWord *bw = &english_words[table[slot] - 1];
            const char *s = lang_word(bw, L);
            char kb[64];
            size_t kl = lang_normalize(s, strlen(s), kb, sizeof kb, fold);
            if (kl == len && memcmp(kb, key, len) == 0)
                return bw;
        }
        slot = (slot + 1) & HASH_MASK;
    }
    return NULL;
}

static void lang_insert(Lang L, unsigned short *table, size_t i, int fold)
{
    const char *s = lang_word(&english_words[i], L);
    char key[64];
    size_t len = lang_normalize(s, strlen(s), key, sizeof key, fold);
    unsigned *hs = fold ? lang_fold_h[L] : lang_exact_h[L];
    unsigned h, slot;

    if (len == 0)
        return;
    h = hash_bytes(key, len);
    slot = h & HASH_MASK;
    while (table[slot]) {
        if (hs[slot] == h) {
            char kb[64];
            const char *o = lang_word(&english_words[table[slot] - 1], L);
            size_t kl = lang_normalize(o, strlen(o), kb, sizeof kb, fold);
            if (kl == len && memcmp(kb, key, len) == 0) {
                if (fold) {            /* keep the first entry, chain this one */
                    size_t e = (size_t)table[slot] - 1;

                    while (lang_next[L][e])
                        e = (size_t)lang_next[L][e] - 1;
                    if (e != i)
                        lang_next[L][e] = (unsigned short)(i + 1);
                }
                return;
            }
        }
        slot = (slot + 1) & HASH_MASK;
    }
    table[slot] = (unsigned short)(i + 1);
    hs[slot] = h;
}

static void lang_build_extra(Lang L);

static void lang_build(Lang L)
{
    size_t i;
    for (i = 0; i < ENGLISH_WORD_COUNT; i++) {
        lang_insert(L, lang_exact_table[L], i, 0);
        lang_insert(L, lang_fold_table[L], i, 1);
    }
    lang_build_extra(L);
    lang_ready[L] = 1;
}

/* Looks a dictionary-spelled word of language L up (exact first, then
 * folded). */
static const BasicWord *lang_lookup_any(Lang L, const char *word)
{
    char norm[64], fold[64];
    size_t n = strlen(word);
    size_t nl = lang_normalize(word, n, norm, sizeof norm, 0);
    size_t fl = lang_normalize(word, n, fold, sizeof fold, 1);
    const BasicWord *bw;

    if (!nl || !fl)
        return NULL;
    if (!lang_ready[L])
        lang_build(L);
    bw = lang_lookup(L, lang_exact_table[L], norm, nl, 0);
    return bw ? bw : lang_lookup(L, lang_fold_table[L], fold, fl, 1);
}

/* Suffix rule of a stemmer: strip `suf`, then append each replacement of
 * `rep` in turn to the stem and look the result up (see lang_stem_lookup).
 * alt != 0 also tries the language's stem alternations. */
typedef struct {
    const char *suf;
    const char *rep[8];
    int alt;
} SufRule;

/* Irregular Romanian forms (key: diacritics-free, lowercase) -> base word
 * (written as in the dictionary). */
static const char *const RO_IRREGULAR[][2] = {
    /* colloquial "net" = internet ("n-am net", "a picat netul"); the
     * English headword "net" (mesh) sits next to television on the chart */
    {"net", "internet"}, {"netul", "internet"}, {"netului", "internet"},
    /* a fi */
    {"esti", "fi"}, {"e", "fi"}, {"suntem", "fi"}, {"sunteti", "fi"},
    {"eram", "fi"}, {"erai", "fi"}, {"erati", "fi"}, {"fiind", "fi"},
    {"fie", "fi"}, {"fii", "fi"},
    /* a avea */
    {"am", "avea"}, {"ai", "avea"}, {"au", "avea"}, {"avem", "avea"},
    {"aveti", "avea"}, {"aveam", "avea"}, {"aveai", "avea"},
    {"aveati", "avea"}, {"aveau", "avea"}, {"avut", "avea"},
    {"avand", "avea"},
    /* a face */
    {"fac", "face"}, {"faci", "face"}, {"facem", "face"}, {"faceti", "face"},
    {"facut", "face"}, {"facand", "face"}, {"faceam", "face"},
    {"faceai", "face"}, {"facea", "face"}, {"faceau", "face"},
    /* feminine numerals (douăzeci și două, douăsprezece, una) */
    {"doua", "doi"}, {"douasprezece", "doisprezece"}, {"una", "unu"},
    /* a scoate (irregular: scot, scos) */
    {"scot", "scoate"}, {"scoti", "scoate"}, {"scoatem", "scoate"},
    {"scoateti", "scoate"}, {"scoteam", "scoate"}, {"scoteai", "scoate"},
    {"scotea", "scoate"}, {"scoteau", "scoate"}, {"scos", "scoate"},
    {"scosi", "scoate"}, {"scoasa", "scoate"}, {"scoase", "scoate"},
    {"scotand", "scoate"},
    /* a merge, a veni, a da, a lua, a vedea, ... */
    {"mers", "merge"},
    {"vii", "veni"}, {"vine", "veni"}, {"vino", "veni"},
    {"dau", "da"}, {"dai", "da"}, {"dam", "da"}, {"dati", "da"},
    {"iau", "lua"}, {"iei", "lua"}, {"ia", "lua"},
    {"vad", "vedea"}, {"vezi", "vedea"}, {"vede", "vedea"},
    {"vedem", "vedea"}, {"vedeti", "vedea"}, {"vazand", "vedea"},
    {"spui", "spune"}, {"pui", "pune"}, {"pus", "pune"},
    {"pot", "putea"}, {"poti", "putea"},
    {"vreau", "vrea"}, {"vrei", "vrea"}, {"vrem", "vrea"},
    {"vreti", "vrea"}, {"vor", "vrea"},
    {"stiu", "ști"}, {"stii", "ști"}, {"stie", "ști"}, {"stim", "ști"},
    {"stiti", "ști"}, {"stiut", "ști"},
    /* articles / function words */
    {"o", "un"}, {"unei", "un"}, {"unui", "un"}, {"unor", "un"},
    {"cea", "cel"}, {"cei", "cel"}, {"cele", "cel"},
    /* a mânca (vowel change in the stem) */
    {"mananc", "mânca"}, {"mananci", "mânca"}, {"mananca", "mânca"},
    /* irregular nouns */
    {"maini", "mână"}, {"mainile", "mână"}, {"zile", "zi"}, {"zilele", "zi"},
    {"copii", "copil"}, {"copiii", "copil"}, {"femei", "femeie"},
    {"femeile", "femeie"}, {"fete", "fată"}, {"fetele", "fată"},
    {"fetei", "fată"}, {"fetelor", "fată"},
    {"plati", "plată"}, {"platii", "plată"}, {"platile", "plată"}, {"platilor", "plată"},
    {NULL, NULL}
};

/* Suffix rules, longest suffix first. All matching is done on the
 * diacritics-free form. Each rule strips `suf` and tries the replacements
 * in order; with alt=1 the stem vowel alternations e->a and e->ea are also
 * tried (mese -> masa, fete -> fata, ferestre -> fereastra). The last rule
 * (empty suffix) just appends a verb/noun ending to the bare stem
 * (pun -> pune, las -> lasa, dorm -> dormi). */
static const SufRule RO_RULES[] = {
    {"urilor", {"", "u", NULL},                      0},
    {"urile",  {"", "u", NULL},                      0},
    {"ului",   {"", "u", NULL},                      0},
    {"ilor",   {"e", "a", "", "u", "i", NULL},       1},
    {"elor",   {"a", "e", "", "u", NULL},            1},
    {"eati",   {"e", "i", "ea", NULL},               0},
    {"oasa",   {"os", NULL},                         0},
    {"oase",   {"os", NULL},                         0},
    {"eaza",   {"a", NULL},                          0},
    {"esti",   {"i", NULL},                          0},
    {"este",   {"i", NULL},                          0},
    {"uri",    {"", "u", NULL},                      0},
    {"ile",    {"e", "a", "", "u", "i", NULL},       1},
    {"ele",    {"a", "e", "", "u", NULL},            1},
    {"eam",    {"e", "i", "ea", NULL},               0},
    {"eai",    {"e", "i", "ea", NULL},               0},
    {"eau",    {"e", "i", "ea", NULL},               0},
    {"eti",    {"e", "ea", NULL},                    0},
    {"iti",    {"i", NULL},                          0},
    {"ati",    {"a", NULL},                          0},
    {"ata",    {"a", "ate", NULL},                   0},
    {"ate",    {"a", NULL},                          0},
    {"ind",    {"i", "e", NULL},                     0},
    {"and",    {"a", "e", "i", "ea", NULL},          0},
    {"ezi",    {"a", NULL},                          0},
    {"eze",    {"a", NULL},                          0},
    {"esc",    {"i", NULL},                          0},
    {"ez",     {"a", NULL},                          0},
    {"em",     {"e", "ea", NULL},                    0},
    {"im",     {"i", NULL},                          0},
    {"am",     {"a", NULL},                          0},
    {"ai",     {"a", NULL},                          0},
    {"au",     {"a", "e", "i", "ea", NULL},          0},
    {"ei",     {"a", "e", "", NULL},                 1},
    {"ii",     {"", "ie", "i", "a", "e", NULL},      1},     /* facturii */
    {"ul",     {"", "u", NULL},                      0},
    {"le",     {"a", "", "e", NULL},                 1},
    {"ea",     {"e", "a", "", "i", NULL},            0},
    {"ia",     {"ie", NULL},                         0},
    {"at",     {"a", NULL},                          0},
    {"ut",     {"e", "ea", NULL},                    0},
    {"it",     {"i", NULL},                          0},
    {"i",      {"e", "", "a", "u", "ie", NULL},      1},
    {"e",      {"", "a", "u", NULL},                 1},
    {"a",      {"", NULL},                           0},
    {"u",      {"e", "i", "a", NULL},                0},
    {"l",      {"", NULL},                           0},
    {"",       {"e", "a", "i", NULL},                0}
};

static const BasicWord *lang_try(Lang L, const char *stem, size_t sl,
                                 const char *add)
{
    char c[64];
    size_t al = strlen(add);

    if (sl + al < 2 || sl + al >= sizeof c)
        return NULL;
    memcpy(c, stem, sl);
    memcpy(c + sl, add, al);
    return lang_lookup(L, lang_fold_table[L], c, sl + al, 1);
}

static const BasicWord *ro_try(const char *stem, size_t sl, const char *add)
{
    return lang_try(L_RO, stem, sl, add);
}

/* Stem alternations seen in plurals / feminines. Only used together with
 * the endings "" and "a" (the singular of -ă and consonant nouns):
 *   e -> a    mese -> masa, fete -> fata, mere -> mar, baiet -> baiat
 *   e -> ea   ferestre -> fereastra
 *   o -> oa   flori -> floare, scoli -> scoala (also with the ending "e")
 *   z -> d    strazi -> strada */
static const BasicWord *ro_try_alt(const char *stem, size_t sl,
                                   const char *add)
{
    const BasicWord *bw;
    char v[64];
    size_t i;

    int plain = add[0] == '\0' || strcmp(add, "a") == 0;   /* "" or "a" */

    if (!(plain || strcmp(add, "e") == 0) || sl + 2 >= sizeof v)
        return NULL;

    for (i = sl; i > 0; i--)               /* last 'e' of the stem */
        if (stem[i - 1] == 'e')
            break;
    if (plain && i > 0 && sl - i <= 3) {
        memcpy(v, stem, sl);               /* e -> a */
        v[i - 1] = 'a';
        bw = ro_try(v, sl, add);
        if (bw)
            return bw;
        memcpy(v, stem, i);                /* e -> ea */
        v[i] = 'a';
        memcpy(v + i + 1, stem + i, sl - i);
        bw = ro_try(v, sl + 1, add);
        if (bw)
            return bw;
    }
    for (i = sl; i > 0; i--)               /* last 'o' of the stem */
        if (stem[i - 1] == 'o')
            break;
    if (i > 0 && sl - i <= 3) {
        memcpy(v, stem, i);                /* o -> oa */
        v[i] = 'a';
        memcpy(v + i + 1, stem + i, sl - i);
        bw = ro_try(v, sl + 1, add);
        if (bw)
            return bw;
    }
    for (i = sl; i > 0; i--)               /* last 'z' of the stem */
        if (stem[i - 1] == 'z')
            break;
    if (plain && i > 0 && sl - i <= 2) {
        memcpy(v, stem, sl);               /* z -> d */
        v[i - 1] = 'd';
        bw = ro_try(v, sl, add);
        if (bw)
            return bw;
    }
    return NULL;
}

/* Spanish stem changes of conjugated verbs, undone before the infinitive
 * ending is appended: vowel  ie->e (pienso: pensar), ue->o (puedo: poder),
 * i->e (pido: pedir), u->o (durmio: dormir); consonant  zc->c (conozco),
 * qu->c (busque), gu->g (llegue), c->z (empiece), j->g (escojo). */
static size_t sub_last(const char *stem, size_t sl, const char *from,
                       const char *to, int at_end, char *out, size_t cap)
{
    size_t fl = strlen(from), tl = strlen(to), p;

    if (fl > sl)
        return 0;
    if (at_end) {
        if (memcmp(stem + sl - fl, from, fl) != 0)
            return 0;
        p = sl - fl;
    } else {
        for (p = sl - fl + 1; p > 0; p--)
            if (memcmp(stem + p - 1, from, fl) == 0)
                break;
        if (p == 0 || sl - (p - 1) > 4 + fl)
            return 0;
        p--;
    }
    if (sl - fl + tl + 1 > cap)
        return 0;
    memcpy(out, stem, p);
    memcpy(out + p, to, tl);
    memcpy(out + p + tl, stem + p + fl, sl - p - fl);
    return sl - fl + tl;
}

static const BasicWord *es_try_alt(Lang L, const char *stem, size_t sl, const char *add)
{
    static const char *const V[][2] = {
        {"", ""}, {"ie", "e"}, {"ue", "o"}, {"i", "e"}, {"u", "o"}
    };
    static const char *const K[][2] = {
        {"", ""}, {"zc", "c"}, {"qu", "c"}, {"gu", "g"}, {"c", "z"}, {"j", "g"}
    };
    size_t v, k;

    if (strcmp(add, "ar") != 0 && strcmp(add, "er") != 0 &&
        strcmp(add, "ir") != 0)
        return NULL;
    for (v = 0; v < 5; v++) {
        char a[64];
        size_t al;

        if (v == 0) {
            memcpy(a, stem, sl);
            al = sl;
        } else {
            al = sub_last(stem, sl, V[v][0], V[v][1], 0, a, sizeof a);
            if (!al)
                continue;
        }
        for (k = 0; k < 6; k++) {
            char b[64];
            size_t bl;
            const BasicWord *bw;

            if (v == 0 && k == 0)
                continue;                  /* the plain stem was tried */
            if (k == 0) {
                memcpy(b, a, al);
                bl = al;
            } else {
                bl = sub_last(a, al, K[k][0], K[k][1], 1, b, sizeof b);
                if (!bl)
                    continue;
            }
            bw = lang_try(L, b, bl, add);
            if (bw)
                return bw;
        }
    }
    return NULL;
}

typedef struct {
    const char *const (*irr)[2];
    const SufRule *rules;
    size_t nrules;
} LangInfo;

static const char *const FR_IRREGULAR[][2] = {
    {"suis", "être"}, {"es", "être"}, {"est", "être"}, {"sommes", "être"}, {"etes", "être"},
    {"sont", "être"}, {"etais", "être"}, {"etait", "être"}, {"etions", "être"}, {"etiez", "être"},
    {"etaient", "être"}, {"serai", "être"}, {"seras", "être"}, {"sera", "être"}, {"serons", "être"},
    {"serez", "être"}, {"seront", "être"}, {"serais", "être"}, {"serait", "être"},
    {"seraient", "être"}, {"soit", "être"}, {"sois", "être"}, {"soyez", "être"}, {"soyons", "être"},
    {"soient", "être"}, {"fut", "être"}, {"furent", "être"}, {"etant", "être"}, {"ai", "avoir"},
    {"as", "avoir"}, {"a", "avoir"}, {"avons", "avoir"}, {"avez", "avoir"}, {"ont", "avoir"},
    {"avais", "avoir"}, {"avait", "avoir"}, {"avions", "avoir"}, {"aviez", "avoir"},
    {"avaient", "avoir"}, {"aurai", "avoir"}, {"auras", "avoir"}, {"aura", "avoir"},
    {"aurons", "avoir"}, {"aurez", "avoir"}, {"auront", "avoir"}, {"aurais", "avoir"},
    {"aurait", "avoir"}, {"auraient", "avoir"}, {"aie", "avoir"}, {"aies", "avoir"},
    {"ait", "avoir"}, {"ayez", "avoir"}, {"ayons", "avoir"}, {"aient", "avoir"}, {"eus", "avoir"},
    {"eut", "avoir"}, {"eumes", "avoir"}, {"eurent", "avoir"}, {"ayant", "avoir"}, {"eue", "avoir"},
    {"eues", "avoir"}, {"vais", "aller"}, {"vas", "aller"}, {"va", "aller"}, {"allons", "aller"},
    {"allez", "aller"}, {"vont", "aller"}, {"allais", "aller"}, {"allait", "aller"},
    {"allions", "aller"}, {"alliez", "aller"}, {"allaient", "aller"}, {"irai", "aller"},
    {"iras", "aller"}, {"ira", "aller"}, {"irons", "aller"}, {"irez", "aller"}, {"iront", "aller"},
    {"irais", "aller"}, {"irait", "aller"}, {"iraient", "aller"}, {"aille", "aller"},
    {"ailles", "aller"}, {"aillent", "aller"}, {"allant", "aller"}, {"fais", "faire"},
    {"faisons", "faire"}, {"faites", "faire"}, {"font", "faire"}, {"faisais", "faire"},
    {"faisait", "faire"}, {"faisions", "faire"}, {"faisiez", "faire"}, {"faisaient", "faire"},
    {"ferai", "faire"}, {"feras", "faire"}, {"fera", "faire"}, {"ferons", "faire"},
    {"ferez", "faire"}, {"feront", "faire"}, {"ferais", "faire"}, {"ferait", "faire"},
    {"feraient", "faire"}, {"fasse", "faire"}, {"fasses", "faire"}, {"fassent", "faire"},
    {"faisant", "faire"}, {"faite", "faire"}, {"peux", "pouvoir"}, {"peut", "pouvoir"},
    {"pouvons", "pouvoir"}, {"pouvez", "pouvoir"}, {"peuvent", "pouvoir"}, {"pouvais", "pouvoir"},
    {"pouvait", "pouvoir"}, {"pouvions", "pouvoir"}, {"pouviez", "pouvoir"},
    {"pouvaient", "pouvoir"}, {"pourrai", "pouvoir"}, {"pourras", "pouvoir"}, {"pourra", "pouvoir"},
    {"pourrons", "pouvoir"}, {"pourrez", "pouvoir"}, {"pourront", "pouvoir"},
    {"pourrais", "pouvoir"}, {"pourrait", "pouvoir"}, {"pourraient", "pouvoir"},
    {"puisse", "pouvoir"}, {"puisses", "pouvoir"}, {"puissent", "pouvoir"}, {"pouvant", "pouvoir"},
    {"veux", "désirer"}, {"veut", "désirer"}, {"voulons", "désirer"}, {"voulez", "désirer"},
    {"veulent", "désirer"}, {"voulais", "désirer"}, {"voulait", "désirer"}, {"voulions", "désirer"},
    {"vouliez", "désirer"}, {"voulaient", "désirer"}, {"voudrai", "désirer"},
    {"voudras", "désirer"}, {"voudra", "désirer"}, {"voudrons", "désirer"}, {"voudrez", "désirer"},
    {"voudront", "désirer"}, {"voudrais", "désirer"}, {"voudrait", "désirer"},
    {"voudraient", "désirer"}, {"veuille", "désirer"}, {"veuillent", "désirer"},
    {"voulant", "désirer"}, {"voulu", "désirer"}, {"vouloir", "désirer"}, {"dois", "devoir"},
    {"doit", "devoir"}, {"devons", "devoir"}, {"devez", "devoir"}, {"doivent", "devoir"},
    {"devais", "devoir"}, {"devait", "devoir"}, {"devions", "devoir"}, {"deviez", "devoir"},
    {"devaient", "devoir"}, {"devrai", "devoir"}, {"devras", "devoir"}, {"devra", "devoir"},
    {"devrons", "devoir"}, {"devrez", "devoir"}, {"devront", "devoir"}, {"devrais", "devoir"},
    {"devrait", "devoir"}, {"devraient", "devoir"}, {"doive", "devoir"}, {"devant", "devoir"},
    {"sais", "savoir"}, {"sait", "savoir"}, {"savons", "savoir"}, {"savez", "savoir"},
    {"savent", "savoir"}, {"savais", "savoir"}, {"savait", "savoir"}, {"savions", "savoir"},
    {"saviez", "savoir"}, {"savaient", "savoir"}, {"saurai", "savoir"}, {"sauras", "savoir"},
    {"saura", "savoir"}, {"saurons", "savoir"}, {"saurez", "savoir"}, {"sauront", "savoir"},
    {"saurais", "savoir"}, {"saurait", "savoir"}, {"sauraient", "savoir"}, {"sache", "savoir"},
    {"saches", "savoir"}, {"sachant", "savoir"}, {"su", "savoir"}, {"viens", "venir"},
    {"vient", "venir"}, {"venons", "venir"}, {"venez", "venir"}, {"viennent", "venir"},
    {"venais", "venir"}, {"venait", "venir"}, {"venions", "venir"}, {"veniez", "venir"},
    {"venaient", "venir"}, {"viendrai", "venir"}, {"viendras", "venir"}, {"viendra", "venir"},
    {"viendrons", "venir"}, {"viendrez", "venir"}, {"viendront", "venir"}, {"viendrais", "venir"},
    {"viendrait", "venir"}, {"vienne", "venir"}, {"viennes", "venir"}, {"venant", "venir"},
    {"vois", "voir"}, {"voit", "voir"}, {"voyons", "voir"}, {"voyez", "voir"}, {"voient", "voir"},
    {"voyais", "voir"}, {"voyait", "voir"}, {"voyions", "voir"}, {"voyiez", "voir"},
    {"voyaient", "voir"}, {"verrai", "voir"}, {"verras", "voir"}, {"verra", "voir"},
    {"verrons", "voir"}, {"verrez", "voir"}, {"verront", "voir"}, {"verrais", "voir"},
    {"verrait", "voir"}, {"voie", "voir"}, {"voyant", "voir"}, {"prends", "prendre"},
    {"prend", "prendre"}, {"prenons", "prendre"}, {"prenez", "prendre"}, {"prennent", "prendre"},
    {"prenais", "prendre"}, {"prenait", "prendre"}, {"prenions", "prendre"}, {"preniez", "prendre"},
    {"prenaient", "prendre"}, {"prendrai", "prendre"}, {"prendras", "prendre"},
    {"prendra", "prendre"}, {"prendrons", "prendre"}, {"prendrez", "prendre"},
    {"prendront", "prendre"}, {"prendrais", "prendre"}, {"prendrait", "prendre"},
    {"prenne", "prendre"}, {"prennes", "prendre"}, {"prenant", "prendre"}, {"dis", "dire"},
    {"disons", "dire"}, {"dites", "dire"}, {"disent", "dire"}, {"disais", "dire"},
    {"disait", "dire"}, {"disions", "dire"}, {"disiez", "dire"}, {"disaient", "dire"},
    {"dirai", "dire"}, {"diras", "dire"}, {"dira", "dire"}, {"dirons", "dire"}, {"direz", "dire"},
    {"diront", "dire"}, {"dirais", "dire"}, {"dirait", "dire"}, {"dise", "dire"},
    {"disant", "dire"}, {"mets", "mettre"}, {"met", "mettre"}, {"mettons", "mettre"},
    {"mettez", "mettre"}, {"mettent", "mettre"}, {"mettais", "mettre"}, {"mettait", "mettre"},
    {"mettions", "mettre"}, {"mettiez", "mettre"}, {"mettaient", "mettre"}, {"mettrai", "mettre"},
    {"mettras", "mettre"}, {"mettra", "mettre"}, {"mettrons", "mettre"}, {"mettrez", "mettre"},
    {"mettront", "mettre"}, {"mettrais", "mettre"}, {"mettrait", "mettre"}, {"mette", "mettre"},
    {"mettes", "mettre"}, {"mis", "mettre"}, {"mise", "mettre"}, {"mettant", "mettre"},
    {"pars", "partir"}, {"part", "partir"}, {"partons", "partir"}, {"partez", "partir"},
    {"partent", "partir"}, {"partais", "partir"}, {"partait", "partir"}, {"partions", "partir"},
    {"partiez", "partir"}, {"partaient", "partir"}, {"partirai", "partir"}, {"partiras", "partir"},
    {"partira", "partir"}, {"partirons", "partir"}, {"partirez", "partir"}, {"partiront", "partir"},
    {"partirais", "partir"}, {"partirait", "partir"}, {"parte", "partir"}, {"partant", "partir"},
    {"ecris", "écrire"}, {"ecrit", "écrire"}, {"ecrivons", "écrire"}, {"ecrivez", "écrire"},
    {"ecrivent", "écrire"}, {"ecrivais", "écrire"}, {"ecrivait", "écrire"}, {"ecrivions", "écrire"},
    {"ecriviez", "écrire"}, {"ecrivaient", "écrire"}, {"ecrirai", "écrire"}, {"ecriras", "écrire"},
    {"ecrira", "écrire"}, {"ecrirait", "écrire"}, {"ecrive", "écrire"}, {"ecrivant", "écrire"},
    {"lis", "lire"}, {"lit", "lire"}, {"lisons", "lire"}, {"lisez", "lire"}, {"lisent", "lire"},
    {"lisais", "lire"}, {"lisait", "lire"}, {"lisions", "lire"}, {"lisiez", "lire"},
    {"lisaient", "lire"}, {"lirai", "lire"}, {"liras", "lire"}, {"lira", "lire"},
    {"lirait", "lire"}, {"lise", "lire"}, {"lisant", "lire"}, {"lu", "lire"}, {"lue", "lire"},
    {"crois", "croire"}, {"croit", "croire"}, {"croyons", "croire"}, {"croyez", "croire"},
    {"croient", "croire"}, {"croyais", "croire"}, {"croyait", "croire"}, {"croyions", "croire"},
    {"croyiez", "croire"}, {"croyaient", "croire"}, {"croirai", "croire"}, {"croiras", "croire"},
    {"croira", "croire"}, {"croirait", "croire"}, {"croie", "croire"}, {"croyant", "croire"},
    {"cru", "croire"}, {"crue", "croire"}, {"vis", "vivre"}, {"vit", "vivre"}, {"vivons", "vivre"},
    {"vivez", "vivre"}, {"vivent", "vivre"}, {"vivais", "vivre"}, {"vivait", "vivre"},
    {"vivions", "vivre"}, {"viviez", "vivre"}, {"vivaient", "vivre"}, {"vivrai", "vivre"},
    {"vivras", "vivre"}, {"vivra", "vivre"}, {"vivrait", "vivre"}, {"vive", "vivre"},
    {"vivant", "vivre"}, {"vecu", "vivre"}, {"meurs", "mourir"}, {"meurt", "mourir"},
    {"mourons", "mourir"}, {"mourez", "mourir"}, {"meurent", "mourir"}, {"mourais", "mourir"},
    {"mourait", "mourir"}, {"mourrai", "mourir"}, {"mourra", "mourir"}, {"mourrait", "mourir"},
    {"meure", "mourir"}, {"mourant", "mourir"}, {"recois", "recevoir"}, {"recoit", "recevoir"},
    {"recevons", "recevoir"}, {"recevez", "recevoir"}, {"recoivent", "recevoir"},
    {"recevais", "recevoir"}, {"recevait", "recevoir"}, {"recevrai", "recevoir"},
    {"recevra", "recevoir"}, {"recevrait", "recevoir"}, {"recoive", "recevoir"},
    {"recevant", "recevoir"}, {"recu", "recevoir"}, {"recue", "recevoir"}, {"suit", "suivre"},
    {"suivons", "suivre"}, {"suivez", "suivre"}, {"suivent", "suivre"}, {"suivais", "suivre"},
    {"suivait", "suivre"}, {"suivrai", "suivre"}, {"suivra", "suivre"}, {"suivrait", "suivre"},
    {"suive", "suivre"}, {"suivant", "suivre"}, {"suivi", "suivre"}, {"ecoute", "écouter"},
    {"ecoutes", "écouter"}, {"ecoutons", "écouter"}, {"ecoutez", "écouter"},
    {"ecoutent", "écouter"}, {"les", "le"}, {"la", "le"}, {"l", "le"}, {"une", "un"}, {"au", "à"},
    {"aux", "à"}, {"ces", "ceci"}, {"cet", "ceci"}, {"cette", "ceci"}, {"ce", "ceci"}, {"j", "je"},
    {"vous", "tu"}, {"te", "tu"}, {"t", "tu"}, {"elles", "ils"}, {"me", "moi"}, {"m", "moi"},
    {"se", "soi"}, {"s", "soi"}, {"ne", "pas"}, {"n", "pas"}, {"d", "de"}, {"qu", "que"},
    {"jusqu", "que"}, {"lorsqu", "que"}, {"puisqu", "que"}, {"quoiqu", "que"}, {"belle", "beau"},
    {"belles", "beau"}, {"bel", "beau"}, {"beaux", "beau"}, {"nouvelle", "nouveau"},
    {"nouvelles", "nouveau"}, {"nouveaux", "nouveau"}, {"nouvel", "nouveau"}, {"vieille", "vieux"},
    {"vieilles", "vieux"}, {"vieil", "vieux"}, {"folle", "fou"}, {"folles", "fou"}, {"fous", "fou"},
    {"blanche", "blanc"}, {"blanches", "blanc"}, {"blancs", "blanc"}, {"longue", "long"},
    {"longues", "long"}, {"longs", "long"}, {"fraiche", "frais"}, {"fraiches", "frais"},
    {"douce", "doux"}, {"douces", "doux"}, {"fausse", "faux"}, {"fausses", "faux"},
    {"grosse", "gros"}, {"grosses", "gros"}, {"yeux", "œil"}, {"bonne", "bon"}, {"bonnes", "bon"},
    {"bons", "bon"}, {"mauvaise", "mauvais"}, {"mauvaises", "mauvais"}, {"heureuse", "heureux"},
    {"heureuses", "heureux"}, {NULL, NULL}
};

static const char *const DE_IRREGULAR[][2] = {
    {"bin", "sein"}, {"bist", "sein"}, {"ist", "sein"}, {"sind", "sein"}, {"seid", "sein"},
    {"war", "sein"}, {"warst", "sein"}, {"waren", "sein"}, {"wart", "sein"}, {"gewesen", "sein"},
    {"sei", "sein"}, {"seist", "sein"}, {"seien", "sein"}, {"ware", "sein"}, {"seiend", "sein"},
    {"habe", "haben"}, {"hast", "haben"}, {"hat", "haben"}, {"habt", "haben"}, {"hatte", "haben"},
    {"hattest", "haben"}, {"hatten", "haben"}, {"hattet", "haben"}, {"gehabt", "haben"},
    {"habend", "haben"}, {"werde", "werden"}, {"wirst", "werden"}, {"wird", "werden"},
    {"werdet", "werden"}, {"wurde", "werden"}, {"wurdest", "werden"}, {"wurden", "werden"},
    {"wurdet", "werden"}, {"geworden", "werden"}, {"kann", "können"}, {"kannst", "können"},
    {"konnt", "können"}, {"konnte", "können"}, {"konntest", "können"}, {"konnten", "können"},
    {"konntet", "können"}, {"gekonnt", "können"}, {"muss", "müssen"}, {"musst", "müssen"},
    {"musste", "müssen"}, {"musstest", "müssen"}, {"mussten", "müssen"}, {"musstet", "müssen"},
    {"gemusst", "müssen"}, {"will", "wollen"}, {"willst", "wollen"}, {"wollt", "wollen"},
    {"wollte", "wollen"}, {"wolltest", "wollen"}, {"wollten", "wollen"}, {"wolltet", "wollen"},
    {"gewollt", "wollen"}, {"sollst", "soll"}, {"sollt", "soll"}, {"sollte", "soll"},
    {"solltest", "soll"}, {"sollten", "soll"}, {"solltet", "soll"}, {"sollen", "soll"},
    {"gesollt", "soll"}, {"darf", "dürfen"}, {"darfst", "dürfen"}, {"durft", "dürfen"},
    {"durfte", "dürfen"}, {"durftest", "dürfen"}, {"durften", "dürfen"}, {"durftet", "dürfen"},
    {"gedurft", "dürfen"}, {"weiss", "wissen"}, {"weisst", "wissen"}, {"wisst", "wissen"},
    {"wusste", "wissen"}, {"wusstest", "wissen"}, {"wussten", "wissen"}, {"wusstet", "wissen"},
    {"gewusst", "wissen"}, {"geht", "gehen"}, {"gehst", "gehen"}, {"ging", "gehen"},
    {"gingst", "gehen"}, {"gingen", "gehen"}, {"gingt", "gehen"}, {"gegangen", "gehen"},
    {"gehend", "gehen"}, {"kommt", "kommen"}, {"kommst", "kommen"}, {"kam", "kommen"},
    {"kamst", "kommen"}, {"kamen", "kommen"}, {"kamt", "kommen"}, {"gekommen", "kommen"},
    {"kommend", "kommen"}, {"gibt", "geben"}, {"gibst", "geben"}, {"gebt", "geben"},
    {"gab", "geben"}, {"gabst", "geben"}, {"gaben", "geben"}, {"gabt", "geben"},
    {"gegeben", "geben"}, {"gebend", "geben"}, {"nimmt", "nehmen"}, {"nimmst", "nehmen"},
    {"nehmt", "nehmen"}, {"nahm", "nehmen"}, {"nahmst", "nehmen"}, {"nahmen", "nehmen"},
    {"nahmt", "nehmen"}, {"genommen", "nehmen"}, {"nehmend", "nehmen"}, {"sieht", "sehen"},
    {"siehst", "sehen"}, {"seht", "sehen"}, {"sah", "sehen"}, {"sahst", "sehen"},
    {"sahen", "sehen"}, {"saht", "sehen"}, {"gesehen", "sehen"}, {"sehend", "sehen"},
    {"isst", "essen"}, {"esst", "essen"}, {"ass", "essen"}, {"assen", "essen"},
    {"gegessen", "essen"}, {"essend", "essen"}, {"fahrt", "fahren"}, {"fahrst", "fahren"},
    {"fuhr", "fahren"}, {"fuhrst", "fahren"}, {"fuhren", "fahren"}, {"gefahren", "fahren"},
    {"liest", "lesen"}, {"lest", "lesen"}, {"las", "lesen"}, {"lasen", "lesen"},
    {"gelesen", "lesen"}, {"lesend", "lesen"}, {"spricht", "sprechen"}, {"sprichst", "sprechen"},
    {"sprecht", "sprechen"}, {"sprach", "sprechen"}, {"sprachen", "sprechen"},
    {"gesprochen", "sprechen"}, {"fand", "finden"}, {"fandst", "finden"}, {"fanden", "finden"},
    {"gefunden", "finden"}, {"findend", "finden"}, {"brachte", "bringen"}, {"brachtest", "bringen"},
    {"brachten", "bringen"}, {"gebracht", "bringen"}, {"bringend", "bringen"}, {"dachte", "denken"},
    {"dachtest", "denken"}, {"dachten", "denken"}, {"gedacht", "denken"}, {"denkend", "denken"},
    {"stand", "stehen"}, {"standen", "stehen"}, {"gestanden", "stehen"}, {"stehend", "stehen"},
    {"sass", "sitzen"}, {"sassen", "sitzen"}, {"gesessen", "sitzen"}, {"sitzend", "sitzen"},
    {"schrieb", "schreiben"}, {"schriebst", "schreiben"}, {"schrieben", "schreiben"},
    {"geschrieben", "schreiben"}, {"schreibend", "schreiben"}, {"lasst", "lassen"},
    {"liess", "lassen"}, {"liessen", "lassen"}, {"gelassen", "lassen"}, {"lassend", "lassen"},
    {"tue", "tun"}, {"tust", "tun"}, {"tut", "tun"}, {"tat", "tun"}, {"tatest", "tun"},
    {"taten", "tun"}, {"getan", "tun"}, {"die", "der"}, {"das", "der"}, {"den", "der"},
    {"dem", "der"}, {"des", "der"}, {"eine", "ein"}, {"einen", "ein"}, {"einem", "ein"},
    {"einer", "ein"}, {"eines", "ein"}, {"mich", "ich"}, {"mir", "ich"}, {"dich", "du"},
    {"dir", "du"}, {"ihn", "er"}, {"ihm", "er"}, {"ihnen", "sie"}, {"uns", "wir"}, {"euch", "ihr"},
    {"im", "in"}, {"ins", "in"}, {"zum", "zu"}, {"zur", "zu"}, {"vom", "von"}, {"beim", "bei"},
    {"furs", "für"}, {"aufs", "auf"}, {"ums", "um"}, {"nich", "nicht"}, {"besser", "gut"},
    {"beste", "gut"}, {"besten", "gut"}, {"bester", "gut"}, {"besseren", "gut"}, {"mehr", "viel"},
    {"meisten", "viel"}, {"meiste", "viel"}, {"grosser", "groß"}, {"grosste", "groß"},
    {"grossten", "groß"}, {"manner", "Mann"}, {"kinder", "Kind"}, {"hauser", "Haus"},
    {"frauen", "Frau"}, {"bucher", "Buch"}, {NULL, NULL}
};

static const char *const ES_IRREGULAR[][2] = {
    {"soy", "ser"}, {"eres", "ser"}, {"es", "ser"}, {"somos", "ser"}, {"sois", "ser"},
    {"son", "ser"}, {"era", "ser"}, {"eras", "ser"}, {"eramos", "ser"}, {"erais", "ser"},
    {"eran", "ser"}, {"fui", "ser"}, {"fuiste", "ser"}, {"fue", "ser"}, {"fuimos", "ser"},
    {"fuisteis", "ser"}, {"fueron", "ser"}, {"sere", "ser"}, {"seras", "ser"}, {"sera", "ser"},
    {"seremos", "ser"}, {"seran", "ser"}, {"seria", "ser"}, {"serias", "ser"}, {"serian", "ser"},
    {"sea", "ser"}, {"seas", "ser"}, {"seamos", "ser"}, {"sean", "ser"}, {"siendo", "ser"},
    {"sido", "ser"}, {"estoy", "estar"}, {"estas", "estar"}, {"esta", "estar"},
    {"estamos", "estar"}, {"estais", "estar"}, {"estan", "estar"}, {"estaba", "estar"},
    {"estabas", "estar"}, {"estabamos", "estar"}, {"estaban", "estar"}, {"estuve", "estar"},
    {"estuviste", "estar"}, {"estuvo", "estar"}, {"estuvieron", "estar"}, {"estare", "estar"},
    {"estara", "estar"}, {"estaria", "estar"}, {"este", "estar"}, {"estes", "estar"},
    {"esten", "estar"}, {"estando", "estar"}, {"estado", "estar"}, {"voy", "ir"}, {"vas", "ir"},
    {"va", "ir"}, {"vamos", "ir"}, {"vais", "ir"}, {"van", "ir"}, {"iba", "ir"}, {"ibas", "ir"},
    {"ibamos", "ir"}, {"iban", "ir"}, {"ire", "ir"}, {"iras", "ir"}, {"ira", "ir"},
    {"iremos", "ir"}, {"iran", "ir"}, {"iria", "ir"}, {"vaya", "ir"}, {"vayas", "ir"},
    {"vayan", "ir"}, {"yendo", "ir"}, {"ido", "ir"}, {"he", "haber"}, {"has", "haber"},
    {"ha", "haber"}, {"hemos", "haber"}, {"habeis", "haber"}, {"han", "haber"}, {"habia", "haber"},
    {"habias", "haber"}, {"habian", "haber"}, {"habra", "haber"}, {"habria", "haber"},
    {"haya", "haber"}, {"hayan", "haber"}, {"habiendo", "haber"}, {"habido", "haber"},
    {"tengo", "tener"}, {"tienes", "tener"}, {"tiene", "tener"}, {"tenemos", "tener"},
    {"teneis", "tener"}, {"tienen", "tener"}, {"tenia", "tener"}, {"tenias", "tener"},
    {"tenian", "tener"}, {"tuve", "tener"}, {"tuviste", "tener"}, {"tuvo", "tener"},
    {"tuvieron", "tener"}, {"tendre", "tener"}, {"tendra", "tener"}, {"tendria", "tener"},
    {"tenga", "tener"}, {"tengas", "tener"}, {"tengan", "tener"}, {"teniendo", "tener"},
    {"tenido", "tener"}, {"hago", "hacer"}, {"haces", "hacer"}, {"hace", "hacer"},
    {"hacemos", "hacer"}, {"haceis", "hacer"}, {"hacen", "hacer"}, {"hacia", "hacer"},
    {"hacias", "hacer"}, {"hacian", "hacer"}, {"hice", "hacer"}, {"hizo", "hacer"},
    {"hicieron", "hacer"}, {"hare", "hacer"}, {"hara", "hacer"}, {"haria", "hacer"},
    {"haga", "hacer"}, {"hagas", "hacer"}, {"hagan", "hacer"}, {"haciendo", "hacer"},
    {"hecho", "hacer"}, {"puedo", "poder"}, {"puedes", "poder"}, {"puede", "poder"},
    {"podemos", "poder"}, {"podeis", "poder"}, {"pueden", "poder"}, {"podia", "poder"},
    {"podias", "poder"}, {"podian", "poder"}, {"pude", "poder"}, {"pudo", "poder"},
    {"pudieron", "poder"}, {"podre", "poder"}, {"podra", "poder"}, {"podria", "poder"},
    {"pueda", "poder"}, {"puedas", "poder"}, {"puedan", "poder"}, {"pudiendo", "poder"},
    {"podido", "poder"}, {"quiero", "querer"}, {"quieres", "querer"}, {"quiere", "querer"},
    {"queremos", "querer"}, {"quereis", "querer"}, {"quieren", "querer"}, {"queria", "querer"},
    {"querias", "querer"}, {"querian", "querer"}, {"quise", "querer"}, {"quiso", "querer"},
    {"quisieron", "querer"}, {"querre", "querer"}, {"querra", "querer"}, {"querria", "querer"},
    {"quiera", "querer"}, {"quieran", "querer"}, {"queriendo", "querer"}, {"querido", "querer"},
    {"digo", "decir"}, {"dices", "decir"}, {"dice", "decir"}, {"decimos", "decir"},
    {"decis", "decir"}, {"dicen", "decir"}, {"decia", "decir"}, {"decias", "decir"},
    {"decian", "decir"}, {"dije", "decir"}, {"dijo", "decir"}, {"dijeron", "decir"},
    {"dire", "decir"}, {"dira", "decir"}, {"diria", "decir"}, {"diga", "decir"}, {"digas", "decir"},
    {"digan", "decir"}, {"diciendo", "decir"}, {"dicho", "decir"}, {"vengo", "venir"},
    {"vienes", "venir"}, {"viene", "venir"}, {"venimos", "venir"}, {"venis", "venir"},
    {"vienen", "venir"}, {"venia", "venir"}, {"venias", "venir"}, {"venian", "venir"},
    {"vine", "venir"}, {"vino", "venir"}, {"vinieron", "venir"}, {"vendre", "venir"},
    {"vendra", "venir"}, {"vendria", "venir"}, {"venga", "venir"}, {"vengan", "venir"},
    {"viniendo", "venir"}, {"venido", "venir"}, {"veo", "ver"}, {"ves", "ver"}, {"ve", "ver"},
    {"vemos", "ver"}, {"veis", "ver"}, {"ven", "ver"}, {"veia", "ver"}, {"veias", "ver"},
    {"veian", "ver"}, {"vi", "ver"}, {"vio", "ver"}, {"vieron", "ver"}, {"vere", "ver"},
    {"vera", "ver"}, {"veria", "ver"}, {"vea", "ver"}, {"vean", "ver"}, {"viendo", "ver"},
    {"visto", "ver"}, {"doy", "dar"}, {"das", "dar"}, {"da", "dar"}, {"damos", "dar"},
    {"dais", "dar"}, {"dan", "dar"}, {"daba", "dar"}, {"dabas", "dar"}, {"daban", "dar"},
    {"di", "dar"}, {"dio", "dar"}, {"dieron", "dar"}, {"dare", "dar"}, {"dara", "dar"},
    {"daria", "dar"}, {"de", "dar"}, {"den", "dar"}, {"dando", "dar"}, {"dado", "dar"},
    {"se", "saber"}, {"sabes", "saber"}, {"sabe", "saber"}, {"sabemos", "saber"},
    {"sabeis", "saber"}, {"saben", "saber"}, {"sabia", "saber"}, {"sabias", "saber"},
    {"sabian", "saber"}, {"supe", "saber"}, {"supo", "saber"}, {"supieron", "saber"},
    {"sabre", "saber"}, {"sabra", "saber"}, {"sabria", "saber"}, {"sepa", "saber"},
    {"sepan", "saber"}, {"sabiendo", "saber"}, {"sabido", "saber"}, {"pongo", "poner"},
    {"pones", "poner"}, {"pone", "poner"}, {"ponemos", "poner"}, {"poneis", "poner"},
    {"ponen", "poner"}, {"ponia", "poner"}, {"ponias", "poner"}, {"ponian", "poner"},
    {"puse", "poner"}, {"puso", "poner"}, {"pusieron", "poner"}, {"pondre", "poner"},
    {"pondra", "poner"}, {"pondria", "poner"}, {"ponga", "poner"}, {"pongan", "poner"},
    {"poniendo", "poner"}, {"puesto", "poner"}, {"salgo", "salir"}, {"sales", "salir"},
    {"sale", "salir"}, {"salimos", "salir"}, {"salis", "salir"}, {"salen", "salir"},
    {"salia", "salir"}, {"salias", "salir"}, {"salian", "salir"}, {"sali", "salir"},
    {"salio", "salir"}, {"salieron", "salir"}, {"saldre", "salir"}, {"saldra", "salir"},
    {"saldria", "salir"}, {"salga", "salir"}, {"salgan", "salir"}, {"saliendo", "salir"},
    {"salido", "salir"}, {"leo", "leer"}, {"lees", "leer"}, {"lee", "leer"}, {"leemos", "leer"},
    {"leeis", "leer"}, {"leen", "leer"}, {"leia", "leer"}, {"leias", "leer"}, {"leian", "leer"},
    {"lei", "leer"}, {"leyo", "leer"}, {"leyeron", "leer"}, {"leere", "leer"}, {"leeria", "leer"},
    {"lea", "leer"}, {"lean", "leer"}, {"leyendo", "leer"}, {"leido", "leer"}, {"oigo", "oír"},
    {"oyes", "oír"}, {"oye", "oír"}, {"oimos", "oír"}, {"ois", "oír"}, {"oyen", "oír"},
    {"oia", "oír"}, {"oyo", "oír"}, {"oyeron", "oír"}, {"oire", "oír"}, {"oiga", "oír"},
    {"oyendo", "oír"}, {"oido", "oír"}, {"la", "el"}, {"los", "el"}, {"las", "el"}, {"lo", "el"},
    {"una", "un"}, {"unos", "un"}, {"unas", "un"}, {"del", "de"}, {"al", "a"}, {"me", "yo"},
    {"nos", "nosotros"}, {"te", "tú"}, {"ti", "tú"}, {"les", "ellos"}, {"ellas", "ellos"},
    {"estos", "este"}, {"esa", "ese"}, {"esos", "ese"}, {"esas", "ese"}, {"mis", "mi"},
    {"tus", "tu"}, {"sus", "su"}, {"nuestra", "nuestro"}, {"nuestros", "nuestro"},
    {"nuestras", "nuestro"}, {"mucha", "mucho"}, {"muchos", "mucho"}, {"muchas", "mucho"},
    {"buena", "bueno"}, {"buenos", "bueno"}, {"buenas", "bueno"}, {"buen", "bueno"},
    {"mejores", "mejor"}, {"mala", "malo"}, {"malos", "malo"}, {"malas", "malo"}, {"mal", "malo"},
    {"gran", "grande"}, {"grandes", "grande"}, {NULL, NULL}
};

static const char *const HU_IRREGULAR[][2] = {
    {"vagyok", "van"}, {"vagy", "van"}, {"vagyunk", "van"}, {"vagytok", "van"}, {"vannak", "van"},
    {"volt", "van"}, {"voltam", "van"}, {"voltal", "van"}, {"voltunk", "van"}, {"voltatok", "van"},
    {"voltak", "van"}, {"lesz", "van"}, {"leszek", "van"}, {"leszel", "van"}, {"leszunk", "van"},
    {"lesznek", "van"}, {"lett", "van"}, {"lettem", "van"}, {"legyen", "van"}, {"lenni", "van"},
    {"megyek", "megy"}, {"mesz", "megy"}, {"megyunk", "megy"}, {"mentek", "megy"},
    {"mennek", "megy"}, {"ment", "megy"}, {"mentem", "megy"}, {"mentel", "megy"},
    {"mentunk", "megy"}, {"menni", "megy"}, {"menjen", "megy"}, {"jovok", "jön"}, {"jossz", "jön"},
    {"jovunk", "jön"}, {"jottok", "jön"}, {"jonnek", "jön"}, {"jott", "jön"}, {"jottem", "jön"},
    {"jottel", "jön"}, {"jottunk", "jön"}, {"jonni", "jön"}, {"jojjon", "jön"}, {"teszek", "tesz"},
    {"teszel", "tesz"}, {"teszunk", "tesz"}, {"tesztek", "tesz"}, {"tesznek", "tesz"},
    {"tett", "tesz"}, {"tettem", "tesz"}, {"tettel", "tesz"}, {"tettunk", "tesz"},
    {"tenni", "tesz"}, {"tegyen", "tesz"}, {"veszek", "vesz"}, {"veszel", "vesz"},
    {"veszunk", "vesz"}, {"vesztek", "vesz"}, {"vesznek", "vesz"}, {"vett", "vesz"},
    {"vettem", "vesz"}, {"vettel", "vesz"}, {"vettunk", "vesz"}, {"venni", "vesz"},
    {"vegyen", "vesz"}, {"eszem", "eszik"}, {"eszel", "eszik"}, {"eszunk", "eszik"},
    {"esztek", "eszik"}, {"esznek", "eszik"}, {"evett", "eszik"}, {"ettem", "eszik"},
    {"ettel", "eszik"}, {"ettunk", "eszik"}, {"enni", "eszik"}, {"egyen", "eszik"},
    {"alszom", "alszik"}, {"alszol", "alszik"}, {"alszunk", "alszik"}, {"alszotok", "alszik"},
    {"alszanak", "alszik"}, {"aludt", "alszik"}, {"aludtam", "alszik"}, {"aludni", "alszik"},
    {"latok", "lát"}, {"latsz", "lát"}, {"latunk", "lát"}, {"lattok", "lát"}, {"latnak", "lát"},
    {"latott", "lát"}, {"lattam", "lát"}, {"lattal", "lát"}, {"lattunk", "lát"}, {"latni", "lát"},
    {"latja", "lát"}, {"engem", "én"}, {"nekem", "én"}, {"velem", "én"}, {"tolem", "én"},
    {"hozzam", "én"}, {"nalam", "én"}, {"teged", "te"}, {"neked", "te"}, {"veled", "te"},
    {"toled", "te"}, {"hozzad", "te"}, {"nalad", "te"}, {"ot", "ő"}, {"neki", "ő"}, {"vele", "ő"},
    {"tole", "ő"}, {"hozza", "ő"}, {"nala", "ő"}, {"minket", "mi"}, {"nekunk", "mi"},
    {"velunk", "mi"}, {"oket", "ők"}, {"nekik", "ők"}, {"veluk", "ők"}, {"ezt", "ez"},
    {"ennek", "ez"}, {"ebben", "ez"}, {"erre", "ez"}, {"ezzel", "ez"}, {"ettol", "ez"},
    {"innen", "ez"}, {"azt", "az"}, {"annak", "az"}, {"abban", "az"}, {"arra", "az"},
    {"azzal", "az"}, {"attol", "az"}, {"onnan", "az"}, {"egyet", "egy"}, {"egyik", "egy"},
    {"egyetlen", "egy"}, {"jobb", "jó"}, {"legjobb", "jó"}, {"tobb", "sok"}, {"legtobb", "sok"},
    {"nagyobb", "nagy"}, {"legnagyobb", "nagy"}, {"kisebb", "kicsi"}, {"legkisebb", "kicsi"},
    {"kis", "kicsi"}, {"szebb", "szép"}, {"legszebb", "szép"}, {"jobban", "jól"}, {"sem", "nem"},
    {"se", "nem"}, {NULL, NULL}
};

static const SufRule FR_RULES[] = {
    {"issaient", {"ir", NULL}, 0},
    {"issions", {"ir", NULL}, 0},
    {"eraient", {"er", NULL}, 0},
    {"iraient", {"ir", NULL}, 0},
    {"issiez", {"ir", NULL}, 0},
    {"issais", {"ir", NULL}, 0},
    {"issait", {"ir", NULL}, 0},
    {"issant", {"ir", NULL}, 0},
    {"issons", {"ir", NULL}, 0},
    {"issent", {"ir", NULL}, 0},
    {"erions", {"er", NULL}, 0},
    {"irions", {"ir", NULL}, 0},
    {"raient", {"re", "r", NULL}, 0},
    {"trices", {"teur", NULL}, 0},
    {"iennes", {"ien", NULL}, 0},
    {"issez", {"ir", NULL}, 0},
    {"eriez", {"er", NULL}, 0},
    {"erais", {"er", NULL}, 0},
    {"erait", {"er", NULL}, 0},
    {"erons", {"er", NULL}, 0},
    {"eront", {"er", NULL}, 0},
    {"iriez", {"ir", NULL}, 0},
    {"irais", {"ir", NULL}, 0},
    {"irait", {"ir", NULL}, 0},
    {"irons", {"ir", NULL}, 0},
    {"iront", {"ir", NULL}, 0},
    {"rions", {"re", "r", NULL}, 0},
    {"aient", {"er", "re", "ir", "r", NULL}, 0},
    {"euses", {"eux", "eur", NULL}, 0},
    {"trice", {"teur", NULL}, 0},
    {"ienne", {"ien", NULL}, 0},
    {"onnes", {"on", NULL}, 0},
    {"ettes", {"et", NULL}, 0},
    {"elles", {"el", NULL}, 0},
    {"antes", {"ant", NULL}, 0},
    {"entes", {"ent", NULL}, 0},
    {"ement", {"e", "", NULL}, 0},
    {"erez", {"er", NULL}, 0},
    {"erai", {"er", NULL}, 0},
    {"eras", {"er", NULL}, 0},
    {"irez", {"ir", NULL}, 0},
    {"irai", {"ir", NULL}, 0},
    {"iras", {"ir", NULL}, 0},
    {"riez", {"re", "r", NULL}, 0},
    {"rais", {"re", "r", NULL}, 0},
    {"rait", {"re", "r", NULL}, 0},
    {"rons", {"re", "r", NULL}, 0},
    {"ront", {"re", "r", NULL}, 0},
    {"ions", {"er", "re", "ir", "r", NULL}, 0},
    {"eaux", {"eau", NULL}, 0},
    {"euse", {"eux", "eur", NULL}, 0},
    {"ives", {"if", NULL}, 0},
    {"onne", {"on", NULL}, 0},
    {"ette", {"et", NULL}, 0},
    {"elle", {"el", NULL}, 0},
    {"eres", {"er", NULL}, 0},
    {"ales", {"al", NULL}, 0},
    {"ante", {"ant", NULL}, 0},
    {"ente", {"ent", NULL}, 0},
    {"ment", {"", "e", NULL}, 0},
    {"ira", {"ir", NULL}, 0},
    {"rez", {"re", "r", NULL}, 0},
    {"rai", {"re", "r", NULL}, 0},
    {"ras", {"re", "r", NULL}, 0},
    {"iez", {"er", "re", "ir", "r", NULL}, 0},
    {"ais", {"er", "re", "ir", "r", NULL}, 0},
    {"ait", {"er", "re", "ir", "r", NULL}, 0},
    {"ons", {"er", "re", "ir", "r", NULL}, 0},
    {"ent", {"er", "ir", "re", NULL}, 0},
    {"ant", {"er", "re", "ir", "r", NULL}, 0},
    {"aux", {"al", "ail", NULL}, 0},
    {"ive", {"if", NULL}, 0},
    {"ere", {"er", NULL}, 0},
    {"ale", {"al", NULL}, 0},
    {"ues", {"u", "re", "oir", NULL}, 0},
    {"ies", {"ir", "", NULL}, 0},
    {"ees", {"er", "", NULL}, 0},
    {"ra", {"re", "r", NULL}, 0},
    {"ez", {"er", "re", "ir", "r", NULL}, 0},
    {"ue", {"u", "re", "oir", NULL}, 0},
    {"us", {"u", "re", "oir", NULL}, 0},
    {"ie", {"ir", "", NULL}, 0},
    {"is", {"ir", "", "re", NULL}, 0},
    {"it", {"ir", "re", NULL}, 0},
    {"ee", {"er", "", NULL}, 0},
    {"es", {"", "er", "r", "re", NULL}, 0},
    {"u", {"re", "oir", NULL}, 0},
    {"i", {"ir", NULL}, 0},
    {"e", {"", "er", "r", NULL}, 0},
    {"s", {"", "er", "re", "ir", NULL}, 0},
    {"x", {"", NULL}, 0},
    {"t", {"", "er", "re", "ir", NULL}, 0},
};

static const SufRule DE_RULES[] = {
    {"sten", {"", NULL}, 0},
    {"ster", {"", NULL}, 0},
    {"stes", {"", NULL}, 0},
    {"stem", {"", NULL}, 0},
    {"test", {"en", "n", NULL}, 0},
    {"ste", {"", NULL}, 0},
    {"tet", {"en", "n", NULL}, 0},
    {"ten", {"en", "n", NULL}, 0},
    {"est", {"en", "n", "", NULL}, 0},
    {"end", {"en", "n", NULL}, 0},
    {"nen", {"", NULL}, 0},
    {"ern", {"", NULL}, 0},
    {"te", {"en", "n", NULL}, 0},
    {"en", {"", "e", "en", NULL}, 0},
    {"er", {"", "e", NULL}, 0},
    {"em", {"", NULL}, 0},
    {"es", {"", "e", NULL}, 0},
    {"st", {"en", "n", "", NULL}, 0},
    {"et", {"en", "n", NULL}, 0},
    {"e", {"", "en", "n", NULL}, 0},
    {"n", {"", "e", NULL}, 0},
    {"s", {"", NULL}, 0},
    {"t", {"en", "n", "", NULL}, 0},
};

static const SufRule ES_RULES[] = {
    {"abamos", {"ar", NULL}, 1},
    {"aremos", {"ar", NULL}, 1},
    {"amente", {"o", "a", NULL}, 0},
    {"iendo", {"er", "ir", NULL}, 1},
    {"yendo", {"er", "ir", NULL}, 1},
    {"abais", {"ar", NULL}, 1},
    {"iamos", {"er", "ir", NULL}, 1},
    {"areis", {"ar", NULL}, 1},
    {"ieron", {"er", "ir", NULL}, 1},
    {"yeron", {"er", "ir", NULL}, 1},
    {"mente", {"", NULL}, 0},
    {"ando", {"ar", NULL}, 1},
    {"ados", {"ar", NULL}, 1},
    {"adas", {"ar", NULL}, 1},
    {"idos", {"er", "ir", NULL}, 1},
    {"idas", {"er", "ir", NULL}, 1},
    {"aban", {"ar", NULL}, 1},
    {"abas", {"ar", NULL}, 1},
    {"iais", {"er", "ir", NULL}, 1},
    {"aran", {"ar", "", NULL}, 1},
    {"aras", {"ar", "", NULL}, 1},
    {"aron", {"ar", NULL}, 1},
    {"aste", {"ar", NULL}, 1},
    {"iste", {"er", "ir", NULL}, 1},
    {"amos", {"ar", "er", "ir", NULL}, 1},
    {"emos", {"ar", "er", "ir", NULL}, 1},
    {"imos", {"ar", "er", "ir", NULL}, 1},
    {"ones", {"on", NULL}, 0},
    {"itos", {"o", NULL}, 0},
    {"itas", {"a", NULL}, 0},
    {"ado", {"ar", NULL}, 1},
    {"ada", {"ar", NULL}, 1},
    {"ido", {"er", "ir", NULL}, 1},
    {"ida", {"er", "ir", NULL}, 1},
    {"aba", {"ar", NULL}, 1},
    {"ian", {"er", "ir", NULL}, 1},
    {"ias", {"er", "ir", NULL}, 1},
    {"ara", {"ar", "", NULL}, 1},
    {"ais", {"ar", "er", "ir", NULL}, 1},
    {"eis", {"ar", "er", "ir", NULL}, 1},
    {"ces", {"z", "", NULL}, 0},
    {"ora", {"or", NULL}, 0},
    {"ito", {"o", "a", "", NULL}, 0},
    {"ita", {"a", "o", "", NULL}, 0},
    {"ia", {"er", "ir", "", NULL}, 1},
    {"io", {"er", "ir", NULL}, 1},
    {"yo", {"er", "ir", NULL}, 1},
    {"an", {"ar", "er", "ir", "", NULL}, 1},
    {"en", {"ar", "er", "ir", "", NULL}, 1},
    {"es", {"", "e", "ar", "er", "ir", NULL}, 1},
    {"as", {"a", "o", "", "ar", "er", "ir", NULL}, 1},
    {"os", {"o", "", NULL}, 0},
    {"a", {"o", "", "ar", "er", "ir", NULL}, 1},
    {"e", {"ar", "er", "ir", "", "o", NULL}, 1},
    {"o", {"ar", "er", "ir", "", NULL}, 1},
    {"i", {"er", "ir", NULL}, 1},
    {"s", {"", NULL}, 0},
};

static const SufRule HU_RULES[] = {
    {"okkent", {"", "a", "e", NULL}, 0},
    {"ekkent", {"", "a", "e", NULL}, 0},
    {"akkent", {"", "a", "e", NULL}, 0},
    {"okban", {"", "a", "e", NULL}, 0},
    {"okben", {"", "a", "e", NULL}, 0},
    {"okbol", {"", "a", "e", NULL}, 0},
    {"okrol", {"", "a", "e", NULL}, 0},
    {"okhoz", {"", "a", "e", NULL}, 0},
    {"okhez", {"", "a", "e", NULL}, 0},
    {"oktol", {"", "a", "e", NULL}, 0},
    {"oknak", {"", "a", "e", NULL}, 0},
    {"oknek", {"", "a", "e", NULL}, 0},
    {"okval", {"", "a", "e", NULL}, 0},
    {"okvel", {"", "a", "e", NULL}, 0},
    {"okert", {"", "a", "e", NULL}, 0},
    {"ekban", {"", "a", "e", NULL}, 0},
    {"ekben", {"", "a", "e", NULL}, 0},
    {"ekbol", {"", "a", "e", NULL}, 0},
    {"ekrol", {"", "a", "e", NULL}, 0},
    {"ekhoz", {"", "a", "e", NULL}, 0},
    {"ekhez", {"", "a", "e", NULL}, 0},
    {"ektol", {"", "a", "e", NULL}, 0},
    {"eknak", {"", "a", "e", NULL}, 0},
    {"eknek", {"", "a", "e", NULL}, 0},
    {"ekval", {"", "a", "e", NULL}, 0},
    {"ekvel", {"", "a", "e", NULL}, 0},
    {"ekert", {"", "a", "e", NULL}, 0},
    {"akban", {"", "a", "e", NULL}, 0},
    {"akben", {"", "a", "e", NULL}, 0},
    {"akbol", {"", "a", "e", NULL}, 0},
    {"akrol", {"", "a", "e", NULL}, 0},
    {"akhoz", {"", "a", "e", NULL}, 0},
    {"akhez", {"", "a", "e", NULL}, 0},
    {"aktol", {"", "a", "e", NULL}, 0},
    {"aknak", {"", "a", "e", NULL}, 0},
    {"aknek", {"", "a", "e", NULL}, 0},
    {"akval", {"", "a", "e", NULL}, 0},
    {"akvel", {"", "a", "e", NULL}, 0},
    {"akert", {"", "a", "e", NULL}, 0},
    {"kkent", {"", "a", "e", NULL}, 0},
    {"jatok", {"", "a", "e", "ik", NULL}, 0},
    {"jetek", {"", "a", "e", "ik", NULL}, 0},
    {"tatok", {"", "ik", "a", "e", NULL}, 0},
    {"janak", {"", "ik", "a", "e", NULL}, 0},
    {"jenek", {"", "ik", "a", "e", NULL}, 0},
    {"abban", {"", NULL}, 0},
    {"ebben", {"", NULL}, 0},
    {"okba", {"", "a", "e", NULL}, 0},
    {"okbe", {"", "a", "e", NULL}, 0},
    {"okra", {"", "a", "e", NULL}, 0},
    {"okre", {"", "a", "e", NULL}, 0},
    {"okon", {"", "a", "e", NULL}, 0},
    {"oken", {"", "a", "e", NULL}, 0},
    {"okig", {"", "a", "e", NULL}, 0},
    {"okul", {"", "a", "e", NULL}, 0},
    {"okot", {"", "a", "e", NULL}, 0},
    {"oket", {"", "a", "e", NULL}, 0},
    {"okat", {"", "a", "e", NULL}, 0},
    {"ekba", {"", "a", "e", NULL}, 0},
    {"ekbe", {"", "a", "e", NULL}, 0},
    {"ekra", {"", "a", "e", NULL}, 0},
    {"ekre", {"", "a", "e", NULL}, 0},
    {"ekon", {"", "a", "e", NULL}, 0},
    {"eken", {"", "a", "e", NULL}, 0},
    {"ekig", {"", "a", "e", NULL}, 0},
    {"ekul", {"", "a", "e", NULL}, 0},
    {"ekot", {"", "a", "e", NULL}, 0},
    {"eket", {"", "a", "e", NULL}, 0},
    {"ekat", {"", "a", "e", NULL}, 0},
    {"akba", {"", "a", "e", NULL}, 0},
    {"akbe", {"", "a", "e", NULL}, 0},
    {"akra", {"", "a", "e", NULL}, 0},
    {"akre", {"", "a", "e", NULL}, 0},
    {"akon", {"", "a", "e", NULL}, 0},
    {"aken", {"", "a", "e", NULL}, 0},
    {"akig", {"", "a", "e", NULL}, 0},
    {"akul", {"", "a", "e", NULL}, 0},
    {"akot", {"", "a", "e", NULL}, 0},
    {"aket", {"", "a", "e", NULL}, 0},
    {"akat", {"", "a", "e", NULL}, 0},
    {"kban", {"", "a", "e", NULL}, 0},
    {"kben", {"", "a", "e", NULL}, 0},
    {"kbol", {"", "a", "e", NULL}, 0},
    {"krol", {"", "a", "e", NULL}, 0},
    {"khoz", {"", "a", "e", NULL}, 0},
    {"khez", {"", "a", "e", NULL}, 0},
    {"ktol", {"", "a", "e", NULL}, 0},
    {"knak", {"", "a", "e", NULL}, 0},
    {"knek", {"", "a", "e", NULL}, 0},
    {"kval", {"", "a", "e", NULL}, 0},
    {"kvel", {"", "a", "e", NULL}, 0},
    {"kert", {"", "a", "e", NULL}, 0},
    {"kent", {"", "a", "e", NULL}, 0},
    {"zzel", {"", "z", NULL}, 0},
    {"ssal", {"", "s", NULL}, 0},
    {"ssel", {"", "s", NULL}, 0},
    {"nnal", {"", "n", NULL}, 0},
    {"nnel", {"", "n", NULL}, 0},
    {"llal", {"", "l", NULL}, 0},
    {"llel", {"", "l", NULL}, 0},
    {"ggal", {"", "g", NULL}, 0},
    {"ggel", {"", "g", NULL}, 0},
    {"tunk", {"", "ik", "a", "e", NULL}, 0},
    {"anak", {"", "ik", "a", "e", NULL}, 0},
    {"enek", {"", "ik", "a", "e", NULL}, 0},
    {"okt", {"", "a", "e", NULL}, 0},
    {"ekt", {"", "a", "e", NULL}, 0},
    {"akt", {"", "a", "e", NULL}, 0},
    {"kba", {"", "a", "e", NULL}, 0},
    {"kbe", {"", "a", "e", NULL}, 0},
    {"kra", {"", "a", "e", NULL}, 0},
    {"kre", {"", "a", "e", NULL}, 0},
    {"kon", {"", "a", "e", NULL}, 0},
    {"ken", {"", "a", "e", NULL}, 0},
    {"kig", {"", "a", "e", NULL}, 0},
    {"kul", {"", "a", "e", NULL}, 0},
    {"kot", {"", "a", "e", NULL}, 0},
    {"ket", {"", "a", "e", NULL}, 0},
    {"kat", {"", "a", "e", NULL}, 0},
    {"ban", {"", "a", "e", NULL}, 0},
    {"ben", {"", "a", "e", NULL}, 0},
    {"bol", {"", "a", "e", NULL}, 0},
    {"rol", {"", "a", "e", NULL}, 0},
    {"hoz", {"", "a", "e", NULL}, 0},
    {"hez", {"", "a", "e", NULL}, 0},
    {"tol", {"", "a", "e", NULL}, 0},
    {"nak", {"", "a", "e", "ik", NULL}, 0},
    {"nek", {"", "a", "e", "ik", NULL}, 0},
    {"val", {"", "a", "e", NULL}, 0},
    {"vel", {"", "a", "e", NULL}, 0},
    {"ert", {"", "a", "e", NULL}, 0},
    {"zal", {"", "z", NULL}, 0},
    {"zel", {"", "z", NULL}, 0},
    {"sal", {"", "s", NULL}, 0},
    {"sel", {"", "s", NULL}, 0},
    {"nal", {"", "n", NULL}, 0},
    {"nel", {"", "n", NULL}, 0},
    {"lal", {"", "l", NULL}, 0},
    {"lel", {"", "l", NULL}, 0},
    {"gal", {"", "g", NULL}, 0},
    {"gel", {"", "g", NULL}, 0},
    {"obb", {"", "a", "e", NULL}, 0},
    {"ebb", {"", "a", "e", NULL}, 0},
    {"abb", {"", "a", "e", NULL}, 0},
    {"unk", {"", "a", "e", "ik", NULL}, 0},
    {"tok", {"", "a", "e", "ik", NULL}, 0},
    {"tek", {"", "a", "e", "ik", NULL}, 0},
    {"juk", {"", "a", "e", "ik", NULL}, 0},
    {"jak", {"", "a", "e", "ik", NULL}, 0},
    {"jek", {"", "a", "e", "ik", NULL}, 0},
    {"asz", {"", "ik", "a", "e", NULL}, 0},
    {"esz", {"", "ik", "a", "e", NULL}, 0},
    {"tam", {"", "ik", "a", "e", NULL}, 0},
    {"tem", {"", "ik", "a", "e", NULL}, 0},
    {"tal", {"", "ik", "a", "e", NULL}, 0},
    {"tel", {"", "ik", "a", "e", NULL}, 0},
    {"ott", {"", "ik", "a", "e", NULL}, 0},
    {"ett", {"", "ik", "a", "e", NULL}, 0},
    {"ani", {"", "ik", "a", "e", NULL}, 0},
    {"eni", {"", "ik", "a", "e", NULL}, 0},
    {"jon", {"", "ik", "a", "e", NULL}, 0},
    {"kt", {"", "a", "e", NULL}, 0},
    {"ba", {"", "a", "e", NULL}, 0},
    {"be", {"", "a", "e", NULL}, 0},
    {"ra", {"", "a", "e", NULL}, 0},
    {"re", {"", "a", "e", NULL}, 0},
    {"on", {"", "a", "e", NULL}, 0},
    {"en", {"", "a", "e", NULL}, 0},
    {"ig", {"", "a", "e", NULL}, 0},
    {"ul", {"", "a", "e", NULL}, 0},
    {"ot", {"", "a", "e", NULL}, 0},
    {"et", {"", "a", "e", NULL}, 0},
    {"at", {"", "a", "e", NULL}, 0},
    {"bb", {"", "a", "e", NULL}, 0},
    {"ok", {"", "a", "e", "ik", NULL}, 0},
    {"ek", {"", "a", "e", "ik", NULL}, 0},
    {"ak", {"", "a", "e", "ik", NULL}, 0},
    {"uk", {"", "a", "e", "ik", NULL}, 0},
    {"ja", {"", "a", "e", "ik", NULL}, 0},
    {"je", {"", "a", "e", "ik", NULL}, 0},
    {"am", {"", "a", "e", "ik", NULL}, 0},
    {"em", {"", "a", "e", "ik", NULL}, 0},
    {"om", {"", "a", "e", "ik", NULL}, 0},
    {"ad", {"", "a", "e", "ik", NULL}, 0},
    {"ed", {"", "a", "e", "ik", NULL}, 0},
    {"od", {"", "a", "e", "ik", NULL}, 0},
    {"ol", {"", "ik", "a", "e", NULL}, 0},
    {"el", {"", "ik", "a", "e", NULL}, 0},
    {"sz", {"", "ik", "a", "e", NULL}, 0},
    {"ni", {"", "ik", "a", "e", NULL}, 0},
    {"na", {"", "ik", "a", "e", NULL}, 0},
    {"ne", {"", "ik", "a", "e", NULL}, 0},
    {"va", {"", "ik", "a", "e", NULL}, 0},
    {"ve", {"", "ik", "a", "e", NULL}, 0},
    {"an", {"", "a", "e", NULL}, 0},
    {"t", {"", "a", "e", "ik", NULL}, 0},
    {"k", {"", "a", "e", "ik", NULL}, 0},
    {"o", {"", "ik", "a", "e", NULL}, 0},
    {"m", {"", "ik", "a", "e", NULL}, 0},
    {"d", {"", "ik", "a", "e", NULL}, 0},
};

/* ---------- Swedish ---------- */

static const char *const SV_IRREGULAR[][2] = {
    {"ar", "vara"}, {"varit", "vara"}, {"har", "ha"}, {"hade", "ha"}, {"haft", "ha"},
    {"gor", "göra"}, {"gjorde", "göra"}, {"gjort", "göra"}, {"gar", "gå"}, {"gick", "gå"},
    {"gatt", "gå"}, {"kom", "komma"}, {"kommit", "komma"}, {"ser", "se"}, {"sag", "se"},
    {"sett", "se"}, {"tar", "ta"}, {"tog", "ta"}, {"tagit", "ta"}, {"ger", "ge"}, {"gav", "ge"},
    {"givit", "ge"}, {"fick", "få"}, {"fatt", "få"}, {"sade", "säga"}, {"sa", "säga"},
    {"sagt", "säga"}, {"star", "stå"}, {"stod", "stå"}, {"statt", "stå"}, {"satt", "sitta"},
    {"suttit", "sitta"}, {"vet", "veta"}, {"visste", "veta"}, {"vetat", "veta"},
    {"kan", "kunna"}, {"kunde", "kunna"}, {"kunnat", "kunna"}, {"vill", "vilja"},
    {"ville", "vilja"}, {"velat", "vilja"}, {"blir", "bli"}, {"blev", "bli"}, {"blivit", "bli"},
    {"skrev", "skriva"}, {"skrivit", "skriva"}, {"at", "äta"}, {"atit", "äta"},
    {"holl", "hålla"}, {"fotter", "fot"}, {"bocker", "bok"}, {"broder", "bror"},
    {"dottrar", "dotter"}, {"modrar", "mor"}, {"kor", "ko"}, {"ogon", "öga"}, {"oron", "öra"},
    {"moss", "mus"}, {"gass", "gås"}, {"mitt", "min"}, {"mina", "min"}, {"ditt", "din"},
    {"dina", "din"}, {"vart", "vår"}, {"battre", "bra"}, {"bast", "bra"}, {"mindre", "lite"},
    {"minst", "lite"}, {"mer", "mycket"}, {"mest", "mycket"}, {"fler", "många"},
    {"flest", "många"}, {"gamla", "gammal"}, {"aldre", "gammal"}, {"aldst", "gammal"},
    {"storre", "stor"}, {"storst", "stor"}, {"sjuk", "sjuk"}, {"man", "man"},
    {"barnen", "barn"}, {"barnet", "barn"}, {"ogat", "öga"}, {"orat", "öra"}, {"trodde", "tro"},
    {"tror", "tro"}, {"lagger", "lägga"}, {"lade", "lägga"}, {"lagt", "lägga"},
    {"sant", "sann"}, {"gott", "god"}, {"godare", "god"}, {NULL, NULL}
};

static const SufRule SV_RULES[] = {
    {"erna", {"", "e", NULL}, 0},
    {"orna", {"a", NULL}, 0},
    {"arna", {"", "a", NULL}, 0},
    {"ande", {"a", "", NULL}, 0},
    {"ende", {"a", "", NULL}, 0},
    {"ades", {"a", NULL}, 0},
    {"ade", {"a", "e", NULL}, 0},
    {"dde", {"", NULL}, 0},
    {"aste", {"", NULL}, 0},
    {"are", {"", NULL}, 0},
    {"ast", {"", NULL}, 0},
    {"an", {"a", NULL}, 0},
    {"ar", {"", "a", NULL}, 0},
    {"er", {"", "a", "e", NULL}, 0},
    {"or", {"a", "", NULL}, 0},
    {"en", {"", "e", NULL}, 0},
    {"et", {"", NULL}, 0},
    {"te", {"a", "", NULL}, 0},
    {"de", {"", "a", NULL}, 0},
    {"it", {"a", "", NULL}, 0},
    {"as", {"a", "", NULL}, 0},
    {"n", {"", NULL}, 0},
    {"t", {"", NULL}, 0},
    {"d", {"", NULL}, 0},
    {"s", {"", NULL}, 0},
    {"a", {"", NULL}, 0},
    {"e", {"a", "", NULL}, 0},
};

/* ---------- Dutch ---------- */

static const char *const NL_IRREGULAR[][2] = {
    {"ben", "zijn"}, {"bent", "zijn"}, {"is", "zijn"}, {"was", "zijn"}, {"waren", "zijn"},
    {"geweest", "zijn"}, {"heb", "hebben"}, {"hebt", "hebben"}, {"heeft", "hebben"},
    {"had", "hebben"}, {"hadden", "hebben"}, {"gehad", "hebben"}, {"ga", "gaan"},
    {"gaat", "gaan"}, {"ging", "gaan"}, {"gingen", "gaan"}, {"gegaan", "gaan"},
    {"kom", "komen"}, {"komt", "komen"}, {"kwam", "komen"}, {"kwamen", "komen"},
    {"gekomen", "komen"}, {"kan", "kunnen"}, {"kunt", "kunnen"}, {"kon", "kunnen"},
    {"konden", "kunnen"}, {"zal", "zullen"}, {"zult", "zullen"}, {"zou", "zullen"},
    {"zouden", "zullen"}, {"wil", "willen"}, {"wilt", "willen"}, {"wilde", "willen"},
    {"wou", "willen"}, {"moet", "moeten"}, {"moest", "moeten"}, {"moesten", "moeten"},
    {"mag", "mogen"}, {"mocht", "mogen"}, {"doe", "doen"}, {"doet", "doen"}, {"deed", "doen"},
    {"deden", "doen"}, {"gedaan", "doen"}, {"zie", "zien"}, {"ziet", "zien"}, {"zag", "zien"},
    {"zagen", "zien"}, {"gezien", "zien"}, {"geef", "geven"}, {"geeft", "geven"},
    {"gaf", "geven"}, {"gaven", "geven"}, {"gegeven", "geven"}, {"neem", "nemen"},
    {"neemt", "nemen"}, {"nam", "nemen"}, {"namen", "nemen"}, {"genomen", "nemen"},
    {"weet", "weten"}, {"wist", "weten"}, {"wisten", "weten"}, {"geweten", "weten"},
    {"zegt", "zeggen"}, {"zei", "zeggen"}, {"zeiden", "zeggen"}, {"gezegd", "zeggen"},
    {"laat", "laten"}, {"liet", "laten"}, {"lieten", "laten"}, {"gelaten", "laten"},
    {"sta", "staan"}, {"staat", "staan"}, {"stond", "staan"}, {"stonden", "staan"},
    {"gestaan", "staan"}, {"zit", "zitten"}, {"zat", "zitten"}, {"zaten", "zitten"},
    {"gezeten", "zitten"}, {"liep", "lopen"}, {"liepen", "lopen"}, {"gelopen", "lopen"},
    {"vond", "vinden"}, {"vonden", "vinden"}, {"gevonden", "vinden"}, {"dacht", "denken"},
    {"dachten", "denken"}, {"gedacht", "denken"}, {"bracht", "brengen"},
    {"brachten", "brengen"}, {"gebracht", "brengen"}, {"kocht", "kopen"}, {"kochten", "kopen"},
    {"gekocht", "kopen"}, {"blijf", "blijven"}, {"blijft", "blijven"}, {"bleef", "blijven"},
    {"bleven", "blijven"}, {"gebleven", "blijven"}, {"word", "worden"}, {"wordt", "worden"},
    {"werd", "worden"}, {"werden", "worden"}, {"geworden", "worden"}, {"houd", "houden"},
    {"houdt", "houden"}, {"hield", "houden"}, {"hielden", "houden"}, {"gehouden", "houden"},
    {"schreef", "schrijven"}, {"schreven", "schrijven"}, {"geschreven", "schrijven"},
    {"las", "lezen"}, {"lazen", "lezen"}, {"gelezen", "lezen"}, {"sprak", "spreken"},
    {"spraken", "spreken"}, {"gesproken", "spreken"}, {"eet", "eten"}, {"at", "eten"},
    {"aten", "eten"}, {"gegeten", "eten"}, {"sliep", "slapen"}, {"sliepen", "slapen"},
    {"geslapen", "slapen"}, {"reed", "rijden"}, {"reden", "rijden"}, {"gereden", "rijden"},
    {"je", "jij"}, {"jou", "jij"}, {"u", "jij"}, {"ze", "zij"}, {"hen", "zij"},
    {"steden", "stad"}, {"schepen", "schip"}, {"beter", "goed"}, {"best", "goed"},
    {"beste", "goed"}, {"meer", "veel"}, {"meest", "veel"}, {"meeste", "veel"},
    {"minder", "weinig"}, {"minst", "weinig"}, {"oogen", "oog"}, {"ogen", "oog"},
    {"kinderen", "kind"}, {"jouw", "jij"}, {"mijne", "mijn"}, {"uw", "jouw"}, {"onze", "ons"},
    {"hun", "zij"}, {"hem", "hij"}, {"haar", "zij"}, {NULL, NULL}
};

static const SufRule NL_RULES[] = {
    {"heden", {"heid", NULL}, 0},
    {"etjes", {"", NULL}, 0},
    {"eren", {"", NULL}, 0},
    {"tjes", {"", NULL}, 0},
    {"jes", {"", NULL}, 0},
    {"tje", {"", NULL}, 0},
    {"pje", {"", NULL}, 0},
    {"etje", {"", NULL}, 0},
    {"je", {"", NULL}, 0},
    {"ende", {"en", NULL}, 1},
    {"end", {"en", NULL}, 1},
    {"sten", {"", NULL}, 1},
    {"ste", {"", NULL}, 1},
    {"ere", {"", NULL}, 1},
    {"e", {"", NULL}, 2},
    {"ten", {"en", "", NULL}, 1},
    {"den", {"en", "", NULL}, 1},
    {"te", {"en", "", NULL}, 1},
    {"de", {"en", "", NULL}, 1},
    {"en", {"", "e", NULL}, 2},
    {"er", {"", NULL}, 1},
    {"st", {"", NULL}, 1},
    {"s", {"", NULL}, 0},
    {"t", {"en", "", NULL}, 1},
    {"d", {"en", "", NULL}, 1},
    {"n", {"", NULL}, 0},
    {"", {"en", NULL}, 1},
};

/* ---------- Turkish ---------- */

static const char *const TR_IRREGULAR[][2] = {
    {"beni", "ben"}, {"bana", "ben"}, {"benim", "ben"}, {"bende", "ben"}, {"benden", "ben"},
    {"bence", "ben"}, {"seni", "sen"}, {"sana", "sen"}, {"senin", "sen"}, {"sende", "sen"},
    {"senden", "sen"}, {"onu", "o"}, {"ona", "o"}, {"onun", "o"}, {"onda", "o"}, {"ondan", "o"},
    {"onunla", "o"}, {"onlari", "onlar"}, {"onlara", "onlar"}, {"onlarin", "onlar"},
    {"onlardan", "onlar"}, {"onlarda", "onlar"}, {"bizi", "biz"}, {"bize", "biz"},
    {"bizim", "biz"}, {"bizde", "biz"}, {"bizden", "biz"}, {"bunu", "bu"}, {"buna", "bu"},
    {"bunun", "bu"}, {"bunda", "bu"}, {"bundan", "bu"}, {"bununla", "bu"}, {"sunu", "şunlar"},
    {"neyi", "ne"}, {"nede", "ne"}, {"neye", "ne"}, {"neyin", "ne"}, {"kimi", "kim"},
    {"kime", "kim"}, {"kimde", "kim"}, {"kimden", "kim"}, {"diyor", "demek"}, {"dedi", "demek"},
    {"demis", "demek"}, {"diyecek", "demek"}, {"yiyor", "yemek"}, {"yedi", "yemek"},
    {"yemis", "yemek"}, {"gidiyor", "gitmek"}, {"gitti", "gitmek"}, {"gidecek", "gitmek"},
    {"gelecegim", "gelmek"}, {"geleceksin", "gelmek"}, {"gelecegiz", "gelmek"}, {"gelecekler", "gelmek"},
    {"geldi", "gelmek"}, {"geliyor", "gelmek"}, {"gelecek", "gelmek"}, {"gelmis", "gelmek"},
    {"verdi", "vermek"}, {"veriyor", "vermek"}, {"verecek", "vermek"}, {"aldi", "almak"},
    {"aliyor", "almak"}, {"alacak", "almak"}, {"gordu", "görmek"}, {"goruyor", "görmek"},
    {"gorecek", "görmek"}, {"olacak", "olmak"}, {"oldu", "olmak"}, {"oluyor", "olmak"},
    {"olmus", "olmak"}, {"idi", "olmak"}, {"imis", "olmak"}, {"degildi", "değil"},
    {"basina", "baş"}, {"basinda", "baş"}, {"basindan", "baş"}, {"basini", "baş"},
    {"daha", "daha"}, {"cok", "çok"}, {"iyi", "iyi"}, {NULL, NULL}
};

/* Turkish suffixes in folded spelling (ı i -> i, ö o, ü u, ş s, ğ g, ç c),
 * longest first. flag 1: the stem is a nominal, 2: a verb stem, 3: either. */
static const struct { const char *s; int f; } TR_SUF[] = {
    {"yebil",2}, {"yabil",2}, {"yecek",2}, {"yacak",2}, {"yeceg",2}, {"yacag",2}, {"yiniz",2},
    {"yunuz",2}, {"lerden",1}, {"lardan",1}, {"iyorum",2}, {"uyorum",2}, {"lerin",1}, {"larin",1},
    {"lerde",1}, {"larda",1}, {"siniz",2}, {"sunuz",2}, {"lere",1}, {"lara",1}, {"leri",1},
    {"lari",1}, {"imiz",3}, {"iniz",3}, {"umuz",3}, {"unuz",3}, {"iyor",2}, {"uyor",2},
    {"ecek",2}, {"acak",2}, {"eceg",2}, {"acag",2}, {"ebil",2}, {"abil",2}, {"meli",2},
    {"mali",2}, {"erek",2}, {"arak",2}, {"ince",2}, {"unca",2}, {"ndan",1}, {"nden",1},
    {"ler",3}, {"lar",3}, {"miz",3}, {"niz",3}, {"muz",3}, {"nuz",3}, {"sin",2}, {"sun",2},
    {"yor",2}, {"yin",2}, {"yun",2}, {"yip",2}, {"yup",2}, {"mis",2}, {"mus",2}, {"mez",2}, {"maz",2}, {"dik",2}, {"duk",2}, {"tik",2},
    {"tuk",2}, {"ken",2}, {"nda",1}, {"nde",1}, {"nin",1}, {"nun",1}, {"den",1}, {"dan",1},
    {"ten",1}, {"tan",1}, {"yle",1}, {"yla",1}, {"lik",1}, {"luk",1}, {"siz",1}, {"suz",1},
    {"dir",3}, {"tir",3}, {"dur",3}, {"tur",3}, {"iz",3}, {"uz",3}, {"mi",2}, {"mu",2},
    {"me",2}, {"ma",2}, {"di",2}, {"du",2}, {"ti",2}, {"tu",2}, {"ir",2}, {"ur",2}, {"er",2},
    {"ar",2}, {"ip",2}, {"up",2}, {"se",2}, {"sa",2}, {"na",1}, {"ne",1}, {"ni",1}, {"nu",1},
    {"de",1}, {"da",1}, {"te",1}, {"ta",1}, {"le",1}, {"la",1}, {"ki",1}, {"ci",1}, {"cu",1},
    {"ce",1}, {"ca",1}, {"li",1}, {"lu",1}, {"im",3}, {"um",3}, {"in",3}, {"un",3}, {"si",1},
    {"su",1}, {"ye",1}, {"ya",1}, {"yi",1}, {"yu",1}, {"m",3}, {"n",3}, {"k",3}, {"i",1},
    {"u",1}, {"e",1}, {"a",1},
};

/* Turkish is agglutinative: the stemmer peels suffixes off the (folded) word,
 * up to four layers, and looks every stem up as a noun (the dictionary form),
 * with the usual consonant softening (kitab -> kitap, reng -> renk, gid ->
 * git) and vowel drop (burn -> burun), or as a verb (stem + mak / mek,
 * with the vowel changes of -iyor: di -> demek, bekl -> beklemek). */
static int tr_is_vowel(char c)
{
    return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u';
}

/* The verb with this stem: stem + mak / mek, a dictionary or a linked word.
 * front: try -mek first (olmez is olmek, die; olmaz is olmak, be). */
static const BasicWord *tr_verb(const char *f, size_t sl, int front)
{
    static const char *const INF[] = { "mak", "mek" };
    const BasicWord *bw;
    char c[64];
    size_t k;

    if (sl < 2 || sl + 3 >= sizeof c)
        return NULL;
    for (k = 0; k < 2; k++) {
        bw = lang_try(L_TR, f, sl, INF[front ? 1 - k : k]);
        if (bw)
            return bw;
    }
    memcpy(c, f, sl);
    for (k = 0; k < 2; k++) {
        memcpy(c + sl, INF[front ? 1 - k : k], 4);
        bw = alias_find(L_TR, c, sl + 3);
        if (bw)
            return bw;
    }
    return NULL;
}

static const BasicWord *tr_check(const char *f, size_t sl, int flag)
{
    char b[64];
    const BasicWord *bw;
    char last;
    size_t k;

    if (sl < 2 || sl + 6 >= sizeof b)
        return NULL;
    memcpy(b, f, sl);
    if (flag & 1) {
        bw = lang_lookup(L_TR, lang_fold_table[L_TR], b, sl, 1);
        if (bw)
            return bw;
    }
    last = b[sl - 1];
    if (last == 'b' || last == 'd' || last == 'g') {      /* softened stem end */
        b[sl - 1] = last == 'b' ? 'p' : last == 'd' ? 't' : 'k';
        if (flag & 1) {
            bw = lang_lookup(L_TR, lang_fold_table[L_TR], b, sl, 1);
            if (bw)
                return bw;
        }
        if (flag & 2) {
            bw = tr_verb(b, sl, 0);
            if (bw)
                return bw;
        }
        b[sl - 1] = last;
    }
    if ((flag & 1) && sl >= 3 && !tr_is_vowel(b[sl - 1]) && !tr_is_vowel(b[sl - 2])) {
        static const char VOW[] = "iuaeo";      /* burn -> burun */
        char c[64];

        for (k = 0; k < sizeof VOW - 1; k++) {
            memcpy(c, b, sl - 1);
            c[sl - 1] = VOW[k];
            c[sl] = b[sl - 1];
            bw = lang_lookup(L_TR, lang_fold_table[L_TR], c, sl + 1, 1);
            if (bw)
                return bw;
        }
    }
    if (flag & 2) {
        bw = tr_verb(b, sl, 0);
        if (!bw)
            bw = lang_try(L_TR, b, sl, "emek");           /* bekl + emek */
        if (!bw)
            bw = lang_try(L_TR, b, sl, "amak");
        if (bw)
            return bw;
        if (b[sl - 1] == 'i') {                            /* di- -> demek */
            b[sl - 1] = 'e';
            bw = lang_try(L_TR, b, sl, "mek");
            b[sl - 1] = 'i';
            if (bw)
                return bw;
        }
    }
    return NULL;
}

static const BasicWord *tr_strip(const char *f, size_t len, int depth)
{
    size_t i;

    /* one ending first, two only when that finds nothing: dusman-i is the
     * enemy, not dus-ma-ni (fall) */
    for (i = 0; depth == 0 && i < sizeof TR_SUF / sizeof *TR_SUF; i++) {
        size_t sl = strlen(TR_SUF[i].s);
        const BasicWord *bw;

        if (len < sl + 2 || (sl == 1 && len < 4) ||
            memcmp(f + len - sl, TR_SUF[i].s, sl) != 0)
            continue;
        bw = tr_check(f, len - sl, TR_SUF[i].f);
        if (bw)
            return bw;
    }
    for (i = 0; i < sizeof TR_SUF / sizeof *TR_SUF; i++) {
        size_t sl = strlen(TR_SUF[i].s), stem;
        const BasicWord *bw;

        if (TR_SUF[i].s[sl - 1] != f[len - 1] || len < sl + 2 ||
            (sl == 1 && len < 4) || memcmp(f + len - sl, TR_SUF[i].s, sl) != 0)
            continue;
        stem = len - sl;
        bw = tr_check(f, stem, TR_SUF[i].f);
        if (bw)
            return bw;
        if (depth < 3) {
            bw = tr_strip(f, stem, depth + 1);
            if (bw)
                return bw;
        }
    }
    return NULL;
}

/* The verb a (folded) stem in front of a negation belongs to: the stem itself,
 * without the "cannot" vowel (yap-a-, ode-ye-), with a softened d (gid- = git-)
 * and without the passive / causative endings the dictionary leaves out. */
static const BasicWord *tr_neg_stem(const char *f, size_t sl, int depth,
                                    int front)
{
    static const char *const VOICE[] = {
        "dir", "tir", "dur", "tur", "il", "ul", "in", "un", "is", "us", "ir", "ur",
        "er", "ar", "it", "ut", "n", "l", "t", NULL
    };
    char b[64];
    const BasicWord *bw;
    size_t i;

    if (sl < 2 || sl + 6 >= sizeof b)
        return NULL;
    bw = tr_verb(f, sl, front);
    if (bw && (bw->part_of_speach & BASIC_WORD_VERB))
        return bw;
    if (f[sl - 1] == 'd') {
        memcpy(b, f, sl);
        b[sl - 1] = 't';
        bw = tr_verb(b, sl, front);
        if (bw && (bw->part_of_speach & BASIC_WORD_VERB))
            return bw;
    }
    if (depth == 0 && sl >= 3 && (f[sl - 1] == 'e' || f[sl - 1] == 'a')) {
        bw = tr_neg_stem(f, sl - 1, 1, front);
        if (!bw && sl >= 4 && f[sl - 2] == 'y')
            bw = tr_neg_stem(f, sl - 2, 1, front);
        if (bw)
            return bw;
    }
    if (depth < 3)
        for (i = 0; VOICE[i]; i++) {
            size_t vl = strlen(VOICE[i]);

            if (sl < vl + 2 || memcmp(f + sl - vl, VOICE[i], vl) != 0)
                continue;
            bw = tr_neg_stem(f, sl - vl, depth + 2, front);
            if (bw)
                return bw;
        }
    return NULL;
}

/* Turkish says "not" inside the verb: iste-mi-yorum, gel-me-di, yap-a-ma-m,
 * git-me-yecek. Finds the verb of such a (folded) word and returns
 *   1 = negated,  2 = "-mem / -mam": negated (gitmem = I do not go) unless
 *   "need" follows (gitmem lazim = I have to go),  3 = bare "-me / -ma": the
 *   verbal noun (odeme = payment), or an order (gitme!),  0 = none of them. */
static int tr_negated(const char *f, size_t len, const BasicWord **verb)
{
    static const struct { const char *s; const char *next; } M[] = {
        /* what follows the stem, and the letters that may come after it
         * (NULL = any, "" = nothing) */
        {"miyor", NULL}, {"muyor", NULL},
        {"meyecek", NULL}, {"mayacak", NULL}, {"meyeceg", NULL}, {"mayacag", NULL},
        {"meyen", NULL}, {"mayan", NULL}, {"meyey", NULL}, {"mayay", NULL},
        {"meyel", NULL}, {"mayal", NULL}, {"meyeb", NULL}, {"mayab", NULL},
        {"meyip", NULL}, {"mayip", NULL}, {"meyin", NULL}, {"mayin", NULL},
        {"meyiz", NULL}, {"mayiz", NULL}, {"memis", NULL}, {"mamis", NULL},
        {"memel", NULL}, {"mamal", NULL}, {"mesin", "l"}, {"masin", "l"},
        {"micek", NULL}, {"micak", NULL}, {"micem", NULL}, {"micam", NULL},
        {"mucak", NULL}, {"mucam", NULL},
        {"medi", "mnkglys"}, {"madi", "mnkglys"},
        {"mese", "mnkly"}, {"masa", "mnkly"}, {"meme", "kmnlsy"}, {"mama", "kmnlsy"},
        {"mez", "sldmk"}, {"maz", "sldmk"}
    };
    size_t i, k;
    const BasicWord *bw;

    for (i = 2; i + 2 <= len; i++) {
        const char *r = f + i;
        size_t rl = len - i;
        int kind = 0;
        size_t v;

        if (r[0] != 'm')
            continue;
        if ((rl == 3 && (memcmp(r, "mem", 3) == 0 || memcmp(r, "mam", 3) == 0)) ||
            (rl == 4 && (memcmp(r, "meme", 4) == 0 || memcmp(r, "mama", 4) == 0)))
            kind = 2;
        else if (rl == 2 && (r[1] == 'e' || r[1] == 'a'))
            kind = 3;
        for (k = 0; k < sizeof M / sizeof *M && !kind; k++) {
            size_t ml = strlen(M[k].s);

            if (rl >= ml && memcmp(r, M[k].s, ml) == 0 &&
                (rl == ml || !M[k].next || strchr(M[k].next, r[ml])))
                kind = 1;
        }
        if (!kind)
            continue;
        for (v = i; v > 0 && !tr_is_vowel(f[v - 1]); v--)
            ;
        if (v == 0 || (f[v - 1] == 'a' && r[1] == 'e') ||      /* vowel harmony */
            (f[v - 1] == 'e' && r[1] == 'a'))
            continue;
        bw = tr_neg_stem(f, i, 0, r[1] == 'e');
        if (bw) {
            if (verb)
                *verb = bw;
            return kind;
        }
    }
    return 0;
}

static const BasicWord *tr_stem_lookup(const char *f, size_t len)
{
    static const char *const TENSE[] = {     /* passives: kes-il-ecek, coz-ul-du */
        "di", "du", "ti", "tu", "mis", "mus", "ecek", "acak", "eceg", "acag",
        "iyor", "uyor", "sin", "sun", NULL
    };
    const BasicWord *bw;
    size_t i, k;

    if (len < 3)
        return NULL;
    bw = tr_strip(f, len, 0);
    for (i = 0; !bw && TENSE[i]; i++) {
        size_t sl = strlen(TENSE[i]);

        for (k = 0; k < 4 && !bw && len >= sl + k + 4; k++)   /* up to 3 letters */
            if (memcmp(f + len - k - sl, TENSE[i], sl) == 0)  /* of the person  */
                bw = tr_neg_stem(f, len - k - sl, 1, 0);
    }
    return bw;
}

/* Dutch stem alternations: man(n)en -> man, praat -> praten, straten ->
 * straat, huizen -> huis, graven -> graaf. */
static const BasicWord *nl_try_alt(const char *stem, size_t sl, const char *add)
{
    char a[64];
    const BasicWord *bw;
    size_t k;
    int v1 = 0;

    if (sl < 2 || sl + 4 >= sizeof a)
        return NULL;
    if (stem[sl - 1] == stem[sl - 2] && !strchr("aeiou", stem[sl - 1])) {
        bw = lang_try(L_NL, stem, sl - 1, add);              /* mannen -> man */
        if (bw)
            return bw;
    }
    if (sl >= 4 && stem[sl - 2] == stem[sl - 3] && strchr("aeou", stem[sl - 2]) &&
        !strchr("aeiou", stem[sl - 1])) {                    /* praat -> prat */
        memcpy(a, stem, sl - 3);
        a[sl - 3] = stem[sl - 2];
        a[sl - 2] = stem[sl - 1];
        bw = lang_try(L_NL, a, sl - 1, add);
        if (bw)
            return bw;
    }
    for (k = 0; k < 4; k++) {         /* 0: z->s  1: v->f  2/3: vowel doubled */
        size_t n = sl;

        if (k == 0 && stem[sl - 1] != 'z')
            continue;
        if (k == 1 && stem[sl - 1] != 'v')
            continue;
        if (k >= 2) {
            if (!(strchr("aeou", stem[sl - 2]) && !strchr("aeiou", stem[sl - 1]) &&
                  (sl == 2 || !strchr("aeiou", stem[sl - 3]))))
                continue;
            if (k == 3 && stem[sl - 1] != 'z' && stem[sl - 1] != 'v')
                continue;
            memcpy(a, stem, sl - 1);                          /* strat -> straat */
            a[sl - 1] = stem[sl - 2];
            a[sl] = stem[sl - 1];
            n = sl + 1;
        } else {
            memcpy(a, stem, sl);
        }
        if ((k == 0 || k == 3) && a[n - 1] == 'z')
            a[n - 1] = 's';
        else if ((k == 1 || k == 3) && a[n - 1] == 'v')
            a[n - 1] = 'f';
        bw = lang_try(L_NL, a, n, add);
        if (bw)
            return bw;
        v1 = 1;
    }
    (void)v1;
    return NULL;
}

/* ---------- Portuguese ---------- */
static const char *const PT_IRREGULAR[][2] = {
    {"sou", "ser"}, {"es", "ser"}, {"somos", "ser"}, {"sao", "ser"}, {"foi", "ser"},
    {"fui", "ser"}, {"foram", "ser"}, {"fomos", "ser"}, {"seja", "ser"}, {"sendo", "ser"},
    {"sido", "ser"}, {"eram", "ser"}, {"estou", "estar"}, {"esta", "estar"},
    {"estamos", "estar"}, {"estao", "estar"}, {"estive", "estar"}, {"esteve", "estar"},
    {"estava", "estar"}, {"tenho", "ter"}, {"tem", "ter"}, {"temos", "ter"}, {"tinha", "ter"},
    {"teve", "ter"}, {"tive", "ter"}, {"tiveram", "ter"}, {"vou", "ir"}, {"vai", "ir"},
    {"vamos", "ir"}, {"vao", "ir"}, {"faco", "fazer"}, {"faz", "fazer"}, {"fazem", "fazer"},
    {"fez", "fazer"}, {"fiz", "fazer"}, {"fazia", "fazer"}, {"digo", "dizer"}, {"diz", "dizer"},
    {"disse", "dizer"}, {"dito", "dizer"}, {"vejo", "ver"}, {"ve", "ver"}, {"viu", "ver"},
    {"visto", "ver"}, {"via", "ver"}, {"venho", "vir"}, {"vem", "vir"}, {"veio", "vir"},
    {"vim", "vir"}, {"vindo", "vir"}, {"posso", "poder"}, {"pode", "poder"}, {"podem", "poder"},
    {"pude", "poder"}, {"quero", "querer"}, {"quer", "querer"}, {"quis", "querer"},
    {"sei", "saber"}, {"sabe", "saber"}, {"soube", "saber"}, {"dou", "dar"}, {"da", "dar"},
    {"deu", "dar"}, {"deram", "dar"}, {"dado", "dar"}, {"trago", "trazer"}, {"traz", "trazer"},
    {"trouxe", "trazer"}, {"leio", "ler"}, {"le", "ler"}, {"ouco", "ouvir"},
    {"durmo", "dormir"}, {"saio", "sair"}, {"voce", "tu"}, {"voces", "tu"}, {"elas", "eles"},
    {"minha", "meu"}, {"meus", "meu"}, {"minhas", "meu"}, {"tua", "teu"}, {"teus", "teu"},
    {"tuas", "teu"}, {"nossa", "nosso"}, {"nossos", "nosso"}, {"nossas", "nosso"},
    {"dela", "dele"}, {"delas", "deles"}, {"aquele", "aquele"}, {"este", "este"},
    {"estas", "este"}, {"estes", "este"}, {"melhor", "bom"}, {"pior", "mau"},
    {"maior", "grande"}, {"menor", "pequeno"}, {"boa", "bom"}, {"bons", "bom"}, {"boas", "bom"},
    {"homens", "homem"}, {"maos", "mao"}, {"paes", "pai"}, {"cidadaos", "cidadao"}, {NULL, NULL}
};
static const SufRule PT_RULES[] = {
    {"amente", {"o", "a", NULL}, 0},
    {"mente", {"", "e", NULL}, 0},
    {"issimos", {"o", NULL}, 0},
    {"issimas", {"a", NULL}, 0},
    {"issimo", {"o", "", NULL}, 0},
    {"issima", {"a", "", NULL}, 0},
    {"zinho", {"", "o", NULL}, 0},
    {"zinha", {"", "a", NULL}, 0},
    {"inhos", {"o", NULL}, 0},
    {"inhas", {"a", NULL}, 0},
    {"inho", {"o", "", NULL}, 0},
    {"inha", {"a", "", NULL}, 0},
    {"oes", {"ao", NULL}, 0},
    {"aes", {"ao", NULL}, 0},
    {"aos", {"ao", NULL}, 0},
    {"ais", {"al", NULL}, 0},
    {"eis", {"el", "il", NULL}, 0},
    {"ois", {"ol", NULL}, 0},
    {"uis", {"ul", NULL}, 0},
    {"ns", {"m", NULL}, 0},
    {"ando", {"ar", NULL}, 1},
    {"endo", {"er", "ir", NULL}, 1},
    {"indo", {"ir", NULL}, 1},
    {"ados", {"ar", NULL}, 1},
    {"adas", {"ar", NULL}, 1},
    {"ado", {"ar", NULL}, 1},
    {"ada", {"ar", NULL}, 1},
    {"idos", {"er", "ir", NULL}, 1},
    {"idas", {"er", "ir", NULL}, 1},
    {"ido", {"er", "ir", NULL}, 1},
    {"ida", {"er", "ir", NULL}, 1},
    {"aram", {"ar", NULL}, 1},
    {"eram", {"er", NULL}, 1},
    {"iram", {"ir", NULL}, 1},
    {"avam", {"ar", NULL}, 1},
    {"iam", {"er", "ir", NULL}, 1},
    {"amos", {"ar", NULL}, 1},
    {"emos", {"er", NULL}, 1},
    {"imos", {"ir", NULL}, 1},
    {"aste", {"ar", NULL}, 1},
    {"este", {"er", NULL}, 1},
    {"iste", {"ir", NULL}, 1},
    {"avas", {"ar", NULL}, 1},
    {"ava", {"ar", NULL}, 1},
    {"ias", {"er", "ir", "", NULL}, 1},
    {"ia", {"er", "ir", "", NULL}, 1},
    {"ou", {"ar", NULL}, 1},
    {"eu", {"er", NULL}, 1},
    {"iu", {"ir", NULL}, 1},
    {"ei", {"", "ar", "er", "ir", NULL}, 1},
    {"ao", {"", NULL}, 0},
    {"es", {"", "er", "ir", "e", NULL}, 1},
    {"em", {"er", "ir", NULL}, 1},
    {"as", {"a", "ar", "o", NULL}, 1},
    {"am", {"ar", "er", "ir", NULL}, 1},
    {"os", {"o", NULL}, 0},
    {"o", {"ar", "er", "ir", NULL}, 1},
    {"a", {"o", "ar", "", NULL}, 1},
    {"e", {"", "er", "ir", NULL}, 1},
    {"s", {"", NULL}, 0},
};
/* ---------- Arabic ---------- */
static const char *const AR_IRREGULAR[][2] = {
    {"رجال", "رجل"}, {"نساء", "امرأة"}, {"اطفال", "طفل"}, {"اولاد", "ولد"}, {"بيوت", "بيت"},
    {"ايام", "يوم"}, {"مدن", "مدينة"}, {"اسماء", "اسم"}, {"اشياء", "شيء"}, {"عيون", "عين"},
    {"ايدي", "يد"}, {"كبار", "كبير"}, {"صغار", "صغير"}, {"اصدقاء", "صديق"}, {"ملوك", "ملك"},
    {"بلدان", "بلد"}, {"دول", "دولة"}, {"اعوام", "سنة"}, {"سنوات", "سنة"}, {"مدارس", "مدرسة"},
    {"جبال", "جبل"}, {"انهار", "نهر"}, {"بحار", "بحر"}, {"اشجار", "شجرة"}, {"طيور", "طائر"},
    {"ازهار", "زهرة"}, {"قلوب", "قلب"}, {"رووس", "رأس"}, {"اقدام", "قدم"}, {"ابواب", "باب"},
    {"نوافذ", "نافذة"}, {"غرف", "غرفة"}, {"شوارع", "شارع"}, {"كلاب", "كلب"}, {"خيول", "حصان"},
    {"احصنه", "حصان"}, {"عظام", "عظم"}, {"اسنان", "سن"}, {"شهور", "شهر"}, {"اسابيع", "أسبوع"},
    {"اموال", "مال"}, {"وجوه", "وجه"}, {"اعين", "عين"}, {"اذان", "أذن"}, {"عمال", "عامل"},
    {"طلاب", "طالب"}, {"هذه", "هذا"}, {"تلك", "ذلك"}, {"انتم", "أنت"}, {"انتن", "أنت"},
    {"انتما", "أنت"}, {"هما", "هو"}, {"هن", "هم"}, {"كانت", "كان"}, {"كنت", "كان"},
    {"كنا", "كان"}, {"يكون", "كان"}, {"تكون", "كان"}, {"نكون", "كان"}, {"اكون", "كان"},
    {"كن", "كان"}, {"يقول", "قال"}, {"تقول", "قال"}, {"قالت", "قال"}, {"قلت", "قال"},
    {"قيل", "قال"}, {"يري", "رأى"}, {"تري", "رأى"}, {"رايت", "رأى"}, {"يجيء", "جاء"},
    {"جاءت", "جاء"}, {"جيت", "جاء"}, {"يجد", "وجد"}, {"يضع", "وضع"}, {"يصل", "وصل"},
    {"يقف", "وقف"}, {"يبيع", "باع"}, {"يشتري", "اشترى"}, {"يعيش", "عاش"}, {"يموت", "مات"},
    {"ينام", "نام"}, {"يزور", "زار"}, {"يعود", "عاد"}, {"يريد", "أراد"}, {"يعطي", "أعطى"},
    {"ياخذ", "أخذ"}, {"يذهب", "ذهب"}, {"عشرين", "عشرون"}, {"ثلاثين", "ثلاثون"},
    {"اربعين", "أربعون"}, {"خمسين", "خمسون"}, {"ستين", "ستون"}, {"سبعين", "سبعون"},
    {"ثمانين", "ثمانون"}, {"تسعين", "تسعون"}, {"اثنين", "اثنان"}, {"مايه", "مئة"}, {NULL, NULL}
};

/* Arabic: the (folded) word is peeled of up to three proclitic layers (و ف,
 * ب ك ل س, ال / لل), verb person prefixes (ي ت ن ا) and one or two
 * suffix layers (plural / dual endings, pronoun suffixes, verb endings); every
 * remaining stem is looked up as it is and with ta marbuta (ه) added. */
static const char *const AR_CONJ[] = { "", "و", "ف", NULL };
static const char *const AR_PREP[] = { "", "ب", "ك", "ل", "س", NULL };
static const char *const AR_VERB[] = { "", "ي", "ت", "ن", "ا", NULL };
static const char *const AR_SUF1[] = { "", "تان", "تين", "ات", "ون", "ين", "ان", "ا", "ه", "ة", "ي", "وا", "ت", "ن", "نا", "تم", "تن", NULL };
static const char *const AR_SUF2[] = { "", "ه", "ها", "هم", "هن", "هما", "ك", "كم", "كن", "ني", "نا", "ي", NULL };

static const char *const *lang_irr_find(Lang L, const char *f, size_t len);

static const BasicWord *ar_check(const char *f, size_t from, size_t to)
{
    char b[64];
    const BasicWord *bw;
    size_t n = to - from;

    if (n < 4 || n + 3 >= sizeof b)                     /* at least two letters */
        return NULL;
    memcpy(b, f + from, n);
    bw = lang_lookup(L_AR, lang_fold_table[L_AR], b, n, 1);
    if (bw)
        return bw;
    {
        const char *const *ie = lang_irr_find(L_AR, b, n);       /* broken plurals */

        if (ie && (bw = lang_lookup_any(L_AR, ie[1])) != NULL)
            return bw;
    }
    if (n >= 6 && memcmp(b + n - 2, "\xd8\xaa", 2) == 0) {       /* مدرستي: ت -> ة */
        memcpy(b + n - 2, "\xd9\x87", 2);
        bw = lang_lookup(L_AR, lang_fold_table[L_AR], b, n, 1);
        if (bw)
            return bw;
        memcpy(b + n - 2, "\xd8\xaa", 2);
    }
    memcpy(b + n, "\xd9\x87", 2);                       /* + ه (ta marbuta) */
    return lang_lookup(L_AR, lang_fold_table[L_AR], b, n + 2, 1);
}

static const BasicWord *ar_stem_lookup(const char *f, size_t len)
{
    size_t c, p, a, v, s1, s2;

    if (len < 6)
        return NULL;
    for (c = 0; AR_CONJ[c]; c++)
        for (p = 0; AR_PREP[p]; p++)
            for (a = 0; a < 3; a++)                     /* 0 none, 1 ال, 2 لل */
                for (v = 0; AR_VERB[v]; v++) {
                    char pre[24];
                    size_t pl, ok = 1;

                    if (a && (v || p == 4))
                        continue;                       /* ال excludes verb prefix / س */
                    if (a == 2 && p != 0 && p != 3)
                        continue;
                    if (v && p != 0 && p != 4)
                        continue;                       /* verb prefix: only سـ before it */
                    strcpy(pre, AR_CONJ[c]);
                    if (a == 2)
                        strcat(pre, "لل");
                    else {
                        strcat(pre, AR_PREP[p]);
                        if (a == 1)
                            strcat(pre, "ال");
                        strcat(pre, AR_VERB[v]);
                    }
                    pl = strlen(pre);
                    if (a == 2 && p != 3 && p != 0)
                        ok = 0;
                    if (!ok || pl >= len || memcmp(f, pre, pl) != 0)
                        continue;
                    for (s1 = 0; AR_SUF1[s1]; s1++) {
                        size_t l1 = strlen(AR_SUF1[s1]);

                        if (l1 && (len - pl <= l1 || memcmp(f + len - l1, AR_SUF1[s1], l1) != 0))
                            continue;
                        for (s2 = 0; AR_SUF2[s2]; s2++) {
                            size_t l2 = strlen(AR_SUF2[s2]), to;
                            const BasicWord *bw;

                            if (l2 && (len - l1 <= l2 + pl ||
                                       memcmp(f + len - l1 - l2, AR_SUF2[s2], l2) != 0))
                                continue;
                            if (!pl && !l1 && !l2)
                                continue;                /* the word itself: done before */
                            to = len - l1 - l2;
                            if (to <= pl)
                                continue;
                            bw = ar_check(f, pl, to);
                            if (bw)
                                return bw;
                        }
                    }
                }
    return NULL;
}

static const LangInfo LANG_INFO[L_COUNT] = {
    { NULL, NULL, 0 },
    { RO_IRREGULAR, RO_RULES, sizeof RO_RULES / sizeof *RO_RULES },
    { FR_IRREGULAR, FR_RULES, sizeof FR_RULES / sizeof *FR_RULES },
    { DE_IRREGULAR, DE_RULES, sizeof DE_RULES / sizeof *DE_RULES },
    { ES_IRREGULAR, ES_RULES, sizeof ES_RULES / sizeof *ES_RULES },
    { HU_IRREGULAR, HU_RULES, sizeof HU_RULES / sizeof *HU_RULES },
    { SV_IRREGULAR, SV_RULES, sizeof SV_RULES / sizeof *SV_RULES },
    { TR_IRREGULAR, NULL, 0 },
    { NL_IRREGULAR, NL_RULES, sizeof NL_RULES / sizeof *NL_RULES },
    { PT_IRREGULAR, PT_RULES, sizeof PT_RULES / sizeof *PT_RULES },
    { AR_IRREGULAR, NULL, 0 }
};

/* Lookup accelerators of the stemmers, built together with the language's
 * hash tables (lang_build): the suffix rules grouped by the last byte of
 * their suffix (empty-suffix rules are in every group, original order kept),
 * and a hash set of the irregular forms. */
#define RULE_IDX_CAP 4096
#define IRR_HASH_BITS 11
#define IRR_HASH_SIZE (1u << IRR_HASH_BITS)
static unsigned short lang_rule_idx[L_COUNT][RULE_IDX_CAP];
static unsigned short lang_rule_off[L_COUNT][257];
static unsigned short lang_irr_tab[L_COUNT][IRR_HASH_SIZE];   /* index + 1 */

static void lang_build_extra(Lang L)
{
    const LangInfo *li = &LANG_INFO[L];
    size_t b, r, n = 0, i;
    unsigned short *idx = lang_rule_idx[L];

    for (b = 0; b < 256; b++) {
        lang_rule_off[L][b] = (unsigned short)n;
        for (r = 0; r < li->nrules; r++) {
            size_t sl = strlen(li->rules[r].suf);

            if ((sl == 0 || (unsigned char)li->rules[r].suf[sl - 1] == b) &&
                n < RULE_IDX_CAP)
                idx[n++] = (unsigned short)r;
        }
    }
    lang_rule_off[L][256] = (unsigned short)n;
    if (li->irr)
        for (i = 0; li->irr[i][0]; i++) {
            unsigned slot = hash_bytes(li->irr[i][0], strlen(li->irr[i][0])) &
                            (IRR_HASH_SIZE - 1u);
            int dup = 0;

            while (lang_irr_tab[L][slot]) {
                if (strcmp(li->irr[lang_irr_tab[L][slot] - 1][0],
                           li->irr[i][0]) == 0) {
                    dup = 1;                 /* the first entry wins */
                    break;
                }
                slot = (slot + 1) & (IRR_HASH_SIZE - 1u);
            }
            if (!dup)
                lang_irr_tab[L][slot] = (unsigned short)(i + 1);
        }
}

/* The irregular entry of language L for the folded word f[0..len), or NULL
 * (same result as scanning li->irr with strcmp, first match wins). */
static const char *const *lang_irr_find(Lang L, const char *f, size_t len)
{
    const LangInfo *li = &LANG_INFO[L];
    unsigned slot = hash_bytes(f, len) & (IRR_HASH_SIZE - 1u);

    while (lang_irr_tab[L][slot]) {
        const char *const *e = li->irr[lang_irr_tab[L][slot] - 1];

        if (strlen(e[0]) == len && memcmp(e[0], f, len) == 0)
            return e;
        slot = (slot + 1) & (IRR_HASH_SIZE - 1u);
    }
    return NULL;
}

static const BasicWord *lang_alt(Lang L, const char *stem, size_t sl,
                                 const char *add)
{
    if (L == L_RO)
        return ro_try_alt(stem, sl, add);
    if (L == L_ES || L == L_PT)
        return es_try_alt(L, stem, sl, add);
    if (L == L_NL)
        return nl_try_alt(stem, sl, add);
    return NULL;
}

/* Suffix stripping on a folded word `f`: for every rule whose suffix the
 * word ends with, the stem + each replacement is looked up. */
static const BasicWord *lang_stem_lookup(Lang L, const char *f, size_t len)
{
    const LangInfo *li = &LANG_INFO[L];
    const unsigned short *bk;
    size_t bi, be, k;

    if (len == 0)
        return NULL;
    if (L == L_TR)
        return tr_stem_lookup(f, len);
    if (L == L_AR)
        return ar_stem_lookup(f, len);
    /* only the rules whose suffix ends with the last byte of the word (and
     * the empty-suffix rules), in their original order */
    bk = lang_rule_idx[L];
    bi = lang_rule_off[L][(unsigned char)f[len - 1]];
    be = lang_rule_off[L][(unsigned char)f[len - 1] + 1];
    for (; bi < be; bi++) {
        const SufRule *ru = &li->rules[bk[bi]];
        size_t sl = strlen(ru->suf), stem;

        if (len < sl + 2 || (sl == 0 && len < 3))
            continue;
        if (sl && memcmp(f + len - sl, ru->suf, sl) != 0)
            continue;
        stem = len - sl;
        if (ru->alt == 2)                         /* alternations first */
            for (k = 0; ru->rep[k]; k++) {
                const BasicWord *bw = lang_alt(L, f, stem, ru->rep[k]);
                if (bw)
                    return bw;
            }
        for (k = 0; ru->rep[k]; k++) {            /* pass 1: plain stem */
            const BasicWord *bw = lang_try(L, f, stem, ru->rep[k]);
            if (bw)
                return bw;
        }
        if (ru->alt != 1)
            continue;
        for (k = 0; ru->rep[k]; k++) {            /* pass 2: stem alternations */
            const BasicWord *bw = lang_alt(L, f, stem, ru->rep[k]);
            if (bw)
                return bw;
        }
    }
    return NULL;
}

/* Folded word -> entry: dictionary form (*q = 2), irregular form or suffix
 * stripping (*q = 1). */
static const BasicWord *lang_resolve_fold(Lang L, const char *fold, size_t fl,
                                          int *q)
{
    const char *const *ie;
    const BasicWord *bw;

    bw = lang_lookup(L, lang_fold_table[L], fold, fl, 1);
    if (bw) {
        *q = 2;
        return bw;
    }
    *q = 1;
    ie = lang_irr_find(L, fold, fl);                  /* irregular forms */
    if (ie) {
        bw = lang_lookup_any(L, ie[1]);
        if (bw)
            return bw;
    }
    return lang_stem_lookup(L, fold, fl);             /* suffix stripping */
}

/* Compounds (German Wasserhahn = Wasser + Hahn, Swedish, Dutch): the last
 * part (the head) is returned; the first part may carry a linking element. */
static const BasicWord *lang_compound(Lang L, const char *f, size_t fl)
{
    static const char *const LINK_DE[] = { "", "s", "n", "e", "es", "en", "er", NULL };
    static const char *const LINK_SV[] = { "", "s", "e", "a", "o", "u", NULL };
    static const char *const LINK_NL[] = { "", "s", "e", "en", NULL };
    const char *const *LINK = L == L_DE ? LINK_DE : L == L_SV ? LINK_SV : LINK_NL;
    size_t cut;

    if (fl < 7)
        return NULL;
    for (cut = fl - 3; cut >= 3; cut--) {
        const BasicWord *head;
        size_t k;
        int q;

        head = lang_resolve_fold(L, f + cut, fl - cut, &q);
        if (!head)
            continue;
        for (k = 0; LINK[k]; k++) {
            size_t ll = strlen(LINK[k]);

            if (cut < 3 + ll || memcmp(f + cut - ll, LINK[k], ll) != 0)
                continue;
            if (lang_lookup(L, lang_fold_table[L], f, cut - ll, 1))
                return head;
        }
    }
    return NULL;
}

/* Language specific last attempts. */
static const BasicWord *lang_fallback(Lang L, const char *f, size_t fl, int *q)
{
    const BasicWord *bw;

    if (L == L_DE) {
        char v[64];
        size_t i, o = 0;
        int changed = 0;

        if (fl > 5 && f[0] == 'g' && f[1] == 'e') {    /* gemacht, gesehen */
            bw = lang_stem_lookup(L_DE, f + 2, fl - 2);
            if (bw)
                return bw;
        }
        for (i = 0; i < fl && o + 1 < sizeof v; i++) { /* ae oe ue -> a o u */
            if (i + 1 < fl && f[i + 1] == 'e' &&
                (f[i] == 'a' || f[i] == 'o' || f[i] == 'u') &&
                !(f[i] == 'u' && i > 0 && f[i - 1] == 'q')) {
                v[o++] = f[i];
                i++;
                changed = 1;
            } else {
                v[o++] = f[i];
            }
        }
        v[o] = '\0';
        if (changed) {
            bw = lang_resolve_fold(L_DE, v, o, q);
            if (bw)
                return bw;
            if (o > 6) {
                bw = lang_compound(L_DE, v, o);
                if (bw)
                    return bw;
            }
        }
        return lang_compound(L_DE, f, fl);
    }
    if (L == L_NL && fl > 5 && f[0] == 'g' && f[1] == 'e') {      /* gewerkt */
        int q2 = 0;
        const BasicWord *bw = lang_resolve_fold(L, f + 2, fl - 2, &q2);

        if (bw) {
            *q = 1;
            return bw;
        }
    }
    if (L == L_SV || L == L_NL)
        return lang_compound(L, f, fl);
    if (L == L_HU && fl > 6 && memcmp(f, "leg", 3) == 0)   /* legnagyobb */
        return lang_resolve_fold(L_HU, f + 3, fl - 3, q);
    return NULL;
}

/* ---------- extra words (aliases) ---------- */

/* Everyday words that the dictionary lacks, or knows only in another sense
 * (sold = hip), given as another name of an existing headword. Keys are
 * folded base forms; inflected forms are reached through the suffix rules.
 * phrase_alias_add() adds more at run time. */
static const struct { unsigned char L; const char *word, *head; } ALIAS_BUILTIN[] = {
    { L_RO, "om", "man" }, { L_RO, "suna", "call" },
    { L_RO, "apel", "call" }, { L_RO, "achita", "pay" },
    { L_RO, "achitare", "payment" }, { L_RO, "sold", "balance" },
    { L_RO, "lucra", "work" }, { L_RO, "deschide", "open" },
    { L_RO, "posturi", "channel" }, { L_RO, "post", "channel" },
    { L_RO, "as", "would" }, { L_RO, "acasa", "house" },
    { L_RO, "medic", "doctor" }, { L_RO, "apasa", "push" },
    { L_RO, "apuca", "catch" }, { L_RO, "incuietoare", "lock" },
    { L_RO, "carnet", "notebook" }, { L_RO, "neplata", "debt" },
    { L_RO, "troleu", "trolleybus" }, { L_RO, "bon", "receipt" },
    { L_RO, "cardiologie", "cardiologist" }, { L_RO, "dermatologie", "dermatologist" },
    { L_RO, "oftalmologie", "ophthalmologist" }, { L_RO, "ginecologie", "gynecologist" },
    { L_RO, "pediatrie", "pediatrician" }, { L_RO, "ortopedie", "orthopedist" },
    { L_RO, "stomatologie", "stomatologist" }, { L_RO, "psihologie", "psychologist" },
    { L_RO, "radiologie", "xray" }, { L_RO, "ecograf", "ultrasound" },
    { L_RO, "tomograf", "tomography" }, { L_RO, "lesina", "faint" },
    { L_RO, "ameti", "dizziness" }, { L_RO, "amplificator", "speaker" },
    { L_RO, "tv", "television" }, { L_RO, "tel", "telephone" },
    { L_RO, "bransare", "hookup" }, { L_RO, "racordare", "hookup" },
    { L_RO, "racord", "hookup" }, { L_RO, "teava", "pipe" },
    { L_RO, "scurgeri", "leak" }, { L_RO, "electricitate", "electricity" },
    { L_RO, "penalitate", "penalty" }, { L_RO, "restanta", "arrears" },
    { L_RO, "internat", "hospitalization" }, { L_RO, "apa-calda", "boiler" },
    { L_RO, "desface", "open" }, { L_RO, "legitimatie", "identity" },
    { L_RO, "sigila", "close" }, { L_RO, "actualiza", "update" },
    { L_RO, "inchiria", "rental" }, { L_RO, "conecta", "connect" },
    { L_EN, "tv", "television" }, { L_EN, "tyre", "tire" },
    { L_EN, "cardiology", "cardiologist" }, { L_EN, "dermatology", "dermatologist" },
    { L_EN, "ophthalmology", "ophthalmologist" }, { L_EN, "gynecology", "gynecologist" },
    { L_EN, "pediatrics", "pediatrician" }, { L_EN, "orthopedics", "orthopedist" },
    { L_EN, "radiology", "xray" }, { L_EN, "fibre", "fiber" },
    { L_EN, "petrol", "gasoline" }, { L_EN, "lorry", "truck" },
    { L_EN, "flat", "apartment" }, { L_EN, "mum", "mother" },
    { L_EN, "dad", "father" }, { L_EN, "bye", "goodbye" },
    { L_EN, "wifi", "wireless" }
};

/* The same for every language: frequent words and forms that are neither an
 * entry of english_words.h nor reached by the stemmer (generated file). */
#include "word_aliases.h"
#include "word_names.h"
#include "word_dates.h"

typedef struct {
    unsigned char  L;
    unsigned short entry;            /* index into english_words[] */
    char           key[48];
} Alias;

static Alias   *alias_v;             /* sorted by (L, key) */
static size_t   alias_n, alias_cap;
static size_t   alias_of[L_COUNT];   /* how many per language */
static unsigned lookup_gen = 1;      /* changes when lookups may change; the
                                      * per-thread memo below checks it */

static int alias_cmp(unsigned char L, const char *key, const Alias *a)
{
    return L != a->L ? (L < a->L ? -1 : 1) : strcmp(key, a->key);
}

/* Position of (L, key), or where to insert it. */
static size_t alias_pos(Lang L, const char *key, int *found)
{
    size_t lo = 0, hi = alias_n;

    *found = 0;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = alias_cmp((unsigned char)L, key, &alias_v[mid]);

        if (c == 0) {
            *found = 1;
            return mid;
        }
        if (c < 0)
            hi = mid;
        else
            lo = mid + 1;
    }
    return lo;
}

static const BasicWord *alias_find(Lang L, const char *f, size_t len)
{
    char key[48];
    int ok;
    size_t i;

    if (!alias_of[L] || len == 0 || len >= sizeof key)
        return NULL;
    memcpy(key, f, len);
    key[len] = '\0';
    i = alias_pos(L, key, &ok);
    return ok ? &english_words[alias_v[i].entry] : NULL;
}

static int alias_add_nl(Lang L, const char *word, const char *head)
{
    char key[64];
    const BasicWord *bw = lookup_exact(head, strlen(head));
    size_t len = lang_normalize(word, strlen(word), key, sizeof key, 1), i;
    int found;

    if (!bw || len == 0 || len >= sizeof alias_v->key)
        return -1;
    i = alias_pos(L, key, &found);
    if (!found) {
        if (alias_n == alias_cap) {
            size_t nc = alias_cap ? alias_cap * 2 : 64;
            Alias *nv = realloc(alias_v, nc * sizeof *nv);

            if (!nv)
                return -1;
            alias_v = nv;
            alias_cap = nc;
        }
        memmove(alias_v + i + 1, alias_v + i, (alias_n - i) * sizeof *alias_v);
        alias_n++;
        alias_of[L]++;
        alias_v[i].L = (unsigned char)L;
        memcpy(alias_v[i].key, key, len + 1);
    }
    alias_v[i].entry = (unsigned short)(bw - english_words);
    lookup_gen++;
    return 0;
}

/* WORD_SENSES (word_aliases.h), sorted by language and folded word. */
#define READ_MAX (sizeof WORD_SENSES / sizeof *WORD_SENSES)
static struct { unsigned char L, first; char key[24], norm[32];
                unsigned short entry; } read_v[READ_MAX];
static size_t read_n;

static int read_cmp(int L, const char *key, size_t i)
{
    return L != read_v[i].L ? L - read_v[i].L : strcmp(key, read_v[i].key);
}

/* The second readings of a word (folded f; w/len as written): ids into out,
 * returns how many. *first = the reading that is the usual one, or NULL. A
 * reading spelled exactly as the word goes before one that only looks like it
 * without diacritics; a word written with diacritics has only exact ones. */
static size_t read_find(Lang L, const char *f, const char *w, size_t len,
                        unsigned *out, size_t max, const BasicWord **first)
{
    char norm[64];
    size_t lo = 0, hi = read_n, n = 0, i;
    int pass, marked;

    *first = NULL;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;

        if (read_cmp(L, f, mid) > 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo >= read_n || read_cmp(L, f, lo) != 0 ||
        !lang_normalize(w, len, norm, sizeof norm, 0))
        return 0;
    marked = strcmp(norm, f) != 0;
    for (pass = 0; pass < (marked ? 1 : 2); pass++)
        for (i = lo; i < read_n && read_cmp(L, f, i) == 0; i++) {
            int same = strcmp(norm, read_v[i].norm) == 0;

            if (same != !pass)
                continue;
            if (read_v[i].first && !*first && (same || n == 0))
                *first = &english_words[read_v[i].entry];
            if (n < max)
                out[n++] = read_v[i].entry + 1u;
        }
    return n;
}

static void fix_sub_build(void);

static void read_build(void)
{
    size_t i, j;

    read_n = 0;
    for (i = 0; i < READ_MAX; i++) {
        const char *w = WORD_SENSES[i].word;
        const BasicWord *bw = lookup_exact(WORD_SENSES[i].head, strlen(WORD_SENSES[i].head));
        char key[64], norm[64];
        size_t k = lang_normalize(w, strlen(w), key, sizeof key, 1);
        size_t m = lang_normalize(w, strlen(w), norm, sizeof norm, 0);

        if (!bw || !k || !m || k >= sizeof read_v->key || m >= sizeof read_v->norm)
            continue;
        for (j = read_n; j > 0 && read_cmp(WORD_SENSES[i].L, key, j - 1) < 0; j--)
            read_v[j] = read_v[j - 1];
        read_v[j].L = WORD_SENSES[i].L;
        read_v[j].first = WORD_SENSES[i].first;
        read_v[j].entry = (unsigned short)(bw - english_words);
        memcpy(read_v[j].key, key, k + 1);
        memcpy(read_v[j].norm, norm, m + 1);
        read_n++;
    }
}

static int alias_sort(const void *a, const void *b)
{
    const Alias *x = a, *y = b;
    int c = alias_cmp(x->L, x->key, y);

    return c ? c : (int)x->entry - (int)y->entry;
}

static void alias_build(void)
{
    const size_t n = sizeof WORD_ALIASES / sizeof *WORD_ALIASES;
    size_t i;

    /* the big table: all at once, then sorted */
    alias_v = malloc((n + 256) * sizeof *alias_v);
    if (alias_v) {
        alias_cap = n + 256;
        for (i = 0; i < n; i++) {
            const BasicWord *bw = lookup_exact(WORD_ALIASES[i].head,
                                               strlen(WORD_ALIASES[i].head));
            Alias *a = &alias_v[alias_n];
            char key[64];
            size_t len = lang_normalize(WORD_ALIASES[i].word,
                                        strlen(WORD_ALIASES[i].word), key, sizeof key, 1);

            if (!bw || len == 0 || len >= sizeof a->key)
                continue;
            a->L = WORD_ALIASES[i].L;
            a->entry = (unsigned short)(bw - english_words);
            memcpy(a->key, key, len + 1);
            alias_n++;
        }
        qsort(alias_v, alias_n, sizeof *alias_v, alias_sort);
        for (i = 0, alias_cap = n + 256; i + 1 < alias_n; )   /* one meaning each */
            if (alias_cmp(alias_v[i].L, alias_v[i].key, &alias_v[i + 1]) == 0) {
                memmove(&alias_v[i + 1], &alias_v[i + 2],
                        (alias_n - i - 2) * sizeof *alias_v);
                alias_n--;
            } else {
                i++;
            }
        for (i = 0; i < alias_n; i++)
            alias_of[alias_v[i].L]++;
    }
    for (i = 0; i < sizeof ALIAS_BUILTIN / sizeof *ALIAS_BUILTIN; i++)
        (void)alias_add_nl((Lang)ALIAS_BUILTIN[i].L, ALIAS_BUILTIN[i].word,
                           ALIAS_BUILTIN[i].head);
}

static unsigned vocab_find(const char *txt, size_t tl);

/* Runs the suffix rules of language L on the folded word f and looks every
 * candidate base form up among the aliases (vocab == 0, returns entry + 1) or
 * in the vocabulary (vocab == 1, returns a vector id). 0 = nothing found. */
static unsigned stem_other(Lang L, const char *f, size_t len, int vocab)
{
    const LangInfo *li = &LANG_INFO[L];
    size_t bi, be, k;

    if (L == L_EN || !li->rules || len < 3 || len >= 60 ||
        (!vocab && !alias_of[L]))
        return 0;
    bi = lang_rule_off[L][(unsigned char)f[len - 1]];
    be = lang_rule_off[L][(unsigned char)f[len - 1] + 1];
    for (; bi < be; bi++) {
        const SufRule *ru = &li->rules[lang_rule_idx[L][bi]];
        size_t sl = strlen(ru->suf), stem;

        if (len < sl + (vocab ? 4u : 2u) || (sl && memcmp(f + len - sl, ru->suf, sl) != 0))
            continue;
        stem = len - sl;
        for (k = 0; ru->rep[k]; k++) {
            char c[80];
            size_t al = strlen(ru->rep[k]);
            unsigned id = 0;

            if (stem + al >= sizeof c)
                continue;
            memcpy(c, f, stem);
            memcpy(c + stem, ru->rep[k], al + 1);
            if (vocab) {
                id = vocab_find(c, stem + al);
            } else {
                const BasicWord *bw = alias_find(L, c, stem + al);
                if (bw)
                    id = (unsigned)(bw - english_words) + 1;
            }
            if (id)
                return id;
        }
    }
    return 0;
}

/* quality (optional): 2 = dictionary form (with or without diacritics),
 * 1 = found through irregular table / stemming / compound splitting. */
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define PC_TLS _Thread_local
#elif defined(__GNUC__)
#define PC_TLS __thread
#elif defined(_MSC_VER)
#define PC_TLS __declspec(thread)
#elif defined(PHRASE_CURVE_SINGLE_THREAD)
#define PC_TLS
#else
#error "no thread-local storage on this compiler: define PHRASE_CURVE_SINGLE_THREAD (the library is then not thread-safe)"
#endif

/* Memo of find_word_lang(): the result is a pure function of (language,
 * written token), and the same words come back all the time (function words,
 * the same word tried by the five detectors, a word seen again in the next
 * phrase), so the last results are kept in a small direct-mapped cache
 * (per thread). Tokens longer than MEMO_KEY_MAX bytes are not cached. */
#define MEMO_BITS    11
#define MEMO_SIZE    (1u << MEMO_BITS)
#define MEMO_KEY_MAX 40
typedef struct {
    unsigned       h, gen;      /* gen: lookup_gen when it was stored  */
    unsigned short idx1;        /* dictionary entry + 1, 0 = not found */
    unsigned char  len, L, q;   /* len == 0: slot unused               */
    char           key[MEMO_KEY_MAX];
} LangMemo;
static PC_TLS LangMemo lang_memo[MEMO_SIZE];

static const BasicWord *find_word_lang_slow(Lang L, const char *w, size_t len,
                                            int *quality);

static const BasicWord *find_word_lang(Lang L, const char *w, size_t len,
                                       int *quality)
{
    unsigned h, x;
    LangMemo *m, *m1;
    const BasicWord *bw;
    int q = 0;

    if (L == L_EN || len == 0 || len > MEMO_KEY_MAX)
        return find_word_lang_slow(L, w, len, quality);
    h = hash_bytes(w, len) ^ ((unsigned)L * 0x9E3779B9u);
    x = h;                                 /* murmur3 finalizer: the low  */
    x ^= x >> 16;                          /* bits of FNV alone are weak  */
    x *= 0x85EBCA6Bu;
    x ^= x >> 13;
    x *= 0xC2B2AE35u;
    x ^= x >> 16;
    m = &lang_memo[x & (MEMO_SIZE - 1u)];
    m1 = &lang_memo[(x & (MEMO_SIZE - 1u)) ^ 1u];      /* 2-way */
    if (!(m->len == len && m->L == (unsigned char)L && m->h == h &&
          m->gen == lookup_gen &&
          memcmp(m->key, w, len) == 0)) {
        if (m1->len == len && m1->L == (unsigned char)L && m1->h == h &&
            m1->gen == lookup_gen &&
            memcmp(m1->key, w, len) == 0) {
            m = m1;
        } else {
            LangMemo tmp;

            bw = find_word_lang_slow(L, w, len, &q);
            *m1 = *m;                      /* the old entry becomes way 2 */
            tmp.h = h;
            tmp.gen = lookup_gen;
            tmp.len = (unsigned char)len;
            tmp.L = (unsigned char)L;
            tmp.q = (unsigned char)q;
            tmp.idx1 = bw ? (unsigned short)(bw - english_words + 1) : 0;
            memcpy(tmp.key, w, len);
            *m = tmp;
            if (quality)
                *quality = q;
            return bw;
        }
    }
    if (quality)
        *quality = m->q;
    return m->idx1 ? &english_words[m->idx1 - 1] : NULL;
}

static const BasicWord *find_word_lang_slow(Lang L, const char *w, size_t len,
                                            int *quality)
{
    char norm[64], fold[64];
    size_t nl, fl;
    const BasicWord *bw;
    int q = 0;

    if (quality)
        *quality = 0;
    if (L == L_EN)
        return find_word_en_q(w, len, quality);
    if (!lang_ready[L])
        lang_build(L);
    if (len == 0 || len >= 60)
        return NULL;
    nl = lang_normalize(w, len, norm, sizeof norm, 0);
    fl = lang_normalize(w, len, fold, sizeof fold, 1);
    if (!nl || !fl)
        return NULL;

    {
        unsigned r[CURVE_ALT_MAX];

        (void)read_find(L, fold, w, len, r, CURVE_ALT_MAX, &bw);   /* its usual meaning */
    }
    if (!bw)
        bw = lang_lookup(L, lang_exact_table[L], norm, nl, 0);  /* exact spelling */
    if (bw) {
        if (quality)
            *quality = 2;
        return bw;
    }
    if (L == L_TR && !lang_lookup(L, lang_fold_table[L], fold, fl, 1)) {
        int k = tr_negated(fold, fl, &bw);          /* istemiyorum = want */

        if (k == 1 || k == 2) {
            if (quality)
                *quality = 1;
            return bw;
        }
    }
    /* A linked word is an explicit statement: it wins over a guess made by
     * stemming (de "gefahren" = drive, not Gefahr), not over a real entry. */
    bw = alias_find(L, fold, fl);
    if (bw && !lang_lookup(L, lang_fold_table[L], fold, fl, 1)) {
        if (quality)
            *quality = 2;
        return bw;
    }
    if (L == L_DE) {                    /* große must not become Größe */
        size_t k;
        for (k = 0; k < len && (unsigned char)w[k] < 0x80; k++)
            ;
        if (k < len && lang_lookup(L, lang_fold_table[L], fold, fl, 1)) {
            bw = lang_stem_lookup(L, fold, fl);     /* inflection of a shorter word */
            if (!bw) {
                const char *const *ie = lang_irr_find(L, fold, fl);
                if (ie)
                    bw = lang_lookup_any(L, ie[1]);
            }
            if (bw) {
                if (quality)
                    *quality = 1;
                return bw;
            }
        }
    }
    bw = lang_resolve_fold(L, fold, fl, &q);                 /* the rest */
    if (!bw)
        bw = lang_fallback(L, fold, fl, &q);
    if (!bw) {                                               /* extra words */
        bw = alias_find(L, fold, fl);
        q = bw ? 2 : 1;
        if (!bw && !vocab_find(w, len)) {
            unsigned id = stem_other(L, fold, fl, 0);
            if (id)
                bw = &english_words[id - 1];
        }
    }
    if (bw && quality)
        *quality = q;
    return bw;
}

/* Next token of a UTF-8 text: a run of letters (optionally with inner
 * hyphens). Returns 0 when the text is exhausted. */
static int is_digit_ch(char c)
{
    return c >= '0' && c <= '9';
}

static int has_digit(const char *t, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++)
        if (is_digit_ch(t[i]))
            return 1;
    return 0;
}

/* Characters of a token: letters and ASCII digits (so "42" is a token). */
static int is_tok_cp(unsigned cp)
{
    return is_letter_cp(cp) || (cp >= '0' && cp <= '9');
}

/* hyphens: bit 0 = a hyphen between letters joins them into one token,
 * bit 1 = so does an apostrophe (l'homme, aujourd'hui). */
static int next_token(const char **pp, const char *end, int hyphens,
                      const char **tok, size_t *tlen)
{
    const char *p = *pp;
    int l = 1;
    unsigned cp = 0;

    while (p < end) {
        cp = utf8_decode(p, (size_t)(end - p), &l);
        if (is_tok_cp(cp))
            break;
        p += l;
    }
    if (p >= end) {
        *pp = p;
        return 0;
    }
    *tok = p;
    for (;;) {
        p += l;
        if (p >= end)
            break;
        cp = utf8_decode(p, (size_t)(end - p), &l);
        if (is_tok_cp(cp))
            continue;
        if ((((hyphens & 1) && cp == '-') ||
             ((hyphens & 2) && (cp == '\'' || cp == 0x2019))) &&
            p + l < end) {
            int l2;
            unsigned cp2 = utf8_decode(p + l, (size_t)(end - (p + l)), &l2);
            if (is_tok_cp(cp2)) {
                p += l;
                cp = cp2;
                l = l2;
                continue;
            }
        }
        break;
    }
    *tlen = (size_t)(p - *tok);
    *pp = p;
    return 1;
}

/* ====================================================================== */
/*  Language detection / selection                                        */
/* ====================================================================== */

static void fold_key(const char *t, char *key, size_t cap);

/* Words that exist in only one language (not in English, and in no other
 * supported one), so they settle the language of a short phrase where
 * ambiguous words ("am", "net", "are") tie. Folded, lowercase. */
static const char *const MARKER_WORDS[L_COUNT][32] = {
    { NULL },
    { "nu", "nici", "foarte", "pentru", "acasa", "daca", "dupa", "multumesc", NULL },
    { "le", "les", "une", "des", "est", "dans", "pour", "avec", "pas", "qui",
      "sont", "mais", "nous", "vous", "je", "il", "elle", "cette", "bonjour",
      "merci", "oui", NULL },
    { "der", "das", "und", "ist", "nicht", "ich", "mit", "auf", "zu", "von",
      "auch", "sich", "aber", "wir", "bitte", "danke", "nein", "kein", "keine",
      "eine", "einen", "haben", "sind", "werden", NULL },
    { "los", "las", "una", "que", "por", "para", "con", "pero", "muy", "como",
      "esta", "estoy", "tengo", "hay", "gracias", "hola", "buenos", "buenas",
      "usted", "tambien", "quiero", NULL },
    { "egy", "nem", "hogy", "az", "es", "vagyok", "mar", "ez", "csak", "kerem",
      "koszonom", "szeretnek", "szia", "nincs", "volt", "lesz", "kell",
      "szeretnem", "nagyon", "igen", NULL },
    { "och", "att", "jag", "inte", "som", "ett", "tack", "hej", "nej", "mycket",
      "bara", "ocksa", "fran", "vill", "jag", "dig", "mig", "hur", "nar", "vad",
      "varfor", "ska", "kan", "har", NULL },
    { "ve", "bir", "bu", "icin", "cok", "ben", "sen", "degil", "ama", "evet",
      "hayir", "merhaba", "tesekkur", "lutfen", "gibi", "daha", "var", "yok",
      "nasil", "nerede", "icinde", "ile", "veya", "cunku", NULL },
    { "het", "een", "niet", "ik", "jij", "wij", "ook", "maar", "naar", "voor",
      "geen", "omdat", "dank", "hallo", "alstublieft", "graag", "wordt", "deze",
      "heeft", "hebben", "zijn", "veel", "nog", "wel", "dat", "dit", NULL },
    { "nao", "uma", "voce", "tambem", "obrigado", "obrigada", "ola", "isso",
      "entao", "sao", "estou", "tenho", "pra", "voces", "nos", "ainda", "porem",
      "muito", "bom", "dia", "mais", "quando", "como", NULL },
    { "في", "من", "على", "الى", "هذا", "هذه", "ان", "لا", "ما", "هو", "هي",
      "كان", "مع", "عن", "كل", "ثم", "او", "لم", "قد", "التي", "الذي", "انا",
      "نحن", "شكرا", "مرحبا", "نعم", NULL }
};

/* Folded key of a token for the marker lists (the same for every language):
 * returns 0 when the token cannot be a marker word (empty or too long). */
static int marker_key(const char *tok, size_t tl, char key[24])
{
    char buf[24];

    if (tl == 0 || tl >= sizeof buf)
        return 0;
    memcpy(buf, tok, tl);
    buf[tl] = '\0';
    fold_key(buf, key, 24);
    {   /* fold_key only knows Romanian letters: fold the rest as well */
        char k2[24];
        if (lang_normalize(buf, tl, k2, sizeof k2, 1))
            memcpy(key, k2, strlen(k2) + 1);
    }
    return 1;
}

static int is_marker_key(Lang L, const char *key)
{
    size_t i;

    if (L == L_EN)
        return 0;
    for (i = 0; MARKER_WORDS[L][i]; i++)
        if (MARKER_WORDS[L][i][0] == key[0] && strcmp(key, MARKER_WORDS[L][i]) == 0)
            return 1;
    return 0;
}

/* French elision: l' d' j' n' m' s' c' t' qu' + letter, the apostrophe
 * preceded by a non-letter or by the previous word's end only when the
 * elided word is that short (so "don't" and "o'clock" do not count). */
static int count_fr_elisions(const char *phrase, const char *end)
{
    const char *q;
    int n = 0;

    for (q = phrase; q < end; q++) {
        size_t al;
        unsigned char before, nx;
        int ok = 0;

        if (*q == '\'' )
            al = 1;
        else if ((unsigned char)q[0] == 0xE2 && q + 2 < end &&
                 (unsigned char)q[1] == 0x80 && (unsigned char)q[2] == 0x99)
            al = 3;
        else
            continue;
        if (q == phrase || q + al >= end)
            continue;
        nx = (unsigned char)q[al];
        if (!(is_letter((char)nx) || nx >= 0x80))
            continue;
        before = (unsigned char)q[-1];
        if (strchr("ldjnmsctLDJNMSCT", (char)before) &&
            (q - 1 == phrase || !(is_letter(q[-2]) || (unsigned char)q[-2] >= 0x80)))
            ok = 1;
        else if ((before == 'u' || before == 'U') && q - 2 >= phrase &&
                 (q[-2] == 'q' || q[-2] == 'Q') &&
                 (q - 2 == phrase || !is_letter(q[-3])))
            ok = 1;
        if (ok)
            n++;
    }
    return n;
}

static int compound_number(Lang L, const char *tok, size_t tl);
static int compound_number_f(Lang L, const char *f, size_t fl);

/* What one word says about the language: adds to sc[]. Depends on the word only. */
static void detect_word(const char *tok, size_t tl, int sc[L_COUNT])
{
    size_t i = 0;
    int ascii = 1, qv, L;

    while (i < tl) {                       /* letters of one language */
        int l;
        unsigned raw = utf8_decode(tok + i, tl - i, &l);
        unsigned cp = lower_cp(raw);
        i += (size_t)l;
        if (cp >= 0x80)
            ascii = 0;
        if (raw == 0x130 || raw == 0x131 || raw == 0x11E || raw == 0x11F)
            sc[L_TR] += 3;                     /* İ ı Ğ ğ */
        else if (raw == 0x15E || raw == 0x15F)
            sc[L_TR] += 2;                     /* Ş ş (cedilla) */
        if (cp >= 0x621 && cp <= 0x64A)
            sc[L_AR] += 2;                     /* Arabic letters */
        switch (cp) {
        case 0xE3: case 0xF5:                  /* ã õ */
            sc[L_PT] += 3; break;
        case 0x103: case 0x219: case 0x21B:   /* ă ș ț */
            sc[L_RO] += 3; break;
        case 0xE2:                             /* â */
            sc[L_RO] += 1; sc[L_PT] += 1; break;
        case 0xEE:                             /* î */
            sc[L_RO] += 1; sc[L_FR] += 1; break;
        case 0xEB: case 0xEF:                  /* ë ï */
            sc[L_FR] += 1; sc[L_NL] += 1; break;
        case 0xE7:                             /* ç */
            sc[L_FR] += 1; sc[L_TR] += 1; sc[L_PT] += 1; break;
        case 0xE0: case 0xE8: case 0xEA: case 0xF4:
        case 0xFB: case 0xF9: case 0x153: case 0xFF:
            sc[L_FR] += 1; break;              /* à è ê ô û ù œ ÿ */
        case 0xDF:                             /* ß */
            sc[L_DE] += 3; break;
        case 0xE4:                             /* ä */
            sc[L_DE] += 1; sc[L_SV] += 1; break;
        case 0xE5:                             /* å */
            sc[L_SV] += 3; break;
        case 0xF6:                             /* ö */
            sc[L_DE] += 1; sc[L_HU] += 1; sc[L_SV] += 1; sc[L_TR] += 1; break;
        case 0xFC:                             /* ü */
            sc[L_DE] += 1; sc[L_HU] += 1; sc[L_TR] += 1; break;
        case 0xF1:                             /* ñ */
            sc[L_ES] += 3; break;
        case 0x151: case 0x171:                /* ő ű */
            sc[L_HU] += 4; break;
        }
    }

    if (ascii && tl < 32) {
        if (lookup_exact(tok, tl))
            sc[L_EN] += 2;
        else if (find_word_en(tok, tl))
            sc[L_EN] += 1;
    }
    {
        char fb[64];
        size_t fbl = lang_normalize(tok, tl, fb, sizeof fb, 1);
        char mk[24];
        int has_mk = marker_key(tok, tl, mk);

        for (L = L_RO; L < L_COUNT; L++) {
            if (find_word_lang((Lang)L, tok, tl, &qv))
                sc[L] += qv == 2 ? 2 : 1;
            if (has_mk && is_marker_key((Lang)L, mk))
                sc[L] += 2;
            if (fbl && compound_number_f((Lang)L, fb, fbl) > 0)   /* huszonegy ... */
                sc[L] += 2;
        }
    }
}

/* The same words come back in every text: their votes are kept, in a small table
 * per thread, or in a large one for the time of a call that reads many texts
 * (detect_begin() ... detect_end()). */
#define DETECT_BITS 9
#define DETECT_BITS_CALL 14
#define DETECT_KEY  26
typedef struct {
    unsigned      h, gen;
    unsigned char len;                         /* 0 = unused */
    unsigned char v[L_COUNT];
    char          key[DETECT_KEY];
} DetectMemo;
static PC_TLS DetectMemo detect_memo[1u << DETECT_BITS];
static PC_TLS DetectMemo *detect_call;

static DetectMemo *detect_begin(size_t texts)
{
    if (texts <= 100 || detect_call)
        return NULL;
    detect_call = calloc((size_t)1 << DETECT_BITS_CALL, sizeof *detect_call);
    return detect_call;
}

static void detect_end(DetectMemo *m)
{
    if (m) {
        detect_call = NULL;
        free(m);
    }
}

const char *phrase_detect_language(const char *phrase)
{
    static const char *const CODE[L_COUNT] = { "en", "ro", "fr", "de", "es", "hu", "sv", "tr", "nl", "pt", "ar" };
    int sc[L_COUNT] = { 0 };
    const char *p, *end, *tok, *q;
    size_t tl;
    int best = 0, L;

    pc_init();

    if (!phrase)
        return "en";
    end = phrase + strlen(phrase);
    p = phrase;
    while (next_token(&p, end, 0, &tok, &tl)) {
        int v[L_COUNT] = { 0 };
        DetectMemo *m;
        unsigned h;

        if (has_digit(tok, tl))
            continue;                          /* numbers say nothing */
        if (tl > DETECT_KEY) {
            detect_word(tok, tl, sc);
            continue;
        }
        h = hash_bytes(tok, tl);
        h ^= h >> 15;
        h *= 0x85EBCA6Bu;
        h ^= h >> 13;
        m = detect_call ? &detect_call[h & ((1u << DETECT_BITS_CALL) - 1u)]
                        : &detect_memo[h & ((1u << DETECT_BITS) - 1u)];
        if (!(m->len == tl && m->h == h && m->gen == lookup_gen && memcmp(m->key, tok, tl) == 0)) {
            detect_word(tok, tl, v);
            m->h = h;
            m->gen = lookup_gen;
            m->len = (unsigned char)tl;
            memcpy(m->key, tok, tl);
            for (L = 0; L < L_COUNT; L++)
                m->v[L] = (unsigned char)(v[L] > 255 ? 255 : v[L]);
        }
        for (L = 0; L < L_COUNT; L++)
            sc[L] += m->v[L];
    }
    for (q = phrase; q + 1 < end; q++)         /* ¿ ¡ open Spanish questions */
        if ((unsigned char)q[0] == 0xC2 &&
            ((unsigned char)q[1] == 0xBF || (unsigned char)q[1] == 0xA1))
            sc[L_ES] += 4;
    sc[L_FR] += 3 * count_fr_elisions(phrase, end);
    /* Romanian elisions: a lone n / m / s / l glued with a hyphen to a word
     * that starts with a vowel ("n-am", "m-am", "s-a", "l-am") */
    for (q = phrase; q + 2 < end; q++) {
        unsigned char before = q == phrase ? ' ' : (unsigned char)q[-1];
        unsigned char after = (unsigned char)q[2];

        if (q[1] == '-' && (q[0] == 'n' || q[0] == 'm' || q[0] == 's' ||
                            q[0] == 'l' || q[0] == 'N' || q[0] == 'M' ||
                            q[0] == 'S' || q[0] == 'L') &&
            !(before >= 0x80 || is_letter((char)before) ||
              (before >= '0' && before <= '9')) &&
            (after >= 0x80 || after == 'a' || after == 'e' || after == 'i' ||
             after == 'o' || after == 'u' || after == 'A' || after == 'E' ||
             after == 'I' || after == 'O' || after == 'U'))
            sc[L_RO] += 3;  /* vowel next: n-am, m-a, s-au (not "s-curve") */
    }
    for (L = 1; L < L_COUNT; L++)              /* English wins ties */
        if (sc[L] > sc[best])
            best = L;
    return CODE[best];
}

static int lang_is(const char *s, const char *code)
{
    return lower(s[0]) == code[0] && s[0] && lower(s[1]) == code[1] &&
           (s[2] == '\0' || s[2] == '-' || s[2] == '_');
}

static Lang lang_from_code(const char *s)
{
    static const char *const CODE[L_COUNT] = { "en", "ro", "fr", "de", "es", "hu", "sv", "tr", "nl", "pt", "ar" };
    int L;

    for (L = 0; L < L_COUNT; L++)
        if (lang_is(s, CODE[L]))
            return (Lang)L;
    return L_EN;                               /* "en" and anything unknown */
}

static Lang resolve_lang(const char *phrase, const char *lang)
{
    if (!lang || (lower(lang[0]) == 'a' && word_equals(lang, strlen(lang), "auto")))
        return lang_from_code(phrase_detect_language(phrase));
    if (lang[0] == '\0')
        return L_EN;
    return lang_from_code(lang);
}

/* ====================================================================== */
/*  Curves                                                                */
/* ====================================================================== */

/* ---------- word collection (shared) ---------- */

/* Stop words are recognized by their English headword, so the same list
 * works for every language. */
static const char *const STOPWORDS[] = {
    "a", "the", "and", "or", "but", "if", "of", "to", "in", "on", "at", "by",
    "for", "with", "from", "as", "than", "that", "this", "who", "how", "when",
    "where", "why", "because", "though", "while", "be", "do", "have", "may",
    "will", "let", "seem", "I", "he", "you", "there", "here", "so", "very",
    "not", "only", "even", "quite", "enough", "still", "again", "ever",
    "then", "well", "other", "some", "any", "every", "such", NULL
};

static int is_stopword(const char *w)
{
    size_t i;
    for (i = 0; STOPWORDS[i]; i++)
        if (word_equals(w, strlen(w), STOPWORDS[i]))
            return 1;
    return 0;
}

static int entry_is_aux(const BasicWord *bw);

/* Per dictionary entry facts that never change, computed on first use:
 * 0 = not computed yet, else bit 0 = computed, bit 1 = stop word, bit 2 =
 * auxiliary verb. */
static unsigned char entry_stop[ENGLISH_WORD_COUNT];

static int entry_is_stopword(const BasicWord *bw)
{
    unsigned char *e = &entry_stop[bw - english_words];

    if (!*e)
        *e = (unsigned char)(1 | (is_stopword(bw->word) ? 2 : 0) |
                             (entry_is_aux(bw) ? 4 : 0));
    return (*e & 2) != 0;
}

/* Importance weight of a dictionary entry (see CURVE_WEIGHT_* in the header). */
static double word_weight(const BasicWord *bw, int exact)
{
    if (bw->part_of_speach & BASIC_WORD_NOUN)
        return exact ? CURVE_WEIGHT_EXACT_NOUN : CURVE_WEIGHT_NOUN;
    if (bw->part_of_speach & BASIC_WORD_VERB)
        return CURVE_WEIGHT_VERB;
    return CURVE_WEIGHT_OTHER;
}

/* Usage domains (see english_words.h); the position in this list is the id
 * stored per point (ids start at 1, 0 = no domain). */
static const char *const DOMAIN_NAMES[] = {
    "business", "finance", "insurance", "law", "politics", "military",
    "medicine", "body", "science", "mathematics", "nature", "plants",
    "agriculture", "animals", "weather", "time", "colors", "food", "home",
    "clothing", "materials", "construction", "technology",
    "telecommunications", "customer_service", "transport", "travel",
    "education", "religion", "entertainment", "media", "music", "arts",
    "language", "sports", "family", "society", "emotion", NULL
};

/* Domain id of a dictionary entry for comparison purposes: only nouns and
 * verbs carry one, and the "general" domain counts as none (0). */
/* Reserved domain id: the point comes from a word that is not in the
 * dictionary (see CURVE_UNKNOWN_PENALTY). */
#define DOMAIN_UNKNOWN 255

static unsigned char word_domain_slow(const BasicWord *bw);

/* word_domain() result per entry + 1 (0 = not computed yet). */
static unsigned char entry_dom[ENGLISH_WORD_COUNT];

static unsigned char word_domain(const BasicWord *bw)
{
    unsigned char *e = &entry_dom[bw - english_words];

    if (!*e)
        *e = (unsigned char)(word_domain_slow(bw) + 1);
    return (unsigned char)(*e - 1);
}

static unsigned char word_domain_slow(const BasicWord *bw)
{
    size_t i;

    if (!bw->domain ||
        !(bw->part_of_speach & (BASIC_WORD_NOUN | BASIC_WORD_VERB)))
        return 0;
    for (i = 0; DOMAIN_NAMES[i]; i++)
        if (strcmp(bw->domain, DOMAIN_NAMES[i]) == 0)
            return (unsigned char)(i + 1);
    return 0;                                   /* "general" / unknown */
}

/* ---------- alternative senses ---------- */

static int sense_add(unsigned *out, size_t *n, const BasicWord *bw, const BasicWord *b)
{
    unsigned id = (unsigned)(b - english_words) + 1;
    size_t k;

    if (b == bw || entry_is_stopword(b))
        return 0;
    for (k = 0; k < *n; k++)
        if (out[k] == id)
            return 0;
    if (*n < CURVE_ALT_MAX)
        out[(*n)++] = id;
    return 1;
}

/* The other dictionary entries the written word may stand for (entry + 1, 0 =
 * none): homographs of the entry that was found, the base form of an
 * irregular form with the same spelling (fiu = son / be) and aliases. A word
 * written with diacritics only gets homographs spelled exactly alike. Function
 * words have no other senses: they would match everywhere (nu = no ~ si). */
static void find_senses(Lang L, const char *tok, size_t tl, const BasicWord *bw,
                        int exact, unsigned out[CURVE_ALT_MAX])
{
    char fold[64], norm[64], kb[64];
    size_t fl, nl = 0, n = 0, i;
    int marked = 0;
    const BasicWord *b, *al;

    memset(out, 0, CURVE_ALT_MAX * sizeof *out);
    if (!bw || tl == 0 || tl >= 60 || entry_is_stopword(bw))
        return;
    for (i = 0; i < tl; i++) {
        if (tok[i] >= '0' && tok[i] <= '9')
            return;
        if (tok[i] == ' ')                 /* a number written in words */
            return;
        if ((unsigned char)tok[i] >= 0x80)
            marked = 1;
    }
    fl = lang_normalize(tok, tl, fold, sizeof fold, 1);
    if (!fl)
        return;
    {
        unsigned r[CURVE_ALT_MAX];
        size_t k = read_find(L, fold, tok, tl, r, CURVE_ALT_MAX, &b), j;

        for (j = 0; j < k; j++)
            sense_add(out, &n, bw, &english_words[r[j] - 1]);
        if (b == bw) {          /* the entry spelled like the word comes second */
            const BasicWord *o;

            kb[0] = '\0';
            lang_normalize(tok, tl, norm, sizeof norm, 0);
            o = L == L_EN ? NULL : lang_lookup(L, lang_exact_table[L], norm, strlen(norm), 0);
            if (o)
                sense_add(out, &n, bw, o);
        }
    }
    al = alias_find(L, fold, fl);
    if (!al && !marked && !exact) {
        unsigned id = stem_other(L, fold, fl, 0);
        al = id ? &english_words[id - 1] : NULL;
    }
    if (al == bw)      /* found only as an alias: the homographs of the entry's */
        return;        /* own name are not senses of this word (avarie -> pana) */
    if (L == L_EN) {
        for (i = 0; IRREGULAR[i][0]; i++)
            if (strcmp(fold, IRREGULAR[i][0]) == 0) {
                b = lookup_exact(IRREGULAR[i][1], strlen(IRREGULAR[i][1]));
                if (b)
                    sense_add(out, &n, bw, b);
            }
    } else {
        const char *s = lang_word(bw, L);
        const char *const *ie;
        size_t kl = lang_normalize(s, strlen(s), kb, sizeof kb, 1);

        if (marked)
            nl = lang_normalize(s, strlen(s), norm, sizeof norm, 0);
        b = kl ? lang_lookup(L, lang_fold_table[L], kb, kl, 1) : NULL;
        while (b) {
            size_t e = (size_t)(b - english_words);
            int same = 1;

            if (marked) {
                s = lang_word(b, L);
                kl = lang_normalize(s, strlen(s), kb, sizeof kb, 0);
                same = kl == nl && memcmp(kb, norm, nl) == 0;
            }
            /* dau = give; "da" is also yes, but yes has no such form */
            if (same && !exact && (bw->part_of_speach & 3) == BASIC_WORD_VERB &&
                !(b->part_of_speach & BASIC_WORD_VERB))
                same = 0;
            if (same)
                sense_add(out, &n, bw, b);
            b = lang_next[L][e] ? &english_words[lang_next[L][e] - 1] : NULL;
        }
        ie = lang_irr_find(L, fold, fl);
        if (ie && (b = lang_lookup_any(L, ie[1])) != NULL)
            sense_add(out, &n, bw, b);
    }
    b = al;
    if (b && !sense_add(out, &n, bw, b))
        return;
    if (b && n == CURVE_ALT_MAX)           /* an alias is never crowded out */
        out[CURVE_ALT_MAX - 1] = (unsigned)(b - english_words) + 1;
}

/* ---------- function words per language, negation ---------- */

static int in_list(const char *const *l, const char *f)
{
    for (; *l; l++)
        if (**l == *f && strcmp(*l, f) == 0)
            return 1;
    return 0;
}

/* Function words that cannot go into the shared FN_WORDS list because they
 * are content words elsewhere (German "die" / English "die"). Folded. */
static const char *const FN_LANG[L_COUNT][48] = {
    /* en */ { "ll", "re", "ve", "don", "not", NULL },
    /* ro */ { "ul", "ului", "imi", "iti", "isi", "ati", "va", "ne", "le", NULL },
    /* fr */ { "c", "ai", "sur", NULL },
    /* de */ { "die", "den", "zum", "zur", "vom", "ins", "beim", "habe", "hat", "bin", NULL },
    /* es */ { "al", "nos", NULL },
    /* hu */ { "is", "de", "van", "vannak", "nekem", "hogy", NULL },
    /* sv */ { "och", "att", "det", "den", "de", "jag", "du", "vi", "ni", "han", "hon",
               "inte", "ar", "var", "en", "ett", "pa", "av", "till", "som", "med", "for",
               "om", "har", "kan", "min", "mitt", "mina", "mig", "dig", "sig", "i", NULL },
    /* tr */ { "ve", "bir", "bu", "o", "de", "da", "mi", "mu", "ile", "icin", "ben", "sen",
               "biz", "siz", "var", "yok", "degil", "ne", "ama", "ki", NULL },
    /* nl */ { "het", "een", "de", "en", "van", "ik", "je", "jij", "u", "we", "wij", "ze",
               "zij", "hij", "niet", "op", "te", "met", "voor", "aan", "er", "dat", "die",
               "dit", "deze", "is", "zijn", "ben", "heb", "hebt", "heeft", "naar", "om",
               "ook", "maar", "mijn", "uw", "bij", "uit", NULL },
    /* pt */ { "nao", "uma", "um", "os", "as", "o", "a", "do", "da", "dos", "das", "no",
               "na", "nos", "nas", "em", "com", "por", "para", "que", "e", "eu", "voce",
               "ele", "ela", "meu", "minha", "foi", "sao", "esta", "estou", "se", "ao",
               "pelo", "pela", "de", NULL },
    /* ar */ { "\xD9\x81\xD9\x8A", "\xD9\x85\xD9\x86", "\xD8\xB9\xD9\x84\xD9\x89",
               "\xD8\xB9\xD9\x86", "\xD9\x87\xD9\x88", "\xD9\x87\xD9\x8A",
               "\xD8\xA7\xD9\x86", "\xD9\x87\xD9\x84", "\xD9\x85\xD8\xA7",
               "\xD9\x84\xD8\xA7", "\xD9\x84\xD9\x85", "\xD9\x84\xD9\x86", NULL }
};

/* Words that negate the verb of their clause. NEG_POST languages put them
 * after the verb ("ich zahle nicht"). Folded. */
static const char *const NEG_VERB[L_COUNT][24] = {
    /* en */ { "not", "never", "cannot", "cant", "wont", "dont", "doesnt", "didnt", "isnt",
               "arent", "wasnt", "werent", "wouldnt", "couldnt", "shouldnt", "havent",
               "hasnt", NULL },
    /* ro */ { "nu", "nici", "n", "nam", "nai", "nau", "nar", NULL },
    /* fr */ { "ne", "n", "pas", "jamais", NULL },
    /* de */ { "nicht", "nie", "niemals", NULL },
    /* es */ { "no", "nunca", NULL },
    /* hu */ { "nem", "ne", "soha", NULL },
    /* sv */ { "inte", "aldrig", NULL },
    /* tr */ { "degil", "degilim", "degilsin", "degiliz", "degilsiniz", "degiller",
               "degildi", "degildim", "degilmis", "degildir", "degilse", NULL },
    /* nl */ { "niet", "nooit", NULL },
    /* pt */ { "nao", "nunca", NULL },
    /* ar */ { "\xD9\x84\xD8\xA7", "\xD9\x84\xD9\x85", "\xD9\x84\xD9\x86",
               "\xD9\x84\xD9\x8A\xD8\xB3", NULL }
};
/* Negative determiners: "I have no internet", "ich habe kein Internet". */
static const char *const NEG_DET[L_COUNT][8] = {
    { "no", NULL }, { "niciun", "nicio", NULL }, { "aucun", "aucune", NULL },
    { "kein", "keine", "keinen", "keinem", "keiner", NULL },
    { "ningun", "ninguna", NULL }, { NULL }, { "ingen", "inget", "inga", NULL },
    { NULL }, { "geen", NULL }, { "nenhum", "nenhuma", NULL }, { NULL }
};
/* Verbs that only carry another word: be, have, do, can, will ... (English
 * headwords, so the list serves every language). */
static const char *const AUX_HEAD[] = {
    "be", "am", "is", "are", "was", "were", "been", "have", "has", "had", "do",
    "did", "done", "may", "might", "can", "could", "will", "would", "shall",
    "should", "must", "let", NULL
};
/* "but": what follows starts afresh. */
static const char *const BUT_HEAD[] = { "but", "however", "\xC3\xAEns\xC4\x83", "ci", NULL };

static int entry_is_aux(const BasicWord *bw)
{
    return in_list(AUX_HEAD, bw->word);
}

static int is_function_text(const char *t);
static int is_keep_word(const char *t);

/* ---------- proper names (word_names.h) ---------- */

#define NAME_ID     0x40000000u  /* vector ids of names start here: no vector */
#define NAME_KEY    64
#define NAME_WORDS  4            /* longest name, in words                    */
#define NAME_OWN    16           /* first bit of the kinds added at run time   */
#define NAME_KINDS  32

typedef struct {
    unsigned char L, weak;
    unsigned      type;
    char         *key;           /* folded, words separated by one blank      */
    char         *canon;         /* the name to return                        */
    const char   *region;
} NameEnt;

static NameEnt *name_v;
static size_t   name_n, name_cap;
static char     name_kind[NAME_KINDS][32];  /* folded names of own kinds       */
static int      name_nkind;

typedef struct {
    const NameEnt *e;            /* first of n entries with the same key       */
    size_t         n, pick;      /* pick: the one written like this            */
    const char    *end;          /* end of the name in the text                */
    const char    *core;         /* the same without 'dan, -ul                 */
    unsigned       types;
    int            weak, words;  /* weak: 1 "~", 2 "^", 3 "!" (word_names.h)   */
    int            dict;         /* the dictionary has it as a name as well    */
    int            infl;         /* found without its case ending              */
} NameHit;

/* What the words before say about the next one. */
typedef struct {
    char     prev[NAME_KEY];
    unsigned last;               /* kinds of the name just before, 0 = none    */
    int      person;             /* tokens left in which a person is expected  */
    int      start;              /* 1 = at the start of a sentence             */
    const char *pend;            /* end of the previous token                  */
} NameTrk;

static int name_cmp(int L, const char *key, const NameEnt *e)
{
    return L != e->L ? L - e->L : strcmp(key, e->key);
}

/* One bit per hash of a key (and of the beginning "drobeta " of a longer one):
 * most words are no name, and one bit says so without searching the list. */
#define NAME_BITS 18
static unsigned char name_bit[1u << (NAME_BITS - 3)];

static unsigned name_hash(int L, const char *key, size_t n)
{
    unsigned h = hash_bytes(key, n) ^ ((unsigned)L * 0x9E3779B9u);

    h ^= h >> 15;
    h *= 0x85EBCA6Bu;
    return (h ^ (h >> 13)) & ((1u << NAME_BITS) - 1u);
}

static int name_maybe(int L, const char *key, size_t n)
{
    unsigned h = name_hash(L, key, n);

    return name_bit[h >> 3] >> (h & 7u) & 1;
}

static void name_mark(int L, const char *key)
{
    size_t i;

    for (i = 0; ; i++)
        if (!key[i] || key[i] == ' ') {
            size_t n = key[i] ? i + 1 : i;
            unsigned h = name_hash(L, key, n);

            name_bit[h >> 3] |= (unsigned char)(1u << (h & 7u));
            if (!key[i])
                break;
        }
}

static size_t name_lower(int L, const char *key)
{
    size_t lo = 0, hi = name_n;

    while (lo < hi) {
        size_t mid = (lo + hi) / 2;

        if (name_cmp(L, key, &name_v[mid]) > 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

/* Folded key of a name: hyphens and apostrophes read as blanks. */
static size_t name_key(const char *w, size_t len, char *out, size_t cap)
{
    const char *p = w, *end = w + len, *t;
    size_t tl, o = 0;

    while (next_token(&p, end, 0, &t, &tl)) {
        size_t k;

        if (o + 2 >= cap)
            return 0;
        if (o)
            out[o++] = ' ';
        k = lang_normalize(t, tl, out + o, cap - o, 1);
        if (!k)
            return 0;
        o += k;
    }
    if (o >= cap)
        return 0;
    out[o] = '\0';
    return o;
}

static int name_push(int L, unsigned type, const char *w, size_t len,
                     const char *region)
{
    const char *gt = memchr(w, '>', len);
    char key[NAME_KEY];
    NameEnt e;
    size_t i;

    memset(&e, 0, sizeof e);
    if (len > 1 && (w[0] == '~' || w[0] == '^' || w[0] == '!')) {
        e.weak = w[0] == '~' ? 1 : w[0] == '^' ? 2 : 3;
        w++;
        len--;
    }
    if (!name_key(w, gt ? (size_t)(gt - w) : len, key, sizeof key))
        return -1;
    if (name_n == name_cap) {
        size_t c = name_cap ? name_cap * 2 : 4096;
        NameEnt *v = realloc(name_v, c * sizeof *v);

        if (!v)
            return -1;
        name_v = v;
        name_cap = c;
    }
    e.L = (unsigned char)L;
    e.type = type;
    e.region = region;
    i = strlen(key) + 1;
    e.key = malloc(i);
    if (gt) {
        len -= (size_t)(gt + 1 - w);
        w = gt + 1;
    }
    e.canon = malloc(len + 1);
    if (!e.key || !e.canon) {
        free(e.key);
        free(e.canon);
        return -1;
    }
    memcpy(e.key, key, i);
    memcpy(e.canon, w, len);
    e.canon[len] = '\0';
    name_mark(L, e.key);
    name_v[name_n++] = e;
    return 0;
}

static int name_order(const void *a, const void *b)
{
    const NameEnt *x = a, *y = b;
    int c = name_cmp(x->L, x->key, y);

    if (!c)                                 /* towns first, see name_id_of() */
        c = (x->type < y->type) - (x->type > y->type);
    return c ? c : strcmp(x->canon, y->canon);
}

static void name_build(void)
{
    size_t i;

    if (name_n)
        return;
    for (i = 0; i < sizeof WORD_NAMES / sizeof *WORD_NAMES; i++) {
        const char *p = WORD_NAMES[i].names;

        while (*p) {
            size_t n = strcspn(p, "|");

            (void)name_push(WORD_NAMES[i].L, WORD_NAMES[i].type, p, n,
                            WORD_NAMES[i].region);
            p += n + (p[n] == '|');
        }
    }
    qsort(name_v, name_n, sizeof *name_v, name_order);
}

/* Bits of a kind written as in a template ("judet", "city"), 0 = unknown.
 * *person: 1 = a whole name, 2 = the surname, 3 = the first names. */
static unsigned name_type(const char *t, size_t len, int *person)
{
    static const struct { const char *w; unsigned type; } K[] = {
        {"judet", 2}, {"judetul", 2}, {"county", 2}, {"region", 2}, {"regiune", 2}, {"state", 2},
        {"departement", 2}, {"province", 2}, {"provincia", 2}, {"bundesland", 2}, {"kanton", 2},
        {"megye", 2}, {"lan", 2}, {"il", 2}, {"estado", 2}, {"distrito", 2}, {"provincie", 2},
        {"localitate", 4}, {"localitatea", 4}, {"oras", 4}, {"orasul", 4}, {"municipiu", 4},
        {"city", 4}, {"town", 4}, {"ville", 4}, {"stadt", 4}, {"ort", 4}, {"ciudad", 4},
        {"cidade", 4}, {"varos", 4}, {"stad", 4}, {"sehir", 4}, {"place", 6}, {"loc", 6},
        {"prenume", 1}, {"prenumele", 1}, {"first name", 1}, {"firstname", 1}, {"prenom", 1},
        {"vorname", 1}, {"keresztnev", 1}, {"fornamn", 1}, {"voornaam", 1}, {"on ad", 1},
        {"nombre de pila", 1}, {"nome proprio", 1},
        {"nume de familie", 0x201}, {"nume familie", 0x201}, {"familie", 0x201},
        {"surname", 0x201}, {"last name", 0x201}, {"lastname", 0x201}, {"nom de famille", 0x201},
        {"nachname", 0x201}, {"apellido", 0x201}, {"apellidos", 0x201}, {"sobrenome", 0x201},
        {"apelido", 0x201}, {"vezeteknev", 0x201}, {"efternamn", 0x201}, {"soyad", 0x201},
        {"soyadi", 0x201}, {"achternaam", 0x201},
        {"nume", 0x101}, {"numele", 0x101}, {"persoana", 0x101}, {"name", 0x101},
        {"person", 0x101}, {"nom", 0x101}, {"nombre", 0x101}, {"nev", 0x101}, {"namn", 0x101},
        {"isim", 0x101}, {"ad", 0x101}, {"naam", 0x101}, {"nome", 0x101}
    };
    char f[NAME_KEY], *u;
    size_t i;

    *person = 0;
    {
        char tmp[NAME_KEY];

        if (len >= sizeof tmp)
            return 0;
        memcpy(tmp, t, len);
        tmp[len] = '\0';
        for (u = tmp; *u; u++)
            if (*u == '_')
                *u = ' ';
        if (!name_key(tmp, len, f, sizeof f))
            return 0;
    }
    for (i = 0; i < (size_t)name_nkind; i++)
        if (strcmp(name_kind[i], f) == 0)
            return (unsigned)NAME_OWN << i;
    for (i = 0; i < sizeof K / sizeof *K; i++)
        if (strcmp(K[i].w, f) == 0) {
            *person = K[i].type & 0x100 ? 1 : K[i].type & 0x200 ? 2 : K[i].type == 1 ? 3 : 0;
            return K[i].type & 0xFFu;
        }
    return 0;
}

int phrase_name_add(const char *type, const char *name, const char *lang)
{
    unsigned t;
    int person, rc = -1;
    Lang L;
    size_t n;

    if (!type || !name || !*type || !(n = strlen(name)) || strchr(name, '|'))
        return -1;
    pc_init();
    L = lang && *lang ? resolve_lang(name, lang) : L_EN;
    if (*type == '@')
        type++;
    pc_lock();
    t = name_type(type, strlen(type), &person);
    if (!t && name_nkind < NAME_KINDS - 4 - 1) {
        char f[NAME_KEY];
        size_t k = name_key(type, strlen(type), f, sizeof f), i;

        for (i = 0; i < k; i++)
            if (f[i] == '_')
                f[i] = ' ';
        if (k && k < sizeof name_kind[0]) {
            memcpy(name_kind[name_nkind], f, k + 1);
            t = (unsigned)NAME_OWN << name_nkind++;
        }
    }
    if (t) {
        size_t at = name_n;

        rc = name_push(L, t, name, n, NULL);
        if (rc == 0) {                      /* keep the order */
            NameEnt e = name_v[at];

            while (at > 0 && name_order(&e, &name_v[at - 1]) < 0) {
                name_v[at] = name_v[at - 1];
                at--;
            }
            name_v[at] = e;
        }
    }
    pc_unlock();
    return rc;
}

/* The entries with this key, in the base form or with a case ending. */
static const NameEnt *name_find(Lang L, const char *key, size_t *n)
{
    /* ending, what it stands for; tried when the word as it is is no name */
    static const struct { unsigned char L; const char *s, *r; } END[] = {
        {L_RO, "iului", "i"}, {L_RO, "ului", ""}, {L_RO, "ului", "u"}, {L_RO, "iul", "i"},
        {L_RO, "ul", ""}, {L_RO, "ei", "a"}, {L_RO, "ei", "ea"}, {L_RO, "iei", "ia"},
        {L_RO, "lui", ""},
        {L_EN, "s", ""}, {L_DE, "s", ""}, {L_SV, "s", ""}, {L_NL, "s", ""},
        {L_HU, "ban", ""}, {L_HU, "ben", ""}, {L_HU, "bol", ""}, {L_HU, "ba", ""}, {L_HU, "be", ""},
        {L_HU, "on", ""}, {L_HU, "en", ""}, {L_HU, "nak", ""}, {L_HU, "nek", ""}, {L_HU, "ra", ""},
        {L_HU, "re", ""}, {L_HU, "rol", ""}, {L_HU, "tol", ""}, {L_HU, "val", ""}, {L_HU, "vel", ""},
        {L_HU, "ott", ""}, {L_HU, "ett", ""}, {L_HU, "hoz", ""}, {L_HU, "hez", ""}, {L_HU, "i", ""},
        {L_HU, "n", ""}, {L_HU, "t", ""}, {L_HU, "ot", ""}, {L_HU, "et", ""},
        {L_TR, "dan", ""}, {L_TR, "den", ""}, {L_TR, "tan", ""}, {L_TR, "ten", ""}, {L_TR, "da", ""},
        {L_TR, "de", ""}, {L_TR, "ta", ""}, {L_TR, "te", ""}, {L_TR, "ya", ""}, {L_TR, "ye", ""},
        {L_TR, "nin", ""}, {L_TR, "nun", ""}, {L_TR, "in", ""}, {L_TR, "un", ""}, {L_TR, "li", ""},
        {L_TR, "lu", ""}, {L_TR, "a", ""}, {L_TR, "e", ""}, {L_TR, "yi", ""}, {L_TR, "i", ""}
    };
    size_t len = strlen(key), i = name_maybe(L, key, len) ? name_lower(L, key) : name_n, k;
    char b[NAME_KEY];

    if (i < name_n && name_cmp(L, key, &name_v[i]) == 0) {
        for (k = i; k < name_n && name_cmp(L, key, &name_v[k]) == 0; k++)
            ;
        *n = k - i;
        return &name_v[i];
    }
    for (k = 0; k < sizeof END / sizeof *END; k++) {
        size_t sl, rl;

        if (END[k].L != L)
            continue;
        sl = strlen(END[k].s);
        rl = strlen(END[k].r);
        if (len < sl + 3 || strcmp(key + len - sl, END[k].s) != 0 ||
            len - sl + rl >= sizeof b)
            continue;
        memcpy(b, key, len - sl);
        memcpy(b + len - sl, END[k].r, rl + 1);
        if (!name_maybe(L, b, len - sl + rl))
            continue;
        i = name_lower(L, b);
        if (i < name_n && name_cmp(L, b, &name_v[i]) == 0 && strlen(b) >= 3) {
            size_t j;

            for (j = i; j < name_n && name_cmp(L, b, &name_v[j]) == 0; j++)
                ;
            *n = j - i;
            return &name_v[i];
        }
    }
    if (L == L_AR) {                        /* wa-, bi-, li- in front */
        static const char *const PRE[] = { "\xD9\x88", "\xD8\xA8", "\xD9\x84" };

        for (k = 0; k < 3; k++)
            if (len > 6 && memcmp(key, PRE[k], 2) == 0) {
                i = name_lower(L, key + 2);
                if (i < name_n && name_cmp(L, key + 2, &name_v[i]) == 0) {
                    size_t j;

                    for (j = i; j < name_n && name_cmp(L, key + 2, &name_v[j]) == 0; j++)
                        ;
                    *n = j - i;
                    return &name_v[i];
                }
            }
    }
    return NULL;
}

/* The longest name that starts at the token tok. */
static int name_at(Lang L, const char *tok, const char *end, NameHit *h)
{
    const char *p = tok, *t, *stop[NAME_WORDS];
    char key[NAME_KEY];
    size_t tl, o = 0, at[NAME_WORDS];
    int n = 0;

    memset(h, 0, sizeof *h);
    while (n < NAME_WORDS && next_token(&p, end, 0, &t, &tl)) {
        size_t k;

        if (n && (t - stop[n - 1] > 3 || (*stop[n - 1] != ' ' && *stop[n - 1] != '-' &&
                                          *stop[n - 1] != '\'' &&
                                          (unsigned char)*stop[n - 1] != 0xE2)))
            break;
        if (n) {
            size_t i;

            if (o + 2 >= sizeof key)
                break;
            key[o++] = ' ';                 /* does any name go on here? */
            key[o] = '\0';
            i = name_maybe(L, key, o) ? name_lower(L, key) : name_n;
            if (i >= name_n || name_v[i].L != L || strncmp(name_v[i].key, key, o) != 0) {
                key[--o] = '\0';
                break;
            }
        }
        k = lang_normalize(t, tl, key + o, sizeof key - o, 1);
        if (!k || o + k >= sizeof key)
            break;
        o += k;
        key[o] = '\0';
        at[n] = o;
        stop[n++] = t + tl;
    }
    while (n > 0) {
        size_t cnt = 0, i;
        const NameEnt *e;

        key[at[n - 1]] = '\0';
        e = name_find(L, key, &cnt);
        if (e) {
            h->e = e;
            h->n = cnt;
            h->infl = strcmp(key, e->key) != 0;
            h->end = h->core = stop[n - 1];
            h->words = n;
            for (i = 0; i < cnt; i++) {
                h->types |= e[i].type;
                if (e[i].weak && h->weak != 1)
                    h->weak = e[i].weak;
            }
            /* Ankara'dan, Cluj-ul */
            if (((L == L_TR && (*h->end == '\'' || (unsigned char)*h->end == 0xE2)) ||
                 (L == L_RO && *h->end == '-')) && h->end < end) {
                const char *q = h->end;

                if (next_token(&q, end, 0, &t, &tl) && t - h->end <= 3 && tl <= 5 &&
                    (L == L_TR || (t[0] == 'u' && t[1] == 'l')))
                    h->end = t + tl;
            }
            return 1;
        }
        n--;
    }
    return 0;
}

static int name_upper(const char *p, const char *end)
{
    int l;
    unsigned cp = utf8_decode(p, (size_t)(end - p), &l);

    return (cp >= 'A' && cp <= 'Z') || (cp >= 0xC0 && cp <= 0xDE && cp != 0xD7) ||
           (cp >= 0x100 && cp < 0x138 && !(cp & 1)) || (cp >= 0x139 && cp < 0x149 && (cp & 1)) ||
           (cp >= 0x14A && cp < 0x178 && !(cp & 1)) || cp == 0x178 ||
           (cp >= 0x179 && cp < 0x17F && (cp & 1)) || (cp >= 0x218 && cp < 0x21C && !(cp & 1));
}

static const char *const NAME_REGION_WORD[] = {
    "judetul", "judet", "judetului", "jud", "county", "state", "region", "regiunea",
    "departement", "province", "bundesland", "provincia", "comunidad", "lan", "ili",
    "provincie", "distrito", "estado", "\xD9\x85\xD8\xAD\xD8\xA7\xD9\x81\xD8\xB8\xD8\xA9", NULL };
static const char *const NAME_CITY_WORD[] = {
    "orasul", "oras", "orasului", "municipiul", "localitatea", "comuna", "satul", "statiunea",
    "city", "town", "ville", "stadt", "ciudad", "staden", "sehri", "stad", "cidade",
    "\xD9\x85\xD8\xAF\xD9\x8A\xD9\x86\xD8\xA9", NULL };
static const char *const NAME_PREP[L_COUNT][10] = {        /* before a place */
    { "from", "to", "near", "in", "at", NULL },
    { "din", "in", "la", "spre", "langa", "catre", "prin", NULL },
    { "a", "de", "en", "vers", NULL }, { "in", "aus", "nach", "bei", "von", NULL },
    { "en", "de", "a", "desde", NULL }, { NULL }, { "i", "fran", "till", NULL }, { NULL },
    { "in", "uit", "naar", "te", "van", NULL }, { "em", "de", "no", "na", "do", "da", "para", NULL },
    { "\xD9\x81\xD9\x8A", "\xD9\x85\xD9\x86", "\xD8\xA5\xD9\x84\xD9\x89", "\xD8\xA7\xD9\x84\xD9\x89", NULL }
};
static const char *const NAME_PERSON_WORD[] = {
    "numesc", "numeste", "numesti", "cheama", "domnul", "doamna", "domnisoara", "dl", "dna",
    "prenumele", "prenume", "nume", "numele", "name", "mr", "mrs", "ms", "mister", "called",
    "appelle", "nom", "prenom", "monsieur", "madame", "heisse", "herr", "frau", "vorname",
    "llamo", "llama", "nombre", "senor", "senora", "hivnak", "nevem", "neve", "heter", "namn",
    "adim", "ismim", "adi", "bey", "heet", "naam", "meneer", "mevrouw", "chamo", "nome",
    "senhor", "senhora", "\xD8\xA7\xD8\xB3\xD9\x85\xD9\x8A", "\xD8\xA7\xD8\xB3\xD9\x85", NULL };

/* 1 when what stands here is a name; *h describes it. Names that are also
 * common words (Alba = white, Soare = sun) need a hint in front of them or a
 * capital letter inside the sentence. Advances *t over the token either way. */
static int name_here(Lang L, NameTrk *t, const char *text, const char *tok, size_t tl,
                     const char *end, NameHit *h)
{
    char f[NAME_KEY];
    const char *g;
    int ok = 0;

    t->start = t->pend == NULL;
    for (g = t->pend ? t->pend : text; g < tok; g++)
        if (strchr(".!?\n:", *g)) {
            t->start = 1;
            t->last = 0;
            t->person = *g == ':' ? t->person : 0;
            t->prev[0] = '\0';
        } else if (*g == ',' || *g == ';') {
            t->last = 0;
            t->prev[0] = '\0';
        }
    if (name_n && name_at(L, tok, end, h) && h->types != NAME_LAST) {
        int q = 0, cap = !t->start && L != L_DE && name_upper(tok, end) , place, strong, person;
        const BasicWord *bw = NULL;

        char a[NAME_KEY], b[NAME_KEY], k[NAME_KEY];

        if (h->words == 1)
            bw = find_word_lang(L, tok, (size_t)(h->core - tok), &q);
        h->dict = bw && bw->word[0] >= 'A' && bw->word[0] <= 'Z' && bw->word[1];
        q = bw && !h->dict && q == (L == L_EN ? 1 : 2);
        /* function words (pt "para" is not Para), and Arabic names, most of
         * which are words */
        if (h->weak == 3)
            h->weak = q = 0;
        else if (bw && !h->weak && !h->dict &&
            (L == L_AR || entry_is_stopword(bw) || (h->infl && h->words == 1)))
            h->weak = 2;
        strong = in_list(NAME_REGION_WORD, t->prev) || in_list(NAME_CITY_WORD, t->prev);
        place = (h->types & (NAME_REGION | NAME_CITY)) &&
                (strong || (h->weak != 1 && in_list(NAME_PREP[L], t->prev)));
        person = (h->types & NAME_FIRST) && (t->person > 0 || (t->last & NAME_FIRST));
        if (L == L_TR && !h->weak && (h->types & (NAME_REGION | NAME_CITY)) &&
            h->end > h->core)
            place = 1;                             /* Ankara'dan */
        ok = (h->types & ~(NAME_OWN - 1u)) ||      /* the caller's own */
             cap || place || person || (!h->weak && !q);
        /* The accents that are written must be those of the name: "carei" is
         * Carei, "cărei" is not; "Constanța" with them is not "constantă". */
        if (h->words == 1 && lang_normalize(tok, (size_t)(h->core - tok), a, sizeof a, 0) &&
            name_key(tok, (size_t)(h->core - tok), k, sizeof k) && strcmp(a, k) != 0) {
            size_t n, c;
            int same = -1;                         /* -1 = nothing to compare */

            for (n = 0; n < h->n && same != 1; n++) {
                if (!name_key(h->e[n].canon, strlen(h->e[n].canon), k, sizeof k) ||
                    strcmp(k, h->e->key) != 0 ||
                    !lang_normalize(h->e[n].canon, strlen(h->e[n].canon), b, sizeof b, 0))
                    continue;
                for (c = 0; a[c] && a[c] == b[c]; c++)
                    ;
                same = h->infl ? c + 2 >= strlen(b) : strcmp(a, b) == 0;
                if (same)
                    h->pick = n;                   /* Vasilică, not Vasilica */
            }
            if (same == 0)
                ok = 0;
            else if (same == 1 && !h->infl && !h->weak && bw &&
                     lang_normalize(lang_word(bw, L), strlen(lang_word(bw, L)), b, sizeof b, 0) &&
                     strcmp(a, b) != 0)
                ok = 1;
        }
    }
    if (ok) {
        t->last = h->types;
        t->pend = h->end;
        t->prev[0] = '\0';
        if (t->person > 0)
            t->person--;
        return 1;
    }
    if (!lang_normalize(tok, tl, f, sizeof f, 1))
        f[0] = '\0';
    memcpy(t->prev, f, sizeof f);
    t->last = 0;
    t->pend = tok + tl;
    if (in_list(NAME_PERSON_WORD, f))
        t->person = 3;
    else if (t->person > 0)
        t->person--;
    return 0;
}

/* The same id for every way to write a name. */
static unsigned name_id_of(const NameHit *h, char *key, size_t cap)
{
    if (!name_key(h->e->canon, strlen(h->e->canon), key, cap))
        return NAME_ID;
    return NAME_ID | (hash_bytes(key, strlen(key)) & 0x3FFFFFFFu);
}

/* Control points collected from a phrase. word[k] is a malloc'd copy of the
 * word(s) of the phrase that produced point k (as written in the phrase). */
typedef struct {
    Point         *pts;
    double        *w;
    unsigned char *dom;
    unsigned char *kind;     /* CURVE_KIND_* of every point */
    unsigned char *pos;      /* CURVE_POS_* bits of every point */
    unsigned int  *eid;      /* vector id of every point (see Curve.eid) */
    unsigned int  *alt;      /* CURVE_ALT_MAX other senses per point     */
    unsigned char *flag;     /* CURVE_FLAG_* of every point              */
    char         **word;
    size_t         n, cap, known;
    int            err;
    Lang           L;
    /* negation tracking (see track_negation) */
    const char    *prev_end; /* end of the previous token                */
    size_t         clause0;  /* first point of the current clause        */
    int            pend;     /* a negator waits for its verb: tokens left */
    int            aux;      /* CURVE_FLAG_AUXPOS / AUXNEG for the next   */
                             /* content word, 0 = none                   */
    int            clause_neg;
    NameTrk        nt;       /* names: what came before                  */
    int            heard;    /* PHRASE_HEARD                             */
    int            cue;      /* what the previous token asks for: CUE_*  */
} Ctrl;

static void ctrl_free(Ctrl *c)
{
    size_t k;

    if (c->word)
        for (k = 0; k < c->n; k++)
            free(c->word[k]);
    free(c->pts);
    free(c->w);
    free(c->dom);
    free(c->kind);
    free(c->pos);
    free(c->eid);
    free(c->alt);
    free(c->flag);
    free(c->word);
    memset(c, 0, sizeof *c);
}

static int ctrl_init(Ctrl *c, size_t cap)
{
    memset(c, 0, sizeof *c);
    c->cap = cap;
    c->pts = malloc(cap * sizeof *c->pts);
    c->w = malloc(cap * sizeof *c->w);
    c->dom = malloc(cap * sizeof *c->dom);
    c->kind = malloc(cap * sizeof *c->kind);
    c->pos = malloc(cap * sizeof *c->pos);
    c->eid = malloc(cap * sizeof *c->eid);
    c->alt = malloc(cap * CURVE_ALT_MAX * sizeof *c->alt);
    c->flag = malloc(cap * sizeof *c->flag);
    c->word = calloc(cap, sizeof *c->word);
    if (!c->pts || !c->w || !c->dom || !c->kind || !c->pos || !c->eid ||
        !c->alt || !c->flag || !c->word) {
        ctrl_free(c);
        return -1;
    }
    return 0;
}

/* Kind of a dictionary entry, same priority as the weights: noun > verb > rest. */
static unsigned char word_kind(const BasicWord *bw)
{
    if (bw->part_of_speach & BASIC_WORD_NOUN)
        return CURVE_KIND_NOUN;
    if (bw->part_of_speach & BASIC_WORD_VERB)
        return CURVE_KIND_VERB;
    return CURVE_KIND_OTHER;
}

/* Turkish, where the verb comes last and carries the negation itself:
 * returns 1 = this word is negated, 0 = it is not. `next` is the text after
 * the word (the phrase is zero terminated). */
static int tr_word_negated(const char *f, const char *next)
{
    static const char *const NEED[] = { "gerek", "laz", "\xC5\x9F" "art", "sart",
                                        "i\xC3\xA7in", "icin", "iste", "m\xC3\xBCmk", NULL };
    size_t len = strlen(f), i;
    int k;

    if (lang_lookup(L_TR, lang_fold_table[L_TR], f, len, 1))
        return 0;                          /* an entry of its own: yemez */
    k = tr_negated(f, len, NULL);
    if (k == 3)
        return *next == '!';
    if (k == 2) {
        while (*next == ' ' || *next == '\t')
            next++;
        for (i = 0; NEED[i]; i++)
            if (strncmp(next, NEED[i], strlen(NEED[i])) == 0)
                return 0;
    }
    return k != 0;
}

/* Polarity of a Turkish token. Helper words follow what they carry ("iptal
 * etme-yin", "internetim yok", "mutlu degilim"), so the last content word
 * before them in the clause gets the flag. */
static int track_negation_tr(Ctrl *c, const char *f, const char *next,
                             const BasicWord *bw, int fl)
{
    static const char *const THERE[] = { "var", "vardi", "vardir", "varmis", NULL };
    static const char *const NOT_THERE[] = { "yok", "yoktu", "yoktur", "yokmus", NULL };
    int degil = in_list(NEG_VERB[L_TR], f), none = in_list(NOT_THERE, f);
    int there = in_list(THERE, f);
    int isaux = bw && !degil && !none && !there &&
                ((entry_is_stopword(bw), entry_stop[bw - english_words] & 4) ||
                 strncmp(f, "gerek", 5) == 0 || strncmp(f, "lazim", 5) == 0);
    int neg = degil || none || (!there && tr_word_negated(f, next));
    size_t k, l;

    if (degil || none || there)
        fl |= CURVE_FLAG_FUNCTION | CURVE_FLAG_KEEP;
    if (degil || none || there || isaux) {
        for (k = c->n; k > c->clause0; k--) {
            const BasicWord *pb = c->eid[k - 1] && c->eid[k - 1] <= ENGLISH_WORD_COUNT
                                  ? &english_words[c->eid[k - 1] - 1] : NULL;

            if ((c->flag[k - 1] & (CURVE_FLAG_AUX | CURVE_FLAG_FUNCTION)) ||
                (pb && entry_is_stopword(pb)))
                continue;
            c->flag[k - 1] = (unsigned char)((c->flag[k - 1] & ~CURVE_FLAG_AUXPOS) |
                              (neg || (c->flag[k - 1] & CURVE_FLAG_AUXNEG)
                               ? CURVE_FLAG_AUXNEG : CURVE_FLAG_AUXPOS));
            if (degil && (c->pos[k - 1] & CURVE_POS_VERB))
                c->flag[k - 1] |= CURVE_FLAG_NEG;
            return fl | (isaux ? CURVE_FLAG_AUX : 0);
        }
        return isaux && neg ? fl | CURVE_FLAG_NEG : fl;    /* "etmedi" alone */
    }
    if (neg)
        return fl | CURVE_FLAG_NEG;
    /* the copula on a word that is no verb: mutluyum = I am happy; after a
     * consonant only on adjectives (musaitim), else it is "my" (evim) */
    l = strlen(f);
    if (bw && l > 5 && !in_list(NEG_VERB[L_TR], f) &&
        !lang_lookup(L_TR, lang_fold_table[L_TR], f, l, 1)) {
        const char *e = f + l - 2;
        int per = strcmp(e, "im") == 0 || strcmp(e, "um") == 0 ||
                  strcmp(e, "iz") == 0 || strcmp(e, "uz") == 0;
        int y = per && f[l - 3] == 'y' && tr_is_vowel(f[l - 4]);

        if ((y && !(bw->part_of_speach & BASIC_WORD_VERB)) ||
            (y && l > 7 && f[l - 5] == 'd') ||                 /* evdeyim */
            (per && !y && !(bw->part_of_speach & (BASIC_WORD_VERB | BASIC_WORD_NOUN))))
            fl |= CURVE_FLAG_AUXPOS;
    }
    return fl;
}

/* Follows the negation of the phrase, token by token (also the tokens that
 * POLY_SKIP_STOPWORDS drops), and returns the CURVE_FLAG_* bits of this one.
 *
 * A negator applies to the verb of its clause only ("nu vreau robot" negates
 * the wanting, not the robot). An auxiliary (have, be, can ...) passes its
 * polarity on to the word it carries, so that "nu am internet" and "am
 * internet" differ on "internet" while "probleme cu internetul", which has no
 * verb, agrees with both. Clauses end at punctuation and at "but". */
static int track_negation(Ctrl *c, const char *txt, size_t tl,
                          const BasicWord *bw)
{
    static const unsigned char POST[L_COUNT] = { 0, 0, 1, 1, 0, 0, 1, 1, 1, 0, 0 };
    char f[64];
    const char *g;
    size_t k;
    int fl = 0, neg, isaux, content;

    if (!lang_normalize(txt, tl, f, sizeof f, 1))
        f[0] = '\0';
    for (g = c->prev_end; g && g < txt; g++)
        if (strchr(".,;:!?\n()", *g) ||
            ((unsigned char)g[0] == 0xD8 && txt - g > 1 &&
             ((unsigned char)g[1] == 0x8C || (unsigned char)g[1] == 0x9F)))
            break;
    if (!c->prev_end || g < txt || (bw && in_list(BUT_HEAD, bw->word))) {
        c->clause0 = c->n;
        c->pend = c->aux = c->clause_neg = 0;
    }
    neg = in_list(NEG_VERB[c->L], f);
    if (c->L == L_EN && tl == 1 && f[0] == 't' && c->prev_end && txt > c->prev_end &&
        (txt[-1] == '\'' || (txt - c->prev_end >= 3 &&
                            memcmp(txt - 3, "\xE2\x80\x99", 3) == 0)))
        neg = 1;                                     /* don't, can't */
    c->prev_end = txt + tl;

    if (is_function_text(f) || in_list(FN_LANG[c->L], f))
        fl |= CURVE_FLAG_FUNCTION;
    if (neg || is_keep_word(f))
        fl |= CURVE_FLAG_KEEP;
    if (bw && c->L != L_EN && entry_is_stopword(bw) &&
        alias_find(c->L, f, strlen(f)) == bw)    /* hogy = that, keine = no */
        fl |= CURVE_FLAG_FUNCTION | (is_keep_word(bw->word) ? CURVE_FLAG_KEEP : 0);
    if (c->L == L_TR)
        return track_negation_tr(c, f, txt + tl, bw, fl);
    if (neg) {
        int carried = 0;

        if (c->clause_neg && POST[c->L])
            return fl;                               /* ne ... pas */
        c->clause_neg = 1;
        if (c->aux) {                                /* do not X */
            c->aux = CURVE_FLAG_AUXNEG;
            carried = 1;
        }
        if (POST[c->L]) {
            for (k = c->clause0; k < c->n; k++)
                if (c->flag[k] & CURVE_FLAG_AUXPOS) {
                    c->flag[k] = (unsigned char)((c->flag[k] & ~CURVE_FLAG_AUXPOS) |
                                                 CURVE_FLAG_AUXNEG);
                    carried = 1;
                }
            for (k = c->clause0; k < c->n && !carried; k++)
                if (((c->pos[k] & CURVE_POS_VERB) ||
                     (c->dom[k] == DOMAIN_UNKNOWN && k > c->clause0)) &&
                    !(c->flag[k] & (CURVE_FLAG_AUX | CURVE_FLAG_FUNCTION))) {
                    c->flag[k] |= CURVE_FLAG_NEG;
                    return fl;
                }
            if (carried && !c->aux)
                return fl;
        }
        c->pend = 4;
        return fl;
    }
    if (in_list(NEG_DET[c->L], f)) {
        if (c->aux)
            c->aux = CURVE_FLAG_AUXNEG;
        return fl;
    }
    isaux = bw && (entry_stop[bw - english_words] & 4);
    if (isaux) {
        fl |= CURVE_FLAG_AUX;
        c->aux = c->pend ? CURVE_FLAG_AUXNEG : CURVE_FLAG_AUXPOS;
        if (c->pend)
            fl |= CURVE_FLAG_NEG;
        c->pend = 0;
        return fl;
    }
    content = !(fl & CURVE_FLAG_FUNCTION) && !(bw && entry_is_stopword(bw));
    if (content) {
        fl |= c->aux;
        c->aux = 0;
        if (c->pend) {
            if (!bw || (bw->part_of_speach & BASIC_WORD_VERB)) {
                fl |= CURVE_FLAG_NEG;
                c->pend = 0;
            } else {
                c->pend--;
            }
        }
    }
    return fl;
}

/* ---------- the sense a word has in its phrase ---------- */
/*
 * Two steps. The word before says what part of speech comes next ("a venit" =
 * has come, "un venit" = an income, "o problema mare" = big, "la mare" = the
 * sea): sense_by_grammar(), Romanian and English. Then, in every language,
 * the senses that are left are compared with the other words of the phrase:
 * senses_by_topic().
 */
enum { CUE_NONE, CUE_VERB, CUE_PART, CUE_NOUN, CUE_ADJ };

#ifndef CTX_PRIOR
#define CTX_PRIOR   0.06    /* head start of the usual sense                 */
#endif
#ifndef CTX_DROP
#define CTX_DROP    0.14    /* a sense this far behind the best one is dropped */
#endif
#ifndef CTX_MIN
#define CTX_MIN     0.30    /* the phrase must say this much about the topic */
#endif

static int cue_after(Lang L, const char *f, int cue, const BasicWord *bw, int fn)
{
    static const char *const RO_PART[] = { "a", "am", "ai", "au", "ati", "as", "ar",
        "fost", NULL };
    static const char *const RO_VERB[] = { "sa", "va", "vor", "voi", "vom", "veti", "se",
        "imi", "iti", "isi", "ma", "te", "nu", "eu", "noi", "ei", "ele", "cine", NULL };
    static const char *const RO_NOUN[] = { "un", "la", "pe", "din", "cu", "pentru",
        "fara", "acest", "aceasta", "aceste", "acesti", "niste", "orice", "fiecare",
        "prin", "spre", "despre", "langa", "alt", "alta", "in", "sub", "unui", "unei",
        "doi", "doua", "trei", NULL };
    static const char *const RO_BE[] = { "este", "e", "era", "esti", "foarte", "prea",
        "destul", "cea", "cel", NULL };
    static const char *const RO_THROUGH[] = { "mai", "tot", "si", "cam", "inca", NULL };
    static const char *const EN_VERB[] = { "to", "will", "can", "cannot", "could",
        "would", "should", "must", "not", "i", "you", "we", "they", "he", "she", "it",
        "please", "who", "ll", NULL };
    static const char *const EN_NOUN[] = { "the", "a", "an", "my", "your", "his", "our",
        "their", "this", "these", "those", "of", "on", "in", "with", "for", "at", NULL };
    static const char *const EN_THROUGH[] = { "also", "just", "still", "always", "never", NULL };
    size_t n = strlen(f);

    if (L == L_RO) {
        if (in_list(RO_THROUGH, f))
            return cue;
        if (in_list(RO_PART, f))
            return CUE_PART;
        if (n > 2 && n < 8) {                          /* m-a, s-au, ne-am, l-ati */
            const char *h = strchr(f, '-');

            if (h && in_list(RO_PART, h + 1))
                return CUE_PART;
        }
        if (in_list(RO_VERB, f))
            return CUE_VERB;
        if (in_list(RO_NOUN, f))
            return CUE_NOUN;
        if (in_list(RO_BE, f))
            return CUE_ADJ;
        /* an adjective follows its noun: "problema mare" */
        if (bw && !fn && (bw->part_of_speach & 3) == BASIC_WORD_NOUN)
            return CUE_ADJ;
    } else if (L == L_EN) {
        if (in_list(EN_THROUGH, f))
            return cue;
        if (in_list(EN_VERB, f))
            return CUE_VERB;
        if (in_list(EN_NOUN, f))
            return CUE_NOUN;
    }
    return CUE_NONE;
}

static int sense_fits(const BasicWord *b, int cue)
{
    int pos = b->part_of_speach & (BASIC_WORD_NOUN | BASIC_WORD_VERB);

    if (cue == CUE_ADJ)
        return pos == 0;
    return (pos & (cue == CUE_NOUN ? BASIC_WORD_NOUN : BASIC_WORD_VERB)) != 0;
}

/* The entry the word stands for after `cue`; the senses in alt[] that do not
 * fit are removed. bw itself when nothing fits better. */
static const BasicWord *sense_by_grammar(Lang L, const char *f, const char *w,
                                         size_t wl, const BasicWord *bw, int cue,
                                         unsigned alt[CURVE_ALT_MAX])
{
    size_t n = strlen(f), i, k;
    const BasicWord *b = NULL;

    if (L == L_RO) {
        if (n > 4 && (strcmp(f + n - 2, "ul") == 0 || strcmp(f + n - 3, "lui") == 0 ||
                      strcmp(f + n - 3, "lor") == 0))
            cue = CUE_NOUN;                           /* venitul = the income */
        else if (cue == CUE_PART && (n < 3 || (f[n - 1] != 't' && f[n - 1] != 's')))
            cue = CUE_NONE;                           /* am rate = I have ... */
    } else if (cue == CUE_PART) {
        cue = CUE_VERB;
    }
    if (cue == CUE_NONE)
        return bw;
    if (cue == CUE_VERB && (bw->part_of_speach & BASIC_WORD_NOUN)) {
        /* "I will book", "cer o amanare": the verb reading of a noun */
        const BasicWord *first;
        unsigned r[CURVE_ALT_MAX];
        size_t nr = read_find(L, f, w, wl, r, CURVE_ALT_MAX, &first);

        for (i = 0; i < nr && !b && first != bw; i++)
            if (sense_fits(&english_words[r[i] - 1], cue))
                b = &english_words[r[i] - 1];
    }
    if (!b && !sense_fits(bw, cue)) {
        for (i = 0; i < CURVE_ALT_MAX && alt[i] && !b; i++)
            if (sense_fits(&english_words[alt[i] - 1], cue))
                b = &english_words[alt[i] - 1];
        if (!b && L == L_RO && (cue == CUE_PART || cue == CUE_VERB)) {
            /* trecut = past; as a form of a trece = pass */
            b = lang_stem_lookup(L, f, n);
            if (b && (!sense_fits(b, cue) || entry_is_stopword(b)))
                b = NULL;
        }
        if (!b)
            return bw;
    }
    for (i = k = 0; i < CURVE_ALT_MAX; i++) {          /* keep what fits */
        unsigned a = alt[i];

        if (a && sense_fits(&english_words[a - 1], cue) &&
            (!b || a != (unsigned)(b - english_words) + 1))
            alt[k++] = a;
    }
    while (k < CURVE_ALT_MAX)
        alt[k++] = 0;
    return b ? b : bw;
}

/* 1 when the word opens its clause and an object follows (Romanian leaves the
 * subject out): "cer o amanare" = I ask for ..., not the sky. */
static int verb_opens(const Ctrl *c, const char *txt, size_t tl)
{
    static const char *const OBJ[] = { " o ", " un ", " niste ", " sa ", " s\xC4\x83 ",
                                       " ca ", " c\xC4\x83 ", " doar ", NULL };
    const char *g = txt + tl;
    size_t i;

    if (c->prev_end) {
        const char *q;

        for (q = c->prev_end; q < txt && !strchr(".,;:!?\n", *q); q++)
            ;
        if (q == txt)
            return 0;
    }
    for (i = 0; OBJ[i]; i++)
        if (strncmp(g, OBJ[i], strlen(OBJ[i])) == 0)
            return 1;
    return 0;
}

static void senses_by_topic(Ctrl *c);

/* Appends the point of dictionary entry `bw`; txt/tl is the word as written
 * in the phrase. A NULL `bw` is a word that is not in the dictionary: it
 * becomes the virtual point (CURVE_UNKNOWN_X, CURVE_UNKNOWN_Y) in the middle
 * of the plane, with the standard weight and no domain; when the vocabulary
 * has a vector for it, that vector id is kept with the point. c->known counts
 * the dictionary and vocabulary words actually used. */
static void push_point(Ctrl *c, const char *txt, size_t tl,
                       const BasicWord *bw, int exact, int skip_stop)
{
    Point pt;
    double wt;
    unsigned char dm, kd, pm;
    unsigned int ei = 0;
    char *ws;
    int fg;
    unsigned alt[CURVE_ALT_MAX] = { 0 };
    char f[64];

    if (c->err)
        return;
    if (!lang_normalize(txt, tl, f, sizeof f, 1))
        f[0] = '\0';
    {
        const char *g;                      /* a new clause: no cue */

        for (g = c->prev_end; g && g < txt; g++)
            if (strchr(".,;:!?\n()", *g))
                c->cue = CUE_NONE;
    }
    if (bw && f[0] && !is_function_text(f) && !in_list(FN_LANG[c->L], f) &&
        !entry_is_stopword(bw)) {
        find_senses(c->L, txt, tl, bw, exact, alt);
        if (c->L == L_RO && c->cue == CUE_NONE && alt[0] && verb_opens(c, txt, tl))
            c->cue = CUE_VERB;                         /* "cer o amanare" */
        bw = sense_by_grammar(c->L, f, txt, tl, bw, c->cue, alt);
    }
    fg = track_negation(c, txt, tl, bw);
    c->cue = cue_after(c->L, f, c->cue, bw, fg & CURVE_FLAG_FUNCTION);
    if ( bw && skip_stop && entry_is_stopword(bw))
        return;
    if (bw) {
        ei = (unsigned int)(bw - english_words + 1);
        pt.x = bw->x;
        pt.y = bw->y;
        /* "in", "la", "am": the noun a function word may also be (in =
         * linen) must not make it heavy */
        wt = (fg & CURVE_FLAG_FUNCTION) && !(fg & CURVE_FLAG_KEEP)
             ? CURVE_WEIGHT_OTHER : word_weight(bw, exact);
        dm = word_domain(bw);
        kd = word_kind(bw);
        pm = bw->part_of_speach & (CURVE_POS_NOUN | CURVE_POS_VERB);
        c->known++;
    } else {
        pt.x = CURVE_UNKNOWN_X;
        pt.y = CURVE_UNKNOWN_Y;
        wt = CURVE_WEIGHT_OTHER;
        dm = DOMAIN_UNKNOWN;
        kd = CURVE_KIND_OTHER;
        pm = 0;
        ei = vocab_find(txt, tl);         /* 0 when the vocabulary lacks it */
        if (!ei && c->L != L_EN) {        /* lucrati -> lucra */
            char f[64];
            size_t n = lang_normalize(txt, tl, f, sizeof f, 1);

            if (n)
                ei = stem_other(c->L, f, n, 1);
        }
        if (ei)
            c->known++;
    }
    /* merge consecutive identical points (keep the heavier weight / kind;
     * the label becomes "first second") */
    if (c->n > 0 && c->pts[c->n - 1].x == pt.x && c->pts[c->n - 1].y == pt.y &&
        c->eid[c->n - 1] == ei && (bw || ei) &&   /* unknown words stay apart */
        !((c->flag[c->n - 1] ^ fg) & CURVE_FLAG_POLARITY)) {
        size_t last = c->n - 1, ol = strlen(c->word[last]);
        char *nw = realloc(c->word[last], ol + tl + 2);

        if (!nw) {
            c->err = 1;
            return;
        }
        nw[ol] = ' ';
        memcpy(nw + ol + 1, txt, tl);
        nw[ol + 1 + tl] = '\0';
        c->word[last] = nw;
        if (wt > c->w[last])
            c->w[last] = wt;
        if (!c->dom[last])
            c->dom[last] = dm;
        if (kd == CURVE_KIND_NOUN || (kd == CURVE_KIND_VERB &&
                                      c->kind[last] == CURVE_KIND_OTHER))
            c->kind[last] = kd;
        c->pos[last] |= pm;
        return;
    }
    ws = malloc(tl + 1);
    if (!ws) {
        c->err = 1;
        return;
    }
    memcpy(ws, txt, tl);
    ws[tl] = '\0';
    c->pts[c->n] = pt;
    c->w[c->n] = wt;
    c->dom[c->n] = dm;
    c->kind[c->n] = kd;
    c->pos[c->n] = pm;
    c->eid[c->n] = ei;
    if (fg & (CURVE_FLAG_FUNCTION | CURVE_FLAG_AUX))
        memset(alt, 0, sizeof alt);
    if (c->heard)
        fg |= CURVE_FLAG_HEARD;
    memcpy(c->alt + c->n * CURVE_ALT_MAX, alt, sizeof alt);
    c->flag[c->n] = (unsigned char)fg;
    c->word[c->n] = ws;
    c->n++;
}

/* A proper name: compared by itself, not by meaning. Returns 0 when the token
 * is none; *pp moves behind it. */
static int push_name(Ctrl *c, const char *phrase, const char *tok, size_t tl,
                     const char *end, const char **pp)
{
    NameHit h;
    char key[NAME_KEY];
    unsigned id;
    size_t n;
    int fg;

    if (c->err || !name_here(c->L, &c->nt, phrase, tok, tl, end, &h) ||
        h.dict)                         /* Londra = London in any language */
        return 0;
    fg = track_negation(c, tok, (size_t)(h.end - tok), NULL) &
         ~(CURVE_FLAG_NEG | CURVE_FLAG_FUNCTION | CURVE_FLAG_KEEP);
    if (c->heard)
        fg |= CURVE_FLAG_HEARD;
    c->cue = CUE_NONE;
    id = name_id_of(&h, key, sizeof key);
    *pp = h.end;
    if (c->n && c->eid[c->n - 1] == id && !((c->flag[c->n - 1] ^ fg) & CURVE_FLAG_POLARITY))
        return 1;                                 /* "Cluj, Cluj" */
    n = strlen(h.e->canon) + 1;
    c->word[c->n] = malloc(n);
    if (!c->word[c->n]) {
        c->err = 1;
        return 1;
    }
    memcpy(c->word[c->n], h.e->canon, n);
    c->pts[c->n].x = CURVE_UNKNOWN_X;
    c->pts[c->n].y = CURVE_UNKNOWN_Y;
    c->w[c->n] = CURVE_WEIGHT_NOUN;
    c->dom[c->n] = DOMAIN_UNKNOWN;
    c->kind[c->n] = CURVE_KIND_NOUN;
    c->pos[c->n] = CURVE_POS_NOUN;
    c->eid[c->n] = id;
    c->flag[c->n] = (unsigned char)fg;
    memset(c->alt + c->n * CURVE_ALT_MAX, 0, CURVE_ALT_MAX * sizeof *c->alt);
    c->n++;
    c->known++;
    return 1;
}

/* ---------- numbers ---------- */

/* The dictionary has an entry for every whole number 0..100, spelled in
 * digits ("42"), grouped on the chart next to "number" and "figure". */
static const BasicWord *number_entry(int v)
{
    char buf[8];
    int n = 0;

    if (v < 0 || v > 100)
        return NULL;
    if (v >= 100)
        buf[n++] = '1';
    if (v >= 10)
        buf[n++] = (char)('0' + (v / 10) % 10);
    buf[n++] = (char)('0' + v % 10);
    return lookup_exact(buf, (size_t)n);
}

/* A token written as a whole number 0..100, with leading zeros and an
 * English ordinal suffix allowed ("007", "21st"): its dictionary entry, or
 * NULL. *is_num tells whether the token is a number at all (larger numbers
 * are numbers that the dictionary does not have). */
static const BasicWord *find_number(const char *t, size_t n, int *is_num)
{
    size_t d = 0, i;
    int v = 0;

    while (d < n && is_digit_ch(t[d]))
        d++;
    *is_num = 0;
    if (d == 0)
        return NULL;
    if (d < n) {                               /* only 1st 2nd 3rd 4th ... */
        char a = (char)(t[d] | 0x20), b = d + 1 < n ? (char)(t[d + 1] | 0x20) : 0;

        if (d + 2 != n || !((a == 's' && b == 't') || (a == 'n' && b == 'd') ||
                            (a == 'r' && b == 'd') || (a == 't' && b == 'h')))
            return NULL;
    }
    *is_num = 1;
    for (i = 0; i < d && t[i] == '0' && d - i > 1; i++)
        ;
    if (d - i > 3)
        return NULL;
    for (; i < d; i++)
        v = v * 10 + (t[i] - '0');
    return number_entry(v);
}

/* Value of a written-out numeral entry (zero..twenty, thirty..ninety,
 * hundred), or -1. */
static int numeral_value(const BasicWord *bw)
{
    static const struct { const char *w; int v; } N[] = {
        {"zero", 0}, {"one", 1}, {"two", 2}, {"three", 3}, {"four", 4},
        {"five", 5}, {"six", 6}, {"seven", 7}, {"eight", 8}, {"nine", 9},
        {"ten", 10}, {"eleven", 11}, {"twelve", 12}, {"thirteen", 13},
        {"fourteen", 14}, {"fifteen", 15}, {"sixteen", 16}, {"seventeen", 17},
        {"eighteen", 18}, {"nineteen", 19}, {"twenty", 20}, {"thirty", 30},
        {"forty", 40}, {"fifty", 50}, {"sixty", 60}, {"seventy", 70},
        {"eighty", 80}, {"ninety", 90}, {"hundred", 100}
    };
    size_t i;

    if (!bw || bw->domain[0] != 'm')
        return -1;
    for (i = 0; i < sizeof N / sizeof *N; i++)
        if (strcmp(bw->word, N[i].w) == 0)
            return N[i].v;
    return -1;
}

static int is_tens(int v)
{
    return v >= 20 && v <= 90 && v % 10 == 0;
}

/* Only blanks and hyphens between the parts of a compound numeral. */
static int gap_is_blank(const char *a, const char *b)
{
    if (b <= a)
        return 0;
    for (; a < b; a++)
        if (*a != ' ' && *a != '\t' && *a != '\n' && *a != '\r' && *a != '-')
            return 0;
    return 1;
}

/* Romanian "și" / "si" (either s-comma or s-cedilla spelling). */
static int is_ro_and(const char *t, size_t n)
{
    char buf[16];

    return lang_normalize(t, n, buf, sizeof buf, 1) == 2 && buf[0] == 's' &&
           buf[1] == 'i';
}

/* Connector word of compound numerals: Romanian "si", French "et",
 * Spanish "y". */
static int is_connector(Lang L, const char *t, size_t n)
{
    char buf[16];

    if (L == L_RO)
        return is_ro_and(t, n);
    if (!lang_normalize(t, n, buf, sizeof buf, 1))
        return 0;
    return (L == L_FR && strcmp(buf, "et") == 0) ||
           (L == L_ES && strcmp(buf, "y") == 0) ||
           (L == L_PT && strcmp(buf, "e") == 0);
}

/* Length of the separator (hyphen, apostrophe, typographic apostrophe) at s,
 * or 0. */
static size_t sep_len(const char *s, const char *e)
{
    if (*s == '-' || *s == '\'')
        return 1;
    if (e - s >= 3 && (unsigned char)s[0] == 0xE2 &&
        (unsigned char)s[1] == 0x80 && (unsigned char)s[2] == 0x99)
        return 3;
    return 0;
}

static int has_sep(const char *t, size_t n)
{
    const char *e = t + n;

    for (; t < e; t++)
        if (sep_len(t, e))
            return 1;
    return 0;
}

/* One written-out numeral of 21..99 that is a single token: German
 * "einundzwanzig", Hungarian "huszonegy", Spanish "veintidos", French
 * "vingt-deux" / "quatre-vingt-dix-sept". Returns the value or 0. */
static int compound_number_f(Lang L, const char *f, size_t fl);

static int compound_number(Lang L, const char *tok, size_t tl)
{
    char f[64];
    size_t fl = lang_normalize(tok, tl, f, sizeof f, 1);

    if (!fl)
        return 0;
    return compound_number_f(L, f, fl);
}

/* f[0..fl): the token already folded (lang_normalize(..., fold = 1)). */
static int compound_number_f(Lang L, const char *f, size_t fl)
{
    size_t i, k;

    if (L == L_DE) {
        static const struct { const char *w; int v; } U[] = {
            {"ein", 1}, {"zwei", 2}, {"drei", 3}, {"vier", 4}, {"funf", 5},
            {"sechs", 6}, {"sieben", 7}, {"acht", 8}, {"neun", 9} };
        static const struct { const char *w; int v; } T[] = {
            {"zwanzig", 20}, {"dreissig", 30}, {"vierzig", 40}, {"funfzig", 50},
            {"sechzig", 60}, {"siebzig", 70}, {"achtzig", 80}, {"neunzig", 90} };

        for (i = 0; i < 9; i++) {
            size_t ul = strlen(U[i].w);
            if (fl > ul + 3 && memcmp(f, U[i].w, ul) == 0 &&
                memcmp(f + ul, "und", 3) == 0)
                for (k = 0; k < 8; k++)
                    if (strlen(T[k].w) == fl - ul - 3 &&
                        memcmp(f + ul + 3, T[k].w, fl - ul - 3) == 0)
                        return T[k].v + U[i].v;
        }
    } else if (L == L_HU) {
        static const struct { const char *w; int v; } T[] = {
            {"huszon", 20}, {"harminc", 30}, {"negyven", 40}, {"otven", 50},
            {"hatvan", 60}, {"hetven", 70}, {"nyolcvan", 80}, {"kilencven", 90} };
        static const struct { const char *w; int v; } U[] = {
            {"egy", 1}, {"ketto", 2}, {"harom", 3}, {"negy", 4}, {"ot", 5},
            {"hat", 6}, {"het", 7}, {"nyolc", 8}, {"kilenc", 9} };

        for (i = 0; i < 8; i++) {
            size_t tl2 = strlen(T[i].w);
            if (fl > tl2 && memcmp(f, T[i].w, tl2) == 0)
                for (k = 0; k < 9; k++)
                    if (strlen(U[k].w) == fl - tl2 &&
                        memcmp(f + tl2, U[k].w, fl - tl2) == 0)
                        return T[i].v + U[k].v;
        }
    } else if (L == L_SV) {                    /* tjugoett, trettiotre */
        static const struct { const char *w; int v; } T[] = {
            {"tjugo", 20}, {"trettio", 30}, {"fyrtio", 40}, {"femtio", 50},
            {"sextio", 60}, {"sjuttio", 70}, {"attio", 80}, {"nittio", 90} };
        static const struct { const char *w; int v; } U[] = {
            {"ett", 1}, {"en", 1}, {"tva", 2}, {"tre", 3}, {"fyra", 4}, {"fem", 5},
            {"sex", 6}, {"sju", 7}, {"atta", 8}, {"nio", 9} };

        for (i = 0; i < 8; i++) {
            size_t tl2 = strlen(T[i].w);
            if (fl > tl2 && memcmp(f, T[i].w, tl2) == 0)
                for (k = 0; k < 10; k++)
                    if (strlen(U[k].w) == fl - tl2 &&
                        memcmp(f + tl2, U[k].w, fl - tl2) == 0)
                        return T[i].v + U[k].v;
        }
    } else if (L == L_NL) {                    /* eenentwintig, drieendertig */
        static const struct { const char *w; int v; } U[] = {
            {"een", 1}, {"twee", 2}, {"drie", 3}, {"vier", 4}, {"vijf", 5},
            {"zes", 6}, {"zeven", 7}, {"acht", 8}, {"negen", 9} };
        static const struct { const char *w; int v; } T[] = {
            {"twintig", 20}, {"dertig", 30}, {"veertig", 40}, {"vijftig", 50},
            {"zestig", 60}, {"zeventig", 70}, {"tachtig", 80}, {"negentig", 90} };

        for (i = 0; i < 9; i++) {
            size_t ul = strlen(U[i].w);
            if (fl > ul + 2 && memcmp(f, U[i].w, ul) == 0 &&
                memcmp(f + ul, "en", 2) == 0)
                for (k = 0; k < 8; k++)
                    if (strlen(T[k].w) == fl - ul - 2 &&
                        memcmp(f + ul + 2, T[k].w, fl - ul - 2) == 0)
                        return T[k].v + U[i].v;
        }
    } else if (L == L_ES) {
        static const struct { const char *w; int v; } U[] = {
            {"un", 1}, {"uno", 1}, {"dos", 2}, {"tres", 3}, {"cuatro", 4},
            {"cinco", 5}, {"seis", 6}, {"siete", 7}, {"ocho", 8}, {"nueve", 9} };

        if (fl > 6 && memcmp(f, "veinti", 6) == 0)
            for (k = 0; k < 10; k++)
                if (strlen(U[k].w) == fl - 6 && memcmp(f + 6, U[k].w, fl - 6) == 0)
                    return 20 + U[k].v;
    } else if (L == L_FR && memchr(f, '-', fl)) {
        int v[8], n = 0, base, idx, m, total;
        const char *s = f, *fe = f + fl;

        while (s < fe && n < 8) {
            const char *h = memchr(s, '-', (size_t)(fe - s));
            size_t pl = h ? (size_t)(h - s) : (size_t)(fe - s);
            int qq = 0, val;

            if (pl == 2 && memcmp(s, "et", 2) == 0) {
                s += pl + 1;
                continue;
            }
            val = numeral_value(find_word_lang(L_FR, s, pl, &qq));
            if (val < 0)
                return 0;
            v[n++] = val;
            s += pl + 1;
        }
        if (n >= 2 && v[0] == 4 && v[1] == 20) {
            base = 80;
            idx = 2;
        } else if (n >= 2 && is_tens(v[0]) && v[0] <= 60) {
            base = v[0];
            idx = 1;
        } else {
            return 0;
        }
        m = n - idx;
        if (m == 1 && v[idx] >= 1 && v[idx] <= (base >= 60 ? 19 : 9))
            total = base + v[idx];
        else if (m == 2 && v[idx] == 10 && v[idx + 1] >= 1 && v[idx + 1] <= 9)
            total = base + 10 + v[idx + 1];
        else
            return 0;
        return total <= 100 ? total : 0;
    }
    return 0;
}

/* ---------- multi-word entries ("certificat-de-naștere") ---------- */

/* Entries written with hyphens are found as one token only when the phrase
 * has the hyphens too. In running text ("certificatul de nastere") every
 * content word of such an expression gets the entry as one more sense; the
 * words keep their own meaning. */
#define EXPR_PARTS 4                             /* content words considered */
typedef struct { unsigned key; unsigned short entry; } ExprRef;
static ExprRef *expr_v[L_COUNT];                 /* sorted by key            */
static size_t   expr_n[L_COUNT];

static int expr_cmp(const void *a, const void *b)
{
    const ExprRef *x = a, *y = b;

    if (x->key != y->key)
        return x->key < y->key ? -1 : 1;
    return (int)x->entry - (int)y->entry;
}

/* The content words of a hyphenated entry, folded, into `buf`; 0 when it is
 * not an expression of 2..EXPR_PARTS content words. */
static int expr_split(Lang L, const char *s, char *buf, size_t cap,
                      const char *part[EXPR_PARTS], size_t len[EXPR_PARTS])
{
    int n = 0;
    size_t used = 0;

    while (*s) {
        const char *h = s + strcspn(s, "-'");
        size_t fl;

        if (used + 64 > cap)
            return 0;
        fl = h > s ? lang_normalize(s, (size_t)(h - s), buf + used, 64, 1) : 0;
        if (fl > 2 && !is_function_text(buf + used) &&
            !in_list(FN_LANG[L], buf + used)) {
            if (n == EXPR_PARTS)
                return 0;
            part[n] = buf + used;
            len[n++] = fl;
            used += fl + 1;
        }
        s = *h ? h + 1 : h;
    }
    return n >= 2 ? n : 0;
}

static unsigned expr_key(const char *f, size_t n)
{
    return hash_bytes(f, n < 4 ? n : 4);
}

static void expr_build(Lang L)
{
    size_t i, n = 0;

    for (i = 0; i < RO_ONLY_START; i++)
        n += strchr(lang_word(&english_words[i], L), '-') != NULL;
    if (!n || !(expr_v[L] = malloc(n * sizeof **expr_v)))
        return;
    for (i = n = 0; i < RO_ONLY_START; i++) {
        const char *s = lang_word(&english_words[i], L), *part[EXPR_PARTS];
        char buf[EXPR_PARTS * 64 + 64];
        size_t len[EXPR_PARTS];

        if (!strchr(s, '-') || !expr_split(L, s, buf, sizeof buf, part, len))
            continue;
        expr_v[L][n].key = expr_key(part[0], len[0]);
        expr_v[L][n++].entry = (unsigned short)(i + 1);
    }
    expr_n[L] = n;
    qsort(expr_v[L], n, sizeof **expr_v, expr_cmp);
}

/* Is the folded word w a form of the expression word p? Short words must be
 * equal, longer ones may differ in the ending (masina / masinii). */
static int expr_same(const char *p, size_t pl, const char *w, size_t wl)
{
    size_t k = 0;

    while (k < pl && k < wl && p[k] == w[k])
        k++;
    if (k == pl && k == wl)
        return 1;
    return pl >= 5 && k >= 4 && k + 2 >= pl && wl <= k + 5;
}

static void mark_expressions(Ctrl *c)
{
    size_t i, m = 0, n = c->n;
    size_t *ix;
    char (*f)[64];

    if (!expr_n[c->L] || n < 2)
        return;
    ix = malloc(n * sizeof *ix);
    f = malloc(n * sizeof *f);
    for (i = 0; ix && f && i < n; i++) {         /* the content words, folded */
        size_t l = strlen(c->word[i]);

        if (l < 60 && !(c->flag[i] & (CURVE_FLAG_FUNCTION | CURVE_FLAG_AUX)) &&
            lang_normalize(c->word[i], l, f[m], 64, 1) > 2)
            ix[m++] = i;
    }
    for (i = 0; i + 1 < m; i++) {
        size_t lo = 0, hi = expr_n[c->L], fl = strlen(f[i]);
        unsigned key = expr_key(f[i], fl);
        const ExprRef *v = expr_v[c->L];

        while (lo < hi) {
            size_t mid = (lo + hi) / 2;

            if (v[mid].key < key)
                lo = mid + 1;
            else
                hi = mid;
        }
        for (; lo < expr_n[c->L] && v[lo].key == key; lo++) {
            const char *part[EXPR_PARTS];
            char buf[EXPR_PARTS * 64 + 64];
            size_t len[EXPR_PARTS];
            int np = expr_split(c->L, lang_word(&english_words[v[lo].entry - 1], c->L),
                                buf, sizeof buf, part, len), k;

            if (i + (size_t)np > m)
                continue;
            for (k = 0; k < np; k++)
                if (!expr_same(part[k], len[k], f[i + k], strlen(f[i + k])))
                    break;
            if (k < np)
                continue;
            for (k = 0; k < np; k++) {
                unsigned *a = c->alt + ix[i + k] * CURVE_ALT_MAX;
                int s = 0;

                while (s < CURVE_ALT_MAX - 1 && a[s] && a[s] != v[lo].entry)
                    s++;
                a[s] = v[lo].entry;
            }
        }
    }
    free(ix);
    free(f);
}

/* Splits phrase into words, looks them up and fills *c (points, weights,
 * domains, kinds and word texts). c->n may be 0. Returns 0, or -1 on error
 * (nothing to free then). */
static int collect_points(const char *phrase, Lang lang, int flags,
                          Ctrl *c)
{
    const char *p = phrase;
    int skip_stop = flags & POLY_SKIP_STOPWORDS;

    pc_init();                     /* tables, caches, vectors, vocabulary */
    if (ctrl_init(c, strlen(phrase) / 2 + 1) != 0)
        return -1;
    c->L = lang;
    c->heard = (flags & PHRASE_HEARD) != 0;

    if (lang == L_EN) {
        while (*p) {
            if (is_letter(*p) || is_digit_ch(*p)) {
                const char *start = p;
                int ex = 0, isnum = 0, v;
                const BasicWord *bw;
                while (is_letter(*p) || is_digit_ch(*p))
                    p++;
                if (has_digit(start, (size_t)(p - start))) {
                    bw = find_number(start, (size_t)(p - start), &isnum);
                    push_point(c, start, (size_t)(p - start), bw, 1, skip_stop);
                    continue;
                }
                if (push_name(c, phrase, start, (size_t)(p - start),
                              phrase + strlen(phrase), &p))
                    continue;
                bw = find_word_en_q(start, (size_t)(p - start), &ex);
                v = numeral_value(bw);
                if (is_tens(v)) {              /* "twenty-one", "forty two" */
                    const char *q = p, *r;
                    while (*q == ' ' || *q == '\t' || *q == '-')
                        q++;
                    if (q > p && is_letter(*q)) {
                        int ex2 = 0, u;
                        r = q;
                        while (is_letter(*r))
                            r++;
                        u = numeral_value(find_word_en_q(q, (size_t)(r - q), &ex2));
                        if (u >= 1 && u <= 9 && number_entry(v + u)) {
                            push_point(c, start, (size_t)(r - start),
                                       number_entry(v + u), 1, skip_stop);
                            p = r;
                            continue;
                        }
                    }
                }
                push_point(c, start, (size_t)(p - start), bw, ex, skip_stop);
            } else {
                p++;
            }
        }
    } else {
        const char *end = phrase + strlen(phrase), *tok;
        size_t tl;
        int tf = lang == L_RO ? 1 : 3;           /* token joiners (see next_token) */

        while (next_token(&p, end, tf, &tok, &tl)) {
            int q = 0, isnum = 0, v;
            const BasicWord *bw;

            if (has_digit(tok, tl)) {
                bw = find_number(tok, tl, &isnum);
                if (bw || !memchr(tok, '-', tl)) {   /* "21-30" is two numbers */
                    push_point(c, tok, tl, bw, 1, skip_stop);
                    continue;
                }
            }
            if (push_name(c, phrase, tok, tl, end, &p))
                continue;
            bw = find_word_lang(lang, tok, tl, &q);
            if (!bw || ((lang == L_SV || lang == L_NL) && q != 2)) {
                                                 /* einundzwanzig, vingt-deux */
                int cv = compound_number(lang, tok, tl);

                if (cv > 0 && number_entry(cv)) {
                    push_point(c, tok, tl, number_entry(cv), 1, skip_stop);
                    continue;
                }
            }
            v = numeral_value(bw);
            if (bw && (is_tens(v) || (lang == L_TR && v == 10)) &&
                (lang == L_RO || lang == L_FR || lang == L_ES || lang == L_TR ||
                 lang == L_SV || lang == L_PT)) {
                const char *p2 = p, *t2, *t3 = NULL;     /* "douăzeci și unu",
                                                            "vingt et un", "treinta y uno" */
                size_t l2, l3 = 0;

                if (next_token(&p2, end, tf, &t2, &l2) &&
                    gap_is_blank(tok + tl, t2)) {
                    int ok = 0;

                    if (is_connector(lang, t2, l2)) {
                        ok = next_token(&p2, end, tf, &t3, &l3) &&
                             gap_is_blank(t2 + l2, t3);
                    } else if (lang == L_FR || lang == L_TR || lang == L_SV) {
                        /* "vingt deux", "yirmi bir", "tjugo ett" */
                        t3 = t2;
                        l3 = l2;
                        ok = 1;
                    }
                    if (ok) {
                        int q3 = 0, u = numeral_value(find_word_lang(lang, t3, l3, &q3));

                        if (u >= 1 && u <= 9 && number_entry(v + u)) {
                            push_point(c, tok, (size_t)(t3 + l3 - tok),
                                       number_entry(v + u), 1, skip_stop);
                            p = p2;
                            continue;
                        }
                    }
                }
            }
            if (lang == L_AR && bw && v >= 1 && v <= 9) {
                const char *p2 = p, *t2;                 /* ثلاثة وعشرون, ثلاثة عشر */
                size_t l2;

                if (next_token(&p2, end, tf, &t2, &l2) && gap_is_blank(tok + tl, t2)) {
                    int q2 = 0, u = numeral_value(find_word_lang(lang, t2, l2, &q2)), sum = 0;

                    if (is_tens(u))
                        sum = u + v;
                    else if (u == 10)
                        sum = 10 + v;
                    if (sum && number_entry(sum)) {
                        push_point(c, tok, (size_t)(t2 + l2 - tok), number_entry(sum), 1, skip_stop);
                        p = p2;
                        continue;
                    }
                }
            }
            if (bw) {
                push_point(c, tok, tl, bw, q == 2, skip_stop);
            } else if (has_sep(tok, tl)) {       /* "dă-mi", "l'homme" */
                const char *r = tok, *te = tok + tl;

                while (r < te) {
                    const char *h = r;
                    size_t sl = 0, pl;

                    while (h < te && !(sl = sep_len(h, te)))
                        h++;
                    pl = (size_t)(h - r);
                    if (pl) {
                        int pq = 0;
                        const BasicWord *pb = find_word_lang(lang, r, pl, &pq);
                        push_point(c, r, pl, pb, pq == 2, skip_stop);
                    }
                    r = h + sl;
                }
            } else {                              /* unknown word */
                push_point(c, tok, tl, NULL, 0, skip_stop);
            }
        }
    }
    if (c->err) {
        ctrl_free(c);
        return -1;
    }
    senses_by_topic(c);
    mark_expressions(c);
    if (c->known == 0 && !c->heard) {   /* no dictionary word at all: nothing to draw */
        size_t k;
        for (k = 0; k < c->n; k++) {
            free(c->word[k]);
            c->word[k] = NULL;
        }
        c->n = 0;
    }
    return 0;
}

/* ---------- phrase -> curve ---------- */

int phrase_to_curve(const char *phrase, Curve *out, const char *lang)
{
    Ctrl c;
    size_t n_ctrl, i, total;

    if (!phrase || !out)
        return -1;
    memset(out, 0, sizeof *out);

    if (collect_points(phrase, resolve_lang(phrase, lang), 0, &c) != 0)
        return -1;
    n_ctrl = c.n;
    if (n_ctrl == 0) {
        ctrl_free(&c);
        return 0;
    }

    if (n_ctrl == 1) {                      /* degenerate: a single point */
        out->pts = c.pts;
        out->w = c.w;
        out->dom = c.dom;
        out->kind = c.kind;
        out->pos = c.pos;
        out->eid = c.eid;
        out->alt = c.alt;
        out->flag = c.flag;
        out->word = c.word;
        out->n = 1;
        out->n_ctrl = 1;
        return 1;
    }

    /* sample a Catmull-Rom spline through all control points */
    total = (n_ctrl - 1) * CURVE_SAMPLES_PER_SEGMENT + 1;
    out->pts = malloc(total * sizeof *out->pts);
    out->w = malloc(total * sizeof *out->w);
    out->dom = malloc(total * sizeof *out->dom);
    if (!out->pts || !out->w || !out->dom) {
        free(out->pts);
        free(out->w);
        free(out->dom);
        memset(out, 0, sizeof *out);
        ctrl_free(&c);
        return -1;
    }
    {
        double T1[CURVE_SAMPLES_PER_SEGMENT], T2[CURVE_SAMPLES_PER_SEGMENT],
               T3[CURVE_SAMPLES_PER_SEGMENT];
        int s;

        for (s = 0; s < CURVE_SAMPLES_PER_SEGMENT; s++) {
            T1[s] = (double)s / CURVE_SAMPLES_PER_SEGMENT;
            T2[s] = T1[s] * T1[s];
            T3[s] = T2[s] * T1[s];
        }
        for (i = 0; i + 1 < n_ctrl; i++) {
            Point p0 = c.pts[i > 0 ? i - 1 : 0];
            Point p1 = c.pts[i];
            Point p2 = c.pts[i + 1];
            Point p3 = c.pts[i + 2 < n_ctrl ? i + 2 : n_ctrl - 1];
            /* the per-segment coefficients of catmull_rom(), once */
            double ax = 2.0 * p1.x, bx = -p0.x + p2.x,
                   cx = 2.0 * p0.x - 5.0 * p1.x + 4.0 * p2.x - p3.x,
                   dx = -p0.x + 3.0 * p1.x - 3.0 * p2.x + p3.x;
            double ay = 2.0 * p1.y, by = -p0.y + p2.y,
                   cy = 2.0 * p0.y - 5.0 * p1.y + 4.0 * p2.y - p3.y,
                   dy = -p0.y + 3.0 * p1.y - 3.0 * p2.y + p3.y;
            double w0 = c.w[i], dw = c.w[i + 1] - c.w[i];
            unsigned char d0 = c.dom[i], d1 = c.dom[i + 1];
            size_t o = out->n;

            for (s = 0; s < CURVE_SAMPLES_PER_SEGMENT; s++, o++) {
                out->w[o] = w0 + T1[s] * dw;
                out->dom[o] = T1[s] < 0.5 ? d0 : d1;
                out->pts[o].x = 0.5 * (ax + bx * T1[s] + cx * T2[s] + dx * T3[s]);
                out->pts[o].y = 0.5 * (ay + by * T1[s] + cy * T2[s] + dy * T3[s]);
            }
            out->n = o;
        }
    }
    out->w[out->n] = c.w[n_ctrl - 1];
    out->dom[out->n] = c.dom[n_ctrl - 1];
    out->pts[out->n++] = c.pts[n_ctrl - 1];  /* end exactly on last word */
    out->n_ctrl = n_ctrl;
    out->kind = c.kind;                      /* per control point */
    out->pos = c.pos;
    out->eid = c.eid;
    out->alt = c.alt;
    out->flag = c.flag;
    out->word = c.word;
    free(c.pts);
    free(c.w);
    free(c.dom);
    return (int)n_ctrl;
}

int phrase_to_polyline(const char *phrase, Curve *out, const char *lang,
                       int flags)
{
    Ctrl c;
    Lang l;

    if (!phrase || !out)
        return -1;
    memset(out, 0, sizeof *out);

    if (flags & PHRASE_FIX_TYPOS) {
        char *fixed = phrase_correct(phrase, lang, NULL, 0);
        int rc;

        if (!fixed)
            return -1;
        rc = phrase_to_polyline(fixed, out, lang, flags & ~PHRASE_FIX_TYPOS);
        free(fixed);
        return rc;
    }

    l = resolve_lang(phrase, lang);
    if (collect_points(phrase, l, flags & (POLY_SKIP_STOPWORDS | PHRASE_HEARD), &c) != 0)
        return -1;
    if (c.n == 0 && (flags & POLY_SKIP_STOPWORDS)) {   /* only stop words */
        ctrl_free(&c);
        if (collect_points(phrase, l, flags & PHRASE_HEARD, &c) != 0)
            return -1;
    }
    if (c.n == 0) {
        ctrl_free(&c);
        return 0;
    }
    out->pts = c.pts;
    out->w = c.w;
    out->dom = c.dom;
    out->kind = c.kind;
    out->pos = c.pos;
    out->eid = c.eid;
    out->alt = c.alt;
    out->flag = c.flag;
    out->word = c.word;
    out->n = c.n;
    out->n_ctrl = c.n;
    return (int)c.n;
}

void curve_free(Curve *c)
{
    size_t k;

    if (!c)
        return;
    if (c->word)
        for (k = 0; k < c->n_ctrl; k++)
            free(c->word[k]);
    free(c->pts);
    free(c->w);
    free(c->dom);
    free(c->kind);
    free(c->pos);
    free(c->eid);
    free(c->alt);
    free(c->flag);
    free(c->word);
    memset(c, 0, sizeof *c);
}

/* ---------- similarity ---------- */

/* Weight of vertex i of curve c (1.0 when the curve carries no weights). */
static double curve_w(const Curve *c, size_t i)
{
    return c->w ? c->w[i] : 1.0;
}

/* Domain id of vertex i of curve c (0 = none / general). */
static unsigned char curve_d(const Curve *c, size_t i)
{
    return c->dom ? c->dom[i] : 0;
}

/* Weight of a matched pair of points: mean of the two weights, raised by
 * CURVE_DOMAIN_BONUS when both are nouns/verbs of the same (non-general)
 * domain. */
static double pair_weight(double wa, unsigned char da,
                          double wb, unsigned char db)
{
    double w = 0.5 * (wa + wb);

    if (da && da == db && da != DOMAIN_UNKNOWN)
        w *= CURVE_DOMAIN_BONUS;
    return w;
}

/* Distance between two matched points, plus CURVE_UNKNOWN_PENALTY when
 * either of them comes from a word that is not in the dictionary (even two
 * unknown words, which cannot be shown to be the same word). */
static double pair_dist(Point a, unsigned char da, Point b, unsigned char db)
{
    double d = hypot(a.x - b.x, a.y - b.y);

    if (da == DOMAIN_UNKNOWN || db == DOMAIN_UNKNOWN)
        d += CURVE_UNKNOWN_PENALTY;
    return d;
}

/* Resample curve c to m points equally spaced by arc length; wdst receives
 * the (interpolated) weight of every resampled point. */
static void resample(const Curve *c, Point *dst, double *wdst,
                     unsigned char *ddst, size_t m)
{
    size_t i, seg = 0;
    double total = 0.0, *cum;

    if (c->n == 1) {
        for (i = 0; i < m; i++) {
            dst[i] = c->pts[0];
            wdst[i] = curve_w(c, 0);
            ddst[i] = curve_d(c, 0);
        }
        return;
    }
    cum = malloc(c->n * sizeof *cum);
    if (!cum) {                              /* fallback: nearest sample */
        for (i = 0; i < m; i++) {
            size_t k = i * (c->n - 1) / (m - 1);
            dst[i] = c->pts[k];
            wdst[i] = curve_w(c, k);
            ddst[i] = curve_d(c, k);
        }
        return;
    }
    cum[0] = 0.0;
    for (i = 1; i < c->n; i++) {
        total += hypot(c->pts[i].x - c->pts[i - 1].x,
                       c->pts[i].y - c->pts[i - 1].y);
        cum[i] = total;
    }
    for (i = 0; i < m; i++) {
        double target = total * (double)i / (double)(m - 1);
        double seglen, f;
        while (seg + 2 < c->n && cum[seg + 1] < target)
            seg++;
        seglen = cum[seg + 1] - cum[seg];
        f = seglen > 1e-12 ? (target - cum[seg]) / seglen : 0.0;
        dst[i].x = c->pts[seg].x + f * (c->pts[seg + 1].x - c->pts[seg].x);
        dst[i].y = c->pts[seg].y + f * (c->pts[seg + 1].y - c->pts[seg].y);
        wdst[i] = curve_w(c, seg) + f * (curve_w(c, seg + 1) - curve_w(c, seg));
        ddst[i] = curve_d(c, f < 0.5 ? seg : seg + 1);
    }
    free(cum);
}

static double legacy_curve_similarity(const Curve *a, const Curve *b)
{
    Point ra[CURVE_COMPARE_POINTS], rb[CURVE_COMPARE_POINTS];
    double wa[CURVE_COMPARE_POINTS], wb[CURVE_COMPARE_POINTS];
    unsigned char da[CURVE_COMPARE_POINTS], db[CURVE_COMPARE_POINTS];
    double sum = 0.0, wsum = 0.0;
    size_t i;

    if (!a || !b || a->n == 0 || b->n == 0)
        return 0.0;

    resample(a, ra, wa, da, CURVE_COMPARE_POINTS);
    resample(b, rb, wb, db, CURVE_COMPARE_POINTS);

    /* weighted mean distance between corresponding points (order respected);
     * the weight of a pair is the mean of the two points' weights, so noun
     * and verb stretches count a bit more than the rest, and even more when
     * both are nouns/verbs of the same domain */
    for (i = 0; i < CURVE_COMPARE_POINTS; i++) {
        double w = pair_weight(wa[i], da[i], wb[i], db[i]);
        sum += w * pair_dist(ra[i], da[i], rb[i], db[i]);
        wsum += w;
    }

    return exp(-(sum / wsum) / CURVE_SIMILARITY_SCALE);
}

/* ---------- polyline similarity (partial matching) ---------- */

/* Densify a polyline: k points per segment, ending on the last vertex.
 * *wd receives the (interpolated) weight of every dense point. */
static Point *densify(const Curve *c, size_t *m, double **wd,
                      unsigned char **dd)
{
    size_t i, out = 0, k = POLY_ALIGN_POINTS_PER_SEGMENT;
    Point *d;
    double *dw;
    unsigned char *dg;

    if (c->n == 1) {
        d = malloc(sizeof *d);
        dw = malloc(sizeof *dw);
        dg = malloc(sizeof *dg);
        if (!d || !dw || !dg) {
            free(d);
            free(dw);
            free(dg);
            return NULL;
        }
        d[0] = c->pts[0];
        dw[0] = curve_w(c, 0);
        dg[0] = curve_d(c, 0);
        *m = 1;
        *wd = dw;
        *dd = dg;
        return d;
    }
    d = malloc(((c->n - 1) * k + 1) * sizeof *d);
    dw = malloc(((c->n - 1) * k + 1) * sizeof *dw);
    dg = malloc(((c->n - 1) * k + 1) * sizeof *dg);
    if (!d || !dw || !dg) {
        free(d);
        free(dw);
        free(dg);
        return NULL;
    }
    for (i = 0; i + 1 < c->n; i++) {
        size_t s;
        for (s = 0; s < k; s++) {
            double f = (double)s / (double)k;
            d[out].x = c->pts[i].x + f * (c->pts[i + 1].x - c->pts[i].x);
            d[out].y = c->pts[i].y + f * (c->pts[i + 1].y - c->pts[i].y);
            dw[out] = curve_w(c, i) + f * (curve_w(c, i + 1) - curve_w(c, i));
            dg[out] = curve_d(c, f < 0.5 ? i : i + 1);
            out++;
        }
    }
    d[out] = c->pts[c->n - 1];
    dw[out] = curve_w(c, c->n - 1);
    dg[out] = curve_d(c, c->n - 1);
    out++;
    *m = out;
    *wd = dw;
    *dd = dg;
    return d;
}

/* Weighted mean point distance of the best alignment of `pat` onto some
 * stretch of `txt` (subsequence DTW: free start and end inside txt). Every
 * matched pair costs distance * weight, where the weight is the mean of the
 * two points' weights (raised for a same-domain noun/verb pair), and the path is normalized by the sum of the weights. */
static double subsequence_dtw(const Point *pat, const double *pw,
                              const unsigned char *pd, size_t m,
                              const Point *txt, const double *tw,
                              const unsigned char *td, size_t t)
{
    double *cost = malloc(2 * t * sizeof *cost);
    double *len = malloc(2 * t * sizeof *len);
    double *pc, *cc, best = 1e300;
    double *pl, *cl;
    size_t i, j;

    if (!cost || !len) {
        free(cost);
        free(len);
        return 1e9;
    }
    pc = cost;       cc = cost + t;
    pl = len;        cl = len + t;

    for (i = 0; i < m; i++) {
        for (j = 0; j < t; j++) {
            double w = pair_weight(pw[i], pd[i], tw[j], td[j]);
            double c = w * pair_dist(pat[i], pd[i], txt[j], td[j]);
            double bc = 0.0;
            double bl = 0.0;
            if (i > 0) {                      /* otherwise: free start */
                bc = pc[j];  bl = pl[j];                              /* pattern advances */
                if (j > 0 && pc[j - 1] < bc) { bc = pc[j - 1]; bl = pl[j - 1]; }  /* both */
                if (j > 0 && cc[j - 1] < bc) { bc = cc[j - 1]; bl = cl[j - 1]; }  /* text advances */
            }
            cc[j] = bc + c;
            cl[j] = bl + w;
        }
        { double *tc = pc; pc = cc; cc = tc; }
        { double *tl = pl; pl = cl; cl = tl; }
    }
    for (j = 0; j < t; j++) {
        double norm = pc[j] / pl[j];
        if (norm < best)
            best = norm;
    }
    free(cost);
    free(len);
    return best;
}

static double polyline_one_way(const Curve *pat, const Curve *txt)
{
    size_t m = 0, t = 0;
    double *pw = NULL, *tw = NULL;
    unsigned char *pd = NULL, *td = NULL;
    Point *p = densify(pat, &m, &pw, &pd);
    Point *q = densify(txt, &t, &tw, &td);
    double d;

    if (!p || !q) {
        free(p);
        free(q);
        free(pw);
        free(tw);
        free(pd);
        free(td);
        return 1e9;
    }
    d = subsequence_dtw(p, pw, pd, m, q, tw, td, t);
    free(p);
    free(q);
    free(pw);
    free(tw);
    free(pd);
    free(td);
    return d;
}

static double legacy_polyline_similarity(const Curve *a, const Curve *b)
{
    double d;

    if (!a || !b || a->n == 0 || b->n == 0)
        return 0.0;
    if (a->n_ctrl < b->n_ctrl)
        d = polyline_one_way(a, b);
    else if (b->n_ctrl < a->n_ctrl)
        d = polyline_one_way(b, a);
    else
        d = 0.5 * (polyline_one_way(a, b) + polyline_one_way(b, a));
    return exp(-d / CURVE_SIMILARITY_SCALE);
}

/* ---------- word-level semantic scoring ----------
 *
 * The chart is a 2-D semantic embedding: words with a related meaning sit
 * close together (doctor/nurse/medicine ~10 units apart, dog/cat ~16), so
 * the natural unit of comparison is the WORD (control point), not a sampled
 * point of the spline between two words. curve_similarity() and
 * polyline_similarity() therefore work on the control points only:
 *
 *   1. word-to-word similarity  s = exp(-d / CURVE_WORD_SIGMA): a sharp
 *      kernel on the chart distance, with a same-domain boost, an exact-text
 *      match for unknown words (names, ...) and a low ceiling for any pair
 *      that involves an unknown word of different text;
 *   2. soft coverage (order-free "soft bag of words"): every word is paired
 *      with its best partner in the other phrase, so extra filler words,
 *      paraphrases and reordering do not wreck the score;
 *   3. ordered soft alignment (a soft longest-common-subsequence found by
 *      dynamic programming), which rewards matched words appearing in the
 *      same order.
 *
 * Function words ("the", "of", "și", ...) get a low importance, nouns and
 * verbs a high one (the CURVE_WEIGHT_* values squared). The cost is
 * O(na*nb) with na, nb = number of words, instead of 128 resampled points
 * (curve) or a 4x-densified DTW (polyline).
 *
 * Tried and rejected on a benchmark of paraphrase pairs: cosine similarity
 * of the phrase centroid seen from the middle of the chart, and Gaussian
 * distance between centroids (both lowered AUC from 0.981 to 0.95-0.97: the
 * chart encodes meaning by proximity, not by direction), the spline-shape
 * term of the old curve_similarity() and the old densified DTW (no gain).
 */

#define CURVE_WORD_SIGMA     50.0  /* chart units: s(d) = exp(-d/sigma)     */
#ifndef CURVE_DIFF_SHARPEN
#define CURVE_DIFF_SHARPEN   2.0   /* exponent on s of two different words  */
#endif
#ifndef CURVE_POLY_ORDER
#define CURVE_POLY_ORDER     0.6   /* weight of the ordered alignment       */
#endif
#define CURVE_WORD_FLOOR     0.10  /* s below this counts as no match       */
#define CURVE_DOMAIN_CLOSER  1.50  /* same-domain noun/verb pair: d / this  */
#define CURVE_FUNCTION_SCALE 0.50  /* importance factor of function words   */
#define CURVE_UNKNOWN_MAXSIM 0.15  /* ceiling for unknown-vs-other pairs    */
#define CURVE_STEM_MIN       4     /* unknown words: shared prefix >= this  */
#define CURVE_STEM_RATIO     7     /* ... and >= 70% of the shorter word    */
#define CURVE_STEM_SIM       0.90  /* similarity of two forms of one stem   */
#define CURVE_SURFACE_WEIGHT 0.10  /* known words: two forms of the SAME entry
                                    * (scoate/scoata/scos) score 1 - this *
                                    * (1 - shared-prefix share of the longer) */
#ifndef CURVE_POLY_REVERSE
#define CURVE_POLY_REVERSE   0.50  /* weight of "long covered by short"     */
#endif

/* Contrast (opposite poles). The chart puts opposites on opposite sides of
 * its middle: happy/sad, good/bad, hot/cold, big/small and male/female words
 * (king/queen, man/woman) are 750..1000 units apart, far out from the centre
 * and in opposite directions. A content word that has no counterpart in the
 * other phrase, and whose best "partner" among the other phrase's unmatched
 * words is such an opposite, counts as a contradiction: the score is divided
 * by 1 + CURVE_CONTRAST_STRENGTH * (opposed share of the importance). */
#define CURVE_CHART_CENTER     425.0 /* middle of the chart                  */
#define CURVE_OPPOSE_RADIUS    250.0 /* both words at least this far out     */
#define CURVE_OPPOSE_COS       0.60  /* direction cosine below -this         */
#define CURVE_OPPOSE_DIST      500.0 /* and at least this far apart          */
#define CURVE_LEFTOVER_SIM     0.35  /* "has no counterpart": best s below   */
#define CURVE_ALT_SCALE        0.95  /* a sense other than the first one     */
#define CURVE_NEG_SIM          0.50  /* pairs at least this similar are      */
                                     /* checked for opposite polarity        */
#ifndef CURVE_NEG_SHARE
#define CURVE_NEG_SHARE        0.50  /* a negated verb counts as this share  */
#endif                               /* of the phrase being contradicted     */
#ifndef CURVE_CONTRAST_STRENGTH
#define CURVE_CONTRAST_STRENGTH 2.0
#endif

#define WD_STACK 64

typedef struct {
    double x, y;
    double imp;              /* importance of the word                    */
    unsigned char dom;       /* domain id, DOMAIN_UNKNOWN = unknown word  */
    const char *txt;         /* word as written, or NULL                  */
    double r, ux, uy;        /* distance and direction from chart centre  */
    int fn;                  /* 1 = function word                         */
    char key[48];            /* folded lowercase text of the word         */
    unsigned long long la, lb; /* cross-sense links this word is an end of */
    unsigned long long tp;     /* topics (WORD_TOPICS) it belongs to       */
    unsigned int eid;        /* vector id: entry + 1, or a vocabulary id (see Curve.eid) */
    const unsigned int *alt; /* other senses, NULL = none (see Curve.alt) */
    unsigned char flag;      /* CURVE_FLAG_*                              */
    unsigned char verb;      /* 1 = can be a verb (unknown words too)     */
    unsigned char edge;      /* 1 = may not start or end a segment        */
    unsigned char nn, vv;    /* noun / verb for the segment condition; both */
                             /* 1 when the parts of speech are not known  */
} Wd;

static const char *const FN_WORDS[] = {
    "a", "aber", "ai", "al", "ale", "am", "an", "and", "are", "as", "at", "au", "auch", "aus",
    "aux", "avec", "avez", "avons", "az", "azok", "be", "been", "bei", "bis", "bist", "but",
    "by", "ca", "can", "ce", "ces", "cette", "chez", "con", "csak", "cu", "că", "d", "dans",
    "dar", "das", "dass", "de", "dein", "del", "dem", "denn", "der", "des", "desde", "dich",
    "did", "dir", "do", "does", "donc", "du", "durch", "e", "egy", "ei", "ein", "eine", "einem",
    "einen", "einer", "eines", "el", "ella", "ellas", "elle", "elles", "ellos", "en", "entre",
    "er", "eres", "es", "est", "esta", "estan", "este", "estoy", "está", "están", "et", "etes",
    "euch", "ez", "ezek", "fel", "for", "from", "für", "gegen", "ha", "haben", "had",
    "han", "has", "hasta", "hatte", "have", "hay", "he", "hemos", "her", "his", "hogy", "i",
    "ich", "if", "ihm", "ihn", "ihnen", "ihr", "il", "ils", "im", "in", "intre", "is", "ist",
    "it", "its", "itt", "j", "je", "kein", "keine", "kell", "ki", "l", "la", "las", "le",
    "lehet", "les", "lesz", "leur", "leurs", "lo", "lor", "los", "lui", "m", "ma", "mai",
    "mais", "mar", "mas", "me", "meg", "mein", "menos", "mes", "mi", "mich", "mir", "mit",
    "mon", "muy", "my", "már", "más", "még", "n", "nach", "ne", "nem", "ni", "nicht", "nincs",
    "noch", "nos", "nosotros", "notre", "nous", "nu", "nuestro", "nur", "o", "ob", "oder", "of",
    "ohne", "ok", "on", "ont", "or", "ott", "ou", "our", "para", "pas", "pe", "pedig", "pentru",
    "pero", "por", "porque", "qu", "que", "qui", "s", "sa", "sans", "sau", "schon", "se",
    "sehr", "sein", "sem", "ses", "she", "si", "sich", "sind", "so", "sobre", "sommes",
    "somos", "sont", "sous", "soy", "su", "suis", "sunt", "sur", "să", "t", "ta", "tambien",
    "también", "te", "tes", "than", "that", "the", "their", "them", "there", "they", "this",
    "ti", "to", "tu", "tú", "uber", "um", "un", "una", "unas", "und", "une", "unos", "uns",
    "unser", "unter", "us", "va", "vagy", "vers", "volt", "von", "vor", "vos", "votre", "vous",
    "vă", "waren", "was", "we", "weil", "wenn", "werden", "were", "will", "wir", "wird", "with",
    "would", "y", "ya", "yo", "you", "your", "zu", "à", "át", "él", "én", "és", "êtes", "îl",
    "în", "între", "über", "ő", "ők", "și", "ți",
};

static int fn_cmp(const void *k, const void *e)
{
    const char *a = (const char *)k, *b = *(const char *const *)e;

    return *a != *b ? (unsigned char)*a - (unsigned char)*b : strcmp(a, b);
}

/* 1 when the word as written is a function word (English or Romanian). */
static int is_function_text(const char *t)
{
    char buf[12];
    size_t i;

    if (!t)
        return 0;
    for (i = 0; t[i]; i++) {
        if (i >= sizeof buf - 1)
            return 0;
        buf[i] = (t[i] >= 'A' && t[i] <= 'Z') ? (char)(t[i] + 32) : t[i];
    }
    buf[i] = '\0';
    return bsearch(buf, FN_WORDS, sizeof FN_WORDS / sizeof *FN_WORDS,
                   sizeof *FN_WORDS, fn_cmp) != NULL;
}

/* ---------- cross-sense links (english_word_links[]) ---------- */

typedef struct {
    int ax, ay, bx, by;      /* chart positions of the two headwords */
    double sim;
} LinkPos;

static LinkPos link_pos[64];
static size_t link_n;
static int link_ready;

/* The words of WORD_TOPICS by chart position, sorted. */
typedef struct { int x, y; unsigned long long m; } TopicPos;

static TopicPos topic_pos[256];
static size_t topic_n;

static size_t topic_lower(int x, int y)
{
    size_t lo = 0, hi = topic_n;

    while (lo < hi) {
        size_t mid = (lo + hi) / 2;

        if (topic_pos[mid].x < x || (topic_pos[mid].x == x && topic_pos[mid].y < y))
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

static void topic_build(void)
{
    size_t t, i;

    topic_n = 0;
    for (t = 0; t < sizeof WORD_TOPICS / sizeof *WORD_TOPICS && t < 64; t++) {
        const char *p = WORD_TOPICS[t].words;

        while (*p) {
            size_t n = strcspn(p, "|");
            const BasicWord *w = find_word_en(p, n);

            p += n + (p[n] == '|');
            if (!w)
                continue;
            i = topic_lower(w->x, w->y);
            if (i >= topic_n || topic_pos[i].x != w->x || topic_pos[i].y != w->y) {
                if (topic_n >= sizeof topic_pos / sizeof *topic_pos)
                    return;
                memmove(topic_pos + i + 1, topic_pos + i, (topic_n - i) * sizeof *topic_pos);
                topic_pos[i].x = w->x;
                topic_pos[i].y = w->y;
                topic_pos[i].m = 0;
                topic_n++;
            }
            topic_pos[i].m |= 1ULL << t;
        }
    }
}

/* Similarity that a common topic gives, 0 = none in common. */
static double topic_sim(unsigned long long a, unsigned long long b)
{
    unsigned long long m = a & b;
    double s = 0.0;
    size_t t;

    for (t = 0; m; t++, m >>= 1)
        if ((m & 1ULL) && WORD_TOPICS[t].sim > s)
            s = WORD_TOPICS[t].sim;
    return s;
}

static void link_build(void)
{
    size_t i;

    link_n = 0;
    for (i = 0; i < ENGLISH_WORD_LINK_COUNT && link_n < 64; i++) {
        const BasicWord *a = find_word_en(english_word_links[i].a,
                                          strlen(english_word_links[i].a));
        const BasicWord *b = find_word_en(english_word_links[i].b,
                                          strlen(english_word_links[i].b));
        if (!a || !b)
            continue;
        link_pos[link_n].ax = a->x;
        link_pos[link_n].ay = a->y;
        link_pos[link_n].bx = b->x;
        link_pos[link_n].by = b->y;
        link_pos[link_n].sim = english_word_links[i].sim;
        link_n++;
    }
    topic_build();
    link_ready = 1;
}

/* Lowercase, diacritics-free copy of an unknown word, for comparing
 * inflected forms of the same word (scoate / scoată / Scoata). */
static void fold_key(const char *t, char *key, size_t cap)
{
    static const struct { const char *u; char c; } F[] = {
        {"\xc4\x83", 'a'}, {"\xc4\x82", 'a'}, {"\xc3\xa2", 'a'},
        {"\xc3\x82", 'a'}, {"\xc3\xae", 'i'}, {"\xc3\x8e", 'i'},
        {"\xc8\x99", 's'}, {"\xc8\x98", 's'}, {"\xc5\x9f", 's'},
        {"\xc5\x9e", 's'}, {"\xc8\x9b", 't'}, {"\xc8\x9a", 't'},
        {"\xc5\xa3", 't'}, {"\xc5\xa2", 't'}
    };
    size_t n = 0, k;

    for (; *t && n + 1 < cap; t++) {
        unsigned char ch = (unsigned char)*t;
        if (ch >= 'A' && ch <= 'Z') {
            key[n++] = (char)(ch + 32);
        } else if (ch < 0x80) {
            key[n++] = (char)ch;
        } else {
            for (k = 0; k < sizeof F / sizeof *F; k++)
                if (t[1] && (unsigned char)t[0] == (unsigned char)F[k].u[0] &&
                    (unsigned char)t[1] == (unsigned char)F[k].u[1]) {
                    key[n++] = F[k].c;
                    t++;
                    break;
                }
        }
    }
    key[n] = '\0';
}

/* Cross-sense links the word is an end of. */
static void wd_links(Wd *w)
{
    size_t li;

    w->la = w->lb = w->tp = 0;
    if (w->dom == DOMAIN_UNKNOWN)
        return;
    if (!link_ready)
        link_build();
    li = topic_lower((int)w->x, (int)w->y);
    if (li < topic_n && topic_pos[li].x == (int)w->x && topic_pos[li].y == (int)w->y)
        w->tp = topic_pos[li].m;
    for (li = 0; li < link_n; li++) {
        if (link_pos[li].ax == (int)w->x && link_pos[li].ay == (int)w->y)
            w->la |= 1ULL << li;
        if (link_pos[li].bx == (int)w->x && link_pos[li].by == (int)w->y)
            w->lb |= 1ULL << li;
    }
}

/* Distance and direction of the word from the middle of the chart. */
static void wd_pole(Wd *w)
{
    double dx = w->x - CURVE_CHART_CENTER;
    double dy = w->y - CURVE_CHART_CENTER;
    double r = sqrt(dx * dx + dy * dy);

    w->r = w->dom == DOMAIN_UNKNOWN ? 0.0 : r;
    w->ux = r > 1e-9 ? dx / r : 0.0;
    w->uy = r > 1e-9 ? dy / r : 0.0;
}

/* The word taken in its k-th alternative sense; 0 when there is none. */
static int wd_sense(const Wd *a, size_t k, Wd *o)
{
    const BasicWord *b;

    if (!a->alt || k >= CURVE_ALT_MAX || !a->alt[k])
        return 0;
    b = &english_words[a->alt[k] - 1];
    *o = *a;
    o->eid = a->alt[k];
    o->x = b->x;
    o->y = b->y;
    o->dom = word_domain(b);
    wd_links(o);
    wd_pole(o);
    return 1;
}

static int is_blocked_edge(const Curve *c, size_t k);

/* Fills w[0..n_ctrl) with the control points of c. Returns 0 when the curve
 * does not have the layout produced by phrase_to_curve() /
 * phrase_to_polyline() (hand-built curves); the caller then falls back to
 * the point-based scoring. */
static int extract_words(const Curve *c, Wd *w)
{
    size_t k, step;

    pc_init();
    if (c->n_ctrl == 0)
        return 0;
    if (c->n == c->n_ctrl)
        step = 1;
    else if (c->n == (c->n_ctrl - 1) * CURVE_SAMPLES_PER_SEGMENT + 1)
        step = CURVE_SAMPLES_PER_SEGMENT;
    else
        return 0;
    for (k = 0; k < c->n_ctrl; k++) {
        size_t i = k * step;
        double base = curve_w(c, i);
        w[k].x = c->pts[i].x;
        w[k].y = c->pts[i].y;
        w[k].dom = curve_d(c, i);
        w[k].eid = c->eid ? c->eid[k] : 0;
        w[k].txt = c->word ? c->word[k] : NULL;
        w[k].imp = base * base;
        wd_links(&w[k]);
        w[k].alt = c->alt && c->alt[k * CURVE_ALT_MAX]
                   ? c->alt + k * CURVE_ALT_MAX : NULL;
        w[k].flag = c->flag ? c->flag[k] : 0;
        w[k].verb = (w[k].dom == DOMAIN_UNKNOWN && w[k].eid < NAME_ID) ||
                                                       /* may be a verb */
                    (c->pos && (c->pos[k] & CURVE_POS_VERB));
        w[k].key[0] = '\0';
        if (w[k].txt) {
            /* any script; fold_key() alone would leave nothing of an Arabic
             * word, which then would not even match itself */
            size_t tl = strlen(w[k].txt);

            if (tl >= sizeof w[k].key ||
                !lang_normalize(w[k].txt, tl, w[k].key, sizeof w[k].key, 1))
                fold_key(w[k].txt, w[k].key, sizeof w[k].key);
        }
        w[k].fn = c->flag ? (c->flag[k] & CURVE_FLAG_FUNCTION) != 0
                          : w[k].txt && is_function_text(w[k].txt);
        if (w[k].fn)
            w[k].imp *= CURVE_FUNCTION_SCALE;
        w[k].edge = c->word && is_blocked_edge(c, k);
        /* auxiliaries ("am", "sunt", "is") are verbs; function words are
         * never the noun ("nu" is listed as a noun in the dictionary) */
        w[k].nn = !c->pos || (!w[k].fn && (c->pos[k] & CURVE_POS_NOUN));
        w[k].vv = !c->pos || (c->pos[k] & CURVE_POS_VERB);
        wd_pole(&w[k]);
    }
    return 1;
}

/* ---------- word vectors (optional, see phrase_curve.h) ---------- */

/* One L2-normalised row of vec_dim floats per dictionary entry; vec_ok[i] is
 * 0 for entries without a vector (they keep the chart distance). */
static float         *vec_data;
static unsigned char *vec_ok;
static size_t         vec_dim;
static size_t         vec_have;
static int            vec_auto = 1;   /* 1: use the embedded vectors on first
                                       * use, if nothing else was loaded */
static uint32_t       vec_hash;       /* CRC-32 of the loaded rows (the space) */

/* Vocabulary: vectors for words without a dictionary entry, int8 rows in the
 * same space as the rows above (see phrase_vocab_load_mem). */
#define VOC_MAX_WORDS 16000000u
static char          *voc_keys;       /* folded keys, back to back             */
static uint32_t      *voc_off;        /* voc_n + 1 offsets into voc_keys       */
static signed char   *voc_q;          /* voc_n rows of voc_dim int8 values     */
static float         *voc_scale;      /* per row, makes the row unit length;
                                       * 0 = unusable row                      */
static size_t         voc_n, voc_dim;
static uint32_t       voc_hash;       /* vec_hash it was built for, 0 = any    */
static int            voc_auto = 1;   /* 1: use the embedded vocabulary on
                                       * first use (PHRASE_VOCAB_EMBED)        */

static void vec_ensure_nl(void);
static int  vocab_load_embedded_nl(void);

static unsigned rd_u32(const unsigned char *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) |
           ((unsigned)p[3] << 24);
}

static float rd_f32(const unsigned char *p)
{
    unsigned u = rd_u32(p);
    float f;

    memcpy(&f, &u, sizeof f);
    return f;
}

/* CRC-32 (the zlib one), ties a vocabulary to the vectors it was built for. */
static uint32_t crc32_buf(const unsigned char *p, size_t n)
{
    uint32_t t[256], c;
    size_t i;
    int k;

    for (i = 0; i < 256; i++) {
        c = (uint32_t)i;
        for (k = 0; k < 8; k++)
            c = (c & 1u) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        t[i] = c;
    }
    c = 0xFFFFFFFFu;
    for (i = 0; i < n; i++)
        c = t[(c ^ p[i]) & 0xFFu] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

static void vocab_unload_nl(void)
{
    lookup_gen++;                  /* called by every load / unload */
    free(voc_keys);
    free(voc_off);
    free(voc_q);
    free(voc_scale);
    voc_keys = NULL;
    voc_off = NULL;
    voc_q = NULL;
    voc_scale = NULL;
    voc_n = voc_dim = 0;
    voc_hash = 0;
    voc_auto = 0;              /* asked for no vocabulary: none, also later */
}

size_t phrase_vocab_size(void)
{
    pc_init();
    return voc_n;
}

static void vec_unload_nl(void)
{
    free(vec_data);
    free(vec_ok);
    vec_data = NULL;
    vec_ok = NULL;
    vec_dim = vec_have = 0;
    vec_hash = 0;
    vec_auto = 0;              /* asked for no vectors: chart distance only */
    vocab_unload_nl();         /* a vocabulary needs the vectors it was made for */
}

int phrase_vectors_dim(void)
{
    pc_init();
    return (int)vec_dim;
}

double phrase_vectors_coverage(void)
{
    pc_init();
    return vec_dim ? (double)vec_have / (double)ENGLISH_WORD_COUNT : 0.0;
}

/* Format "PCV1" (little endian):
 *   0  "PCV1"
 *   4  u32 dim            (1..4096)
 *   8  u32 count          (must be ENGLISH_WORD_COUNT)
 *  12  u32 dtype          0 = float32 rows, 1 = int8 rows with a float32
 *                         scale in front of each row (value = q * scale)
 *  16  rows
 * A row of zeros means "no vector for this entry". */
static int vec_load_mem_nl(const void *data, size_t size)
{
    const unsigned char *p = data;
    unsigned dim, count, dtype;
    size_t i, k, row_bytes, have = 0;
    float *vd;
    unsigned char *ok;

    if (!data || size < 16 || memcmp(p, "PCV1", 4) != 0)
        return -1;
    dim = rd_u32(p + 4);
    count = rd_u32(p + 8);
    dtype = rd_u32(p + 12);
    if (dim < 1 || dim > 4096 || count != ENGLISH_WORD_COUNT || dtype > 1)
        return -1;
    row_bytes = dtype == 0 ? (size_t)dim * 4 : 4 + (size_t)dim;
    if (size - 16 < (size_t)count * row_bytes)
        return -1;
    vd = malloc((size_t)count * dim * sizeof *vd);
    ok = calloc(count, 1);
    if (!vd || !ok) {
        free(vd);
        free(ok);
        return -1;
    }
    for (i = 0; i < count; i++) {
        const unsigned char *r = p + 16 + i * row_bytes;
        float *o = vd + i * dim;
        double norm = 0.0;

        if (dtype == 0) {
            for (k = 0; k < dim; k++)
                o[k] = rd_f32(r + 4 * k);
        } else {
            float scale = rd_f32(r);

            for (k = 0; k < dim; k++)
                o[k] = (float)(signed char)r[4 + k] * scale;
        }
        for (k = 0; k < dim; k++) {
            if (!(o[k] == o[k]))              /* NaN: reject the row */
                o[k] = 0.0f;
            norm += (double)o[k] * o[k];
        }
        if (norm < 1e-12) {
            memset(o, 0, dim * sizeof *o);
            continue;
        }
        norm = 1.0 / sqrt(norm);
        for (k = 0; k < dim; k++)
            o[k] = (float)(o[k] * norm);
        ok[i] = 1;
        have++;
    }
    free(vec_data);
    free(vec_ok);
    vec_data = vd;
    vec_ok = ok;
    vec_dim = dim;
    vec_have = have;
    vec_hash = crc32_buf(p + 16, (size_t)count * row_bytes);
    vec_auto = 0;
    /* a vocabulary made for other vectors would give meaningless cosines */
    if (voc_n && (voc_dim != vec_dim || (voc_hash && voc_hash != vec_hash)))
        vocab_unload_nl();
    return 0;
}

int phrase_vectors_load(const char *path)
{
    FILE *f;
    long len;
    unsigned char *buf;
    int rc;

    if (!path || !(f = fopen(path, "rb")))
        return -1;
    if (fseek(f, 0, SEEK_END) != 0 || (len = ftell(f)) < 16 ||
        fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    buf = malloc((size_t)len);
    if (!buf || fread(buf, 1, (size_t)len, f) != (size_t)len) {
        free(buf);
        fclose(f);
        return -1;
    }
    fclose(f);
    rc = phrase_vectors_load_mem(buf, (size_t)len);
    free(buf);
    return rc;
}

static int vec_load_embedded_nl(void)
{
#ifndef PHRASE_VECTORS_NO_EMBED
    return vec_load_mem_nl(phrase_vectors_embedded,
                           sizeof phrase_vectors_embedded);
#else
    return -1;
#endif
}

/* Run by the one-time initialisation, and by a vocabulary load (with the
 * configuration lock held): when no vectors were loaded and none were
 * switched off with phrase_vectors_unload(), load the embedded ones, once;
 * likewise the embedded vocabulary. */
static void vec_ensure_nl(void)
{
    if (vec_auto && !vec_data) {
        vec_auto = 0;                       /* try only once */
        (void)vec_load_embedded_nl();
    }
#ifdef PHRASE_VOCAB_EMBED
    if (voc_auto && !voc_n && vec_data) {
        voc_auto = 0;                       /* try only once */
        (void)vocab_load_embedded_nl();
    }
#endif
}

/* Format "PCW1" (little endian), made by tools/build_vectors.py:
 *   0  "PCW1"
 *   4  u32 dim       same as the dictionary vectors
 *   8  u32 count     number of words, 1..VOC_MAX_WORDS
 *  12  u32 hash      CRC-32 of the row bytes of the PCV1 file it was built
 *                    with (0 = do not check)
 *  16  u32 kbytes    size of the key blob
 *  20  u32 off[count + 1]   offsets into the key blob, off[0] = 0,
 *                           off[count] = kbytes
 *      key blob: the folded keys, back to back, sorted by byte value
 *      count rows of (float32 scale, int8 q[dim]); the row is q * scale and
 *      has unit length */
static int vocab_load_mem_nl(const void *data, size_t size)
{
    const unsigned char *p = data, *rows;
    uint32_t count, dim, hash, kbytes;
    size_t i, k, off_bytes, row_bytes, avail;
    char *keys = NULL;
    uint32_t *off = NULL;
    signed char *q = NULL;
    float *scale = NULL;

    if (!data || size < 20 || memcmp(p, "PCW1", 4) != 0)
        return -1;
    dim = rd_u32(p + 4);
    count = rd_u32(p + 8);
    hash = rd_u32(p + 12);
    kbytes = rd_u32(p + 16);
    if (count == 0 || count > VOC_MAX_WORDS || dim < 1 || dim > 4096)
        return -1;
    vec_ensure_nl();               /* the dictionary vectors define the space */
    if (!vec_data || dim != vec_dim || (hash && hash != vec_hash))
        return -2;
    off_bytes = ((size_t)count + 1) * 4;
    row_bytes = 4 + (size_t)dim;
    avail = size - 20;
    if (avail < off_bytes)
        return -1;
    avail -= off_bytes;
    if (avail < kbytes)
        return -1;
    avail -= kbytes;
    if (avail / row_bytes < count)
        return -1;
    keys = malloc((size_t)kbytes + 1);
    off = malloc(off_bytes);
    q = malloc((size_t)count * dim);
    scale = malloc((size_t)count * sizeof *scale);
    if (!keys || !off || !q || !scale)
        goto fail;
    for (i = 0; i <= count; i++)
        off[i] = rd_u32(p + 20 + 4 * i);
    if (off[0] != 0 || off[count] != kbytes)
        goto fail;
    for (i = 0; i < count; i++)
        if (off[i + 1] < off[i])
            goto fail;
    memcpy(keys, p + 20 + off_bytes, kbytes);
    rows = p + 20 + off_bytes + kbytes;
    for (i = 0; i < count; i++) {
        const unsigned char *r = rows + i * row_bytes;
        float s = rd_f32(r);

        scale[i] = (s > 0.0f && s < 1e30f) ? s : 0.0f;   /* NaN, <= 0, inf */
        for (k = 0; k < dim; k++)
            q[i * dim + k] = (signed char)r[4 + k];
    }
    vocab_unload_nl();
    voc_keys = keys;
    voc_off = off;
    voc_q = q;
    voc_scale = scale;
    voc_n = count;
    voc_dim = dim;
    voc_hash = hash;
    voc_auto = 0;
    return 0;
fail:
    free(keys);
    free(off);
    free(q);
    free(scale);
    return -1;
}

int phrase_vocab_load(const char *path)
{
    FILE *f;
    long len;
    unsigned char *buf;
    int rc;

    if (!path || !(f = fopen(path, "rb")))
        return -1;
    if (fseek(f, 0, SEEK_END) != 0 || (len = ftell(f)) < 20 ||
        fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    buf = malloc((size_t)len);
    if (!buf || fread(buf, 1, (size_t)len, f) != (size_t)len) {
        free(buf);
        fclose(f);
        return -1;
    }
    fclose(f);
    rc = phrase_vocab_load_mem(buf, (size_t)len);
    free(buf);
    return rc;
}

static int vocab_load_embedded_nl(void)
{
#ifdef PHRASE_VOCAB_EMBED
    return vocab_load_mem_nl(phrase_vocab_embedded,
                             sizeof phrase_vocab_embedded);
#else
    return -1;
#endif
}

/* ---------- public configuration functions and initialisation ---------- */

/* Serialised with each other and with the one-time initialisation. */
void phrase_vectors_unload(void)
{
    pc_lock();
    vec_unload_nl();
    pc_unlock();
}

void phrase_vocab_unload(void)
{
    pc_lock();
    vocab_unload_nl();
    pc_unlock();
}

int phrase_vectors_load_mem(const void *data, size_t size)
{
    int rc;

    pc_lock();
    rc = vec_load_mem_nl(data, size);
    pc_unlock();
    return rc;
}

int phrase_vectors_load_embedded(void)
{
    int rc;

    pc_lock();
    rc = vec_load_embedded_nl();
    pc_unlock();
    return rc;
}

int phrase_vocab_load_mem(const void *data, size_t size)
{
    int rc;

    pc_lock();
    rc = vocab_load_mem_nl(data, size);
    pc_unlock();
    return rc;
}

int phrase_vocab_load_embedded(void)
{
    int rc;

    pc_lock();
    rc = vocab_load_embedded_nl();
    pc_unlock();
    return rc;
}

/* The one-time initialisation: builds everything that used to be built
 * lazily. The thread that wins the race does the work (holding the
 * configuration lock); the others wait until it is done. Nothing called from
 * here may call pc_init(): it would wait for itself. */
static void pc_init_slow(void)
{
    size_t i;
    int L;

    if (!pc_acas(&pc_state, 0, 1)) {
        while (pc_aload(&pc_state) != 2)
            pc_yield();
        return;
    }
    pc_lock();
    if (!hash_ready)
        build_index();                       /* English headwords */
    for (L = 1; L < L_COUNT; L++)            /* the other languages */
        if (!lang_ready[L])
            lang_build((Lang)L);
    if (!link_ready)
        link_build();                        /* needs the hash table */
    alias_build();
    read_build();
    name_build();
    fix_sub_build();
    for (L = 0; L < L_COUNT; L++)
        expr_build((Lang)L);
    for (i = 0; i < ENGLISH_WORD_COUNT; i++) {   /* per-entry caches */
        (void)entry_is_stopword(&english_words[i]);
        (void)word_domain(&english_words[i]);
    }
    vec_ensure_nl();                         /* embedded vectors / vocabulary */
    pc_unlock();
    pc_astore(&pc_state, 2);
}

void phrase_curve_init(void)
{
    pc_init();
}

int phrase_alias_add(const char *word, const char *headword, const char *lang)
{
    Lang L;
    int rc;

    if (!word || !headword)
        return -1;
    pc_init();
    L = resolve_lang(word, lang);
    pc_lock();
    rc = alias_add_nl(L, word, headword);
    pc_unlock();
    return rc;
}

/* Dot product in 8 lanes: the compiler may not reorder a plain float sum. */
PC_HOT static float dot_f(const float *PC_RESTRICT x, const float *PC_RESTRICT y, size_t n)
{
    float l[8] = { 0 };
    size_t k, j;

    for (k = 0; k + 8 <= n; k += 8)
        for (j = 0; j < 8; j++)
            l[j] += x[k + j] * y[k + j];
    for (; k < n; k++)
        l[0] += x[k] * y[k];
    return (l[0] + l[4]) + (l[1] + l[5]) + (l[2] + l[6]) + (l[3] + l[7]);
}

PC_HOT static float dot_fq(const float *PC_RESTRICT x, const signed char *PC_RESTRICT y, size_t n)
{
    float l[8] = { 0 };
    size_t k, j;

    for (k = 0; k + 8 <= n; k += 8)
        for (j = 0; j < 8; j++)
            l[j] += x[k + j] * (float)y[k + j];
    for (; k < n; k++)
        l[0] += x[k] * (float)y[k];
    return (l[0] + l[4]) + (l[1] + l[5]) + (l[2] + l[6]) + (l[3] + l[7]);
}

/* Cosine of two entries (rows are unit length): the dot product. */
static double vec_cos(size_t ea, size_t eb)
{
    return (double)dot_f(vec_data + ea * vec_dim, vec_data + eb * vec_dim, vec_dim);
}

/* ---------- vocabulary lookup ---------- */

/* Folded key of a word: lowercase, no diacritics. The rules, and the table
 * (printed by `python3 tools/vocab_key.py --c-table`), are those of
 * normalize_key() in tools/vocab_key.py, which builds the vocabulary. */
static const struct { unsigned short cp; char s[3]; } VK_TAB[] = {
    {0x00C0, "a"}, {0x00C1, "a"}, {0x00C2, "a"}, {0x00C3, "a"}, {0x00C4, "a"}, {0x00C5, "a"},
    {0x00C6, "ae"}, {0x00C7, "c"}, {0x00C8, "e"}, {0x00C9, "e"}, {0x00CA, "e"}, {0x00CB, "e"},
    {0x00CC, "i"}, {0x00CD, "i"}, {0x00CE, "i"}, {0x00CF, "i"}, {0x00D0, "d"}, {0x00D1, "n"},
    {0x00D2, "o"}, {0x00D3, "o"}, {0x00D4, "o"}, {0x00D5, "o"}, {0x00D6, "o"}, {0x00D8, "o"},
    {0x00D9, "u"}, {0x00DA, "u"}, {0x00DB, "u"}, {0x00DC, "u"}, {0x00DD, "y"}, {0x00DE, "th"},
    {0x00DF, "ss"}, {0x00E0, "a"}, {0x00E1, "a"}, {0x00E2, "a"}, {0x00E3, "a"}, {0x00E4, "a"},
    {0x00E5, "a"}, {0x00E6, "ae"}, {0x00E7, "c"}, {0x00E8, "e"}, {0x00E9, "e"}, {0x00EA, "e"},
    {0x00EB, "e"}, {0x00EC, "i"}, {0x00ED, "i"}, {0x00EE, "i"}, {0x00EF, "i"}, {0x00F0, "d"},
    {0x00F1, "n"}, {0x00F2, "o"}, {0x00F3, "o"}, {0x00F4, "o"}, {0x00F5, "o"}, {0x00F6, "o"},
    {0x00F8, "o"}, {0x00F9, "u"}, {0x00FA, "u"}, {0x00FB, "u"}, {0x00FC, "u"}, {0x00FD, "y"},
    {0x00FE, "th"}, {0x00FF, "y"}, {0x0100, "a"}, {0x0101, "a"}, {0x0102, "a"}, {0x0103, "a"},
    {0x0104, "a"}, {0x0105, "a"}, {0x0106, "c"}, {0x0107, "c"}, {0x0108, "c"}, {0x0109, "c"},
    {0x010A, "c"}, {0x010B, "c"}, {0x010C, "c"}, {0x010D, "c"}, {0x010E, "d"}, {0x010F, "d"},
    {0x0110, "d"}, {0x0111, "d"}, {0x0112, "e"}, {0x0113, "e"}, {0x0114, "e"}, {0x0115, "e"},
    {0x0116, "e"}, {0x0117, "e"}, {0x0118, "e"}, {0x0119, "e"}, {0x011A, "e"}, {0x011B, "e"},
    {0x011C, "g"}, {0x011D, "g"}, {0x011E, "g"}, {0x011F, "g"}, {0x0120, "g"}, {0x0121, "g"},
    {0x0122, "g"}, {0x0123, "g"}, {0x0124, "h"}, {0x0125, "h"}, {0x0126, "h"}, {0x0127, "h"},
    {0x0128, "i"}, {0x0129, "i"}, {0x012A, "i"}, {0x012B, "i"}, {0x012C, "i"}, {0x012D, "i"},
    {0x012E, "i"}, {0x012F, "i"}, {0x0130, "i"}, {0x0131, "i"}, {0x0132, "ij"}, {0x0133, "ij"},
    {0x0134, "j"}, {0x0135, "j"}, {0x0136, "k"}, {0x0137, "k"}, {0x0138, "k"}, {0x0139, "l"},
    {0x013A, "l"}, {0x013B, "l"}, {0x013C, "l"}, {0x013D, "l"}, {0x013E, "l"}, {0x013F, "l"},
    {0x0140, "l"}, {0x0141, "l"}, {0x0142, "l"}, {0x0143, "n"}, {0x0144, "n"}, {0x0145, "n"},
    {0x0146, "n"}, {0x0147, "n"}, {0x0148, "n"}, {0x0149, "n"}, {0x014A, "n"}, {0x014B, "n"},
    {0x014C, "o"}, {0x014D, "o"}, {0x014E, "o"}, {0x014F, "o"}, {0x0150, "o"}, {0x0151, "o"},
    {0x0152, "oe"}, {0x0153, "oe"}, {0x0154, "r"}, {0x0155, "r"}, {0x0156, "r"}, {0x0157, "r"},
    {0x0158, "r"}, {0x0159, "r"}, {0x015A, "s"}, {0x015B, "s"}, {0x015C, "s"}, {0x015D, "s"},
    {0x015E, "s"}, {0x015F, "s"}, {0x0160, "s"}, {0x0161, "s"}, {0x0162, "t"}, {0x0163, "t"},
    {0x0164, "t"}, {0x0165, "t"}, {0x0166, "t"}, {0x0167, "t"}, {0x0168, "u"}, {0x0169, "u"},
    {0x016A, "u"}, {0x016B, "u"}, {0x016C, "u"}, {0x016D, "u"}, {0x016E, "u"}, {0x016F, "u"},
    {0x0170, "u"}, {0x0171, "u"}, {0x0172, "u"}, {0x0173, "u"}, {0x0174, "w"}, {0x0175, "w"},
    {0x0176, "y"}, {0x0177, "y"}, {0x0178, "y"}, {0x0179, "z"}, {0x017A, "z"}, {0x017B, "z"},
    {0x017C, "z"}, {0x017D, "z"}, {0x017E, "z"}, {0x017F, "s"}, {0x01A0, "o"}, {0x01A1, "o"},
    {0x01AF, "u"}, {0x01B0, "u"}, {0x01CD, "a"}, {0x01CE, "a"}, {0x01CF, "i"}, {0x01D0, "i"},
    {0x01D1, "o"}, {0x01D2, "o"}, {0x01D3, "u"}, {0x01D4, "u"}, {0x01D5, "u"}, {0x01D6, "u"},
    {0x01D7, "u"}, {0x01D8, "u"}, {0x01D9, "u"}, {0x01DA, "u"}, {0x01DB, "u"}, {0x01DC, "u"},
    {0x01DE, "a"}, {0x01DF, "a"}, {0x01E0, "a"}, {0x01E1, "a"}, {0x01E6, "g"}, {0x01E7, "g"},
    {0x01E8, "k"}, {0x01E9, "k"}, {0x01EA, "o"}, {0x01EB, "o"}, {0x01EC, "o"}, {0x01ED, "o"},
    {0x01F0, "j"}, {0x01F4, "g"}, {0x01F5, "g"}, {0x01F8, "n"}, {0x01F9, "n"}, {0x01FA, "a"},
    {0x01FB, "a"}, {0x0200, "a"}, {0x0201, "a"}, {0x0202, "a"}, {0x0203, "a"}, {0x0204, "e"},
    {0x0205, "e"}, {0x0206, "e"}, {0x0207, "e"}, {0x0208, "i"}, {0x0209, "i"}, {0x020A, "i"},
    {0x020B, "i"}, {0x020C, "o"}, {0x020D, "o"}, {0x020E, "o"}, {0x020F, "o"}, {0x0210, "r"},
    {0x0211, "r"}, {0x0212, "r"}, {0x0213, "r"}, {0x0214, "u"}, {0x0215, "u"}, {0x0216, "u"},
    {0x0217, "u"}, {0x0218, "s"}, {0x0219, "s"}, {0x021A, "t"}, {0x021B, "t"}, {0x021E, "h"},
    {0x021F, "h"}, {0x0226, "a"}, {0x0227, "a"}, {0x0228, "e"}, {0x0229, "e"}, {0x022A, "o"},
    {0x022B, "o"}, {0x022C, "o"}, {0x022D, "o"}, {0x022E, "o"}, {0x022F, "o"}, {0x0230, "o"},
    {0x0231, "o"}, {0x0232, "y"}, {0x0233, "y"},
};

static const char *vk_lookup(unsigned cp)
{
    size_t lo = 0, hi = sizeof VK_TAB / sizeof *VK_TAB;

    while (lo < hi) {
        size_t mid = (lo + hi) / 2;

        if (VK_TAB[mid].cp == cp)
            return VK_TAB[mid].s;
        if (VK_TAB[mid].cp < cp)
            lo = mid + 1;
        else
            hi = mid;
    }
    return NULL;
}

/* Writes the key of the UTF-8 text t[0..tl) to out (NUL terminated) and
 * returns its length; 0 when the text is not valid UTF-8, is empty or does
 * not fit. */
static size_t vocab_key(const char *t, size_t tl, char *out, size_t cap)
{
    size_t i = 0, n = 0;

    while (i < tl) {
        unsigned char c = (unsigned char)t[i];
        unsigned cp;
        size_t len, j;
        const char *m;

        if (c < 0x80) {
            cp = c;
            len = 1;
        } else if (c >= 0xC2 && c <= 0xDF) {
            cp = c & 0x1Fu;
            len = 2;
        } else if (c >= 0xE0 && c <= 0xEF) {
            cp = c & 0x0Fu;
            len = 3;
        } else if (c >= 0xF0 && c <= 0xF4) {
            cp = c & 0x07u;
            len = 4;
        } else {
            return 0;
        }
        if (i + len > tl)
            return 0;
        for (j = 1; j < len; j++) {
            unsigned char cc = (unsigned char)t[i + j];

            if ((cc & 0xC0) != 0x80)
                return 0;
            cp = (cp << 6) | (cc & 0x3Fu);
        }
        if ((len == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) ||
            (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)))
            return 0;
        if (cp < 0x80) {
            if (n + 1 >= cap)
                return 0;
            out[n++] = (char)((cp >= 'A' && cp <= 'Z') ? cp + 32 : cp);
        } else if (cp >= 0x300 && cp <= 0x36F) {
            /* combining mark: dropped */
        } else if ((m = vk_lookup(cp)) != NULL) {
            size_t ml = strlen(m);

            if (n + ml >= cap)
                return 0;
            memcpy(out + n, m, ml);
            n += ml;
        } else if ((cp >= 0x64B && cp <= 0x65F) || cp == 0x670 || cp == 0x640) {
            /* Arabic harakat / tatweel: dropped */
        } else if (cp == 0x622 || cp == 0x623 || cp == 0x625 || cp == 0x671) {
            if (n + 2 >= cap)
                return 0;
            out[n++] = (char)0xD8;               /* alef variants -> U+0627 */
            out[n++] = (char)0xA7;
        } else {
            if (n + len >= cap)
                return 0;
            memcpy(out + n, t + i, len);
            n += len;
        }
        i += len;
    }
    out[n] = '\0';
    return n;
}

/* Vector id of a word that has no dictionary entry, 0 when the vocabulary
 * does not have it. Binary search over the sorted keys. */
static unsigned vocab_find(const char *txt, size_t tl)
{
    char key[128];
    size_t kl, lo = 0, hi = voc_n;

    if (!voc_n)
        return 0;
    kl = vocab_key(txt, tl, key, sizeof key);
    if (!kl)
        return 0;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        size_t ml = voc_off[mid + 1] - voc_off[mid];
        int cmp = memcmp(voc_keys + voc_off[mid], key, ml < kl ? ml : kl);

        if (cmp == 0)
            cmp = ml < kl ? -1 : (ml > kl ? 1 : 0);
        if (cmp == 0)
            return voc_scale[mid] > 0.0f
                   ? (unsigned)(ENGLISH_WORD_COUNT + 1 + mid) : 0;
        if (cmp < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return 0;
}

/* A vector of either kind: a float row of the dictionary vectors, or an int8
 * row of the vocabulary with its scale. */
typedef struct {
    const float *f;
    const signed char *q;
    float scale;
} VecRef;

static int vec_ref(unsigned id, VecRef *r)
{
    if (id == 0 || !vec_data)
        return 0;
    if (id <= ENGLISH_WORD_COUNT) {
        if (!vec_ok[id - 1])
            return 0;
        r->f = vec_data + (size_t)(id - 1) * vec_dim;
        r->q = NULL;
        r->scale = 1.0f;
        return 1;
    }
    id -= ENGLISH_WORD_COUNT + 1;
    if (id >= voc_n || voc_dim != vec_dim || voc_scale[id] <= 0.0f)
        return 0;
    r->f = NULL;
    r->q = voc_q + (size_t)id * vec_dim;
    r->scale = voc_scale[id];
    return 1;
}

/* Cosine of two unit vectors (rows are unit length). */
static double vec_dot(const VecRef *a, const VecRef *b)
{
    size_t k;

    if (a->f && b->f)
        return (double)dot_f(a->f, b->f, vec_dim);
    if (a->f || b->f) {
        const VecRef *fr = a->f ? a : b, *qr = a->f ? b : a;
        return (double)dot_fq(fr->f, qr->q, vec_dim) * qr->scale;
    }
    {
        long acc = 0;

        for (k = 0; k < vec_dim; k++)
            acc += (long)a->q[k] * (long)b->q[k];
        return (double)acc * a->scale * b->scale;
    }
}

static double topic_cos(unsigned a, unsigned b)
{
    VecRef ra, rb;

    return vec_ref(a, &ra) && vec_ref(b, &rb) ? vec_dot(&ra, &rb) : 0.0;
}

/* Chooses among the senses left the one closest to the rest of the phrase. */
static void senses_by_topic(Ctrl *c)
{
    size_t k, j;

    if (!vec_data || c->n < 2)
        return;
    for (k = 0; k < c->n; k++) {
        unsigned *a = c->alt + k * CURVE_ALT_MAX, id[CURVE_ALT_MAX + 1];
        double sc[CURVE_ALT_MAX + 1], best = -1.0;
        size_t n = 0, i, b = 0, m;

        if (!a[0] || !c->eid[k] || c->eid[k] > ENGLISH_WORD_COUNT)
            continue;
        id[n++] = c->eid[k];
        for (i = 0; i < CURVE_ALT_MAX && a[i]; i++)
            id[n++] = a[i];
        for (i = 0; i < n; i++) {
            double t1 = 0.0, t2 = 0.0;
            int seen = 0;

            for (j = 0; j < c->n; j++) {
                double v = 0.0;
                const unsigned *o = c->alt + j * CURVE_ALT_MAX;

                if (j == k || !c->eid[j] || (c->flag[j] & (CURVE_FLAG_FUNCTION | CURVE_FLAG_AUX)) ||
                    (c->eid[j] <= ENGLISH_WORD_COUNT &&
                     entry_is_stopword(&english_words[c->eid[j] - 1])))
                    continue;
                v = topic_cos(id[i], c->eid[j]);
                for (m = 0; m < CURVE_ALT_MAX && o[m]; m++) {
                    double w = 0.9 * topic_cos(id[i], o[m]);

                    if (w > v)
                        v = w;
                }
                seen++;
                if (v > t1) {
                    t2 = t1;
                    t1 = v;
                } else if (v > t2) {
                    t2 = v;
                }
            }
            sc[i] = (seen > 1 ? (t1 + 0.5 * t2) / 1.5 : t1) + (i ? 0.0 : CTX_PRIOR);
            if (sc[i] > best) {
                best = sc[i];
                b = i;
            }
        }
        if (best < CTX_MIN)
            continue;
        if (b) {                                       /* another sense leads */
            const BasicWord *w = &english_words[id[b] - 1];

            c->eid[k] = id[b];
            c->pts[k].x = w->x;
            c->pts[k].y = w->y;
            c->dom[k] = word_domain(w);
            c->kind[k] = word_kind(w);
            c->pos[k] = w->part_of_speach & (CURVE_POS_NOUN | CURVE_POS_VERB);
        }
        for (i = m = 0; i < n; i++)
            if (i != b && best - sc[i] <= CTX_DROP)
                a[m++] = id[i];
        while (m < CURVE_ALT_MAX)
            a[m++] = 0;
    }
}

/* Cosine -> word similarity in [0,1] (the kernel documented in
 * phrase_curve.h, without the chart-only terms). */
static double vec_cos_to_sim(double cs)
{
    double s = (cs - CURVE_VEC_FLOOR) / (1.0 - CURVE_VEC_FLOOR);

    if (s > 1.0)
        s = 1.0;
    if (s <= 0.0)
        return 0.0;
    if (CURVE_VEC_SHARPEN != 1.0)
        s = pow(s, CURVE_VEC_SHARPEN);
    return s;
}

/* Vector similarity of two words of which at least one has no dictionary
 * entry; 0 when either has no vector. */
static double vocab_sim(const Wd *a, const Wd *b)
{
    VecRef ra, rb;

    if (!voc_n || !vec_ref(a->eid, &ra) || !vec_ref(b->eid, &rb))
        return 0.0;
    return vec_cos_to_sim(vec_dot(&ra, &rb));
}

static double oppose(const Wd *a, const Wd *b);

/* Similarity in [0,1] of two words, each in the sense given. */
static int entry_added(unsigned eid)
{
    return eid > ADDED_START && eid <= RO_ONLY_START;
}

static double sense_sim(const Wd *a, const Wd *b)
{
    /* beyond this distance the kernel is under CURVE_WORD_FLOOR anyway */
    static const double cutoff = CURVE_WORD_SIGMA * 2.31; /* ~ ln(1/0.10) */
    double dx = a->x - b->x, dy = a->y - b->y, d, s;
    int ua = a->dom == DOMAIN_UNKNOWN, ub = b->dom == DOMAIN_UNKNOWN;

    if (ua || ub) {
        /* a word without a dictionary entry matches by spelling, and by its
         * vocabulary vector when it has one: the better of the two counts */
        double sv;

        if (a->eid >= NAME_ID && b->eid >= NAME_ID)    /* two names */
            return a->eid == b->eid && strcmp(a->key, b->key) == 0 ? 1.0 : 0.0;
        sv = vocab_sim(a, b);
        if (ua && ub && a->key[0] && b->key[0]) {
            size_t p = 0, la = strlen(a->key), lb = strlen(b->key);
            size_t mn = la < lb ? la : lb, mx = la < lb ? lb : la;

            while (p < mn && a->key[p] == b->key[p])
                p++;
            if (p == la && p == lb)
                return 1.0;               /* the same unknown word */
            /* inflected forms of one word share a long stem
             * (scoate / scoata): partial credit by the shared part */
            if (p >= CURVE_STEM_MIN && p * 10 >= CURVE_STEM_RATIO * mn &&
                !(a->key[0] >= '0' && a->key[0] <= '9')) {
                s = CURVE_STEM_SIM * (double)p / (double)mx;
                s = (s - CURVE_WORD_FLOOR) / (1.0 - CURVE_WORD_FLOOR);
                s = s > 0.0 ? s : 0.0;
                return s > sv ? s : sv;
            }
        }
        d = sqrt(dx * dx + dy * dy) + CURVE_UNKNOWN_PENALTY;
        s = exp(-d / CURVE_WORD_SIGMA);
        if (s > CURVE_UNKNOWN_MAXSIM)
            s = CURVE_UNKNOWN_MAXSIM;
        s = (s - CURVE_WORD_FLOOR) / (1.0 - CURVE_WORD_FLOOR);
        s = s > 0.0 ? s : 0.0;
        return s > sv ? s : sv;
    } else {
        /* both words known: word vectors when both entries have one, the
         * chart distance otherwise */
        int use_vec = vec_data && a->eid && b->eid &&
                      vec_ok[a->eid - 1] && vec_ok[b->eid - 1];
        int same_entry;

        d = sqrt(dx * dx + dy * dy);
        same_entry = use_vec ? a->eid == b->eid : d == 0.0;
        if (same_entry && a->key[0] && b->key[0]) {
            /* same dictionary entry: the exact written form scores best */
            size_t p = 0, la = strlen(a->key), lb = strlen(b->key);
            size_t mn = la < lb ? la : lb, mx = la < lb ? lb : la;

            while (p < mn && a->key[p] == b->key[p])
                p++;
            return 1.0 - CURVE_SURFACE_WEIGHT * (1.0 - (double)p / (double)mx);
        }
        {   /* similarity from the chart: the curated, domain-specific view */
            double dc = d;

            if (a->dom && a->dom == b->dom)
                dc /= CURVE_DOMAIN_CLOSER;    /* same field of use: closer */
            s = 0.0;
            if (dc < cutoff) {
                s = exp(-dc / CURVE_WORD_SIGMA);
                s = (s - CURVE_WORD_FLOOR) / (1.0 - CURVE_WORD_FLOOR);
                if (s > 0.0 && CURVE_DIFF_SHARPEN != 1.0)
                    s = pow(s, CURVE_DIFF_SHARPEN);
                if (s < 0.0)
                    s = 0.0;
            }
        }
        if (use_vec) {
            /* similarity from the word vectors: the general-language view,
             * combined with the chart one (CURVE_VEC_COMBINE) */
            double cs = vec_cos((size_t)a->eid - 1, (size_t)b->eid - 1);
            double sv;

            /* The entries added later were placed on the chart by their word
             * vector, wherever there was room: the vectors decide, and the
             * distance to their other neighbours means nothing. */
            if (entry_added(a->eid) || entry_added(b->eid))
                s = 0.0;
            if (a->dom && a->dom == b->dom)
                cs += CURVE_VEC_DOMAIN_BOOST;     /* same field of use */
            sv = (cs - CURVE_VEC_FLOOR) / (1.0 - CURVE_VEC_FLOOR);
            if (sv > 1.0)
                sv = 1.0;
            if (sv > 0.0) {
                if (CURVE_VEC_SHARPEN != 1.0)
                    sv = pow(sv, CURVE_VEC_SHARPEN);
                /* static vectors put antonyms close together: the chart
                 * knows they are on opposite poles, so damp them (they
                 * then count as unmatched and feed the contradiction logic) */
                sv *= 1.0 - CURVE_VEC_OPPOSE_DAMP * oppose(a, b);
                if (sv < 0.0)
                    sv = 0.0;
            } else {
                sv = 0.0;
            }
#if CURVE_VEC_COMBINE == 0
            s = sv;                                   /* vectors only */
#elif CURVE_VEC_COMBINE == 1
            if (sv > s)                               /* the better of the two */
                s = sv;
#elif CURVE_VEC_COMBINE == 2
            s = 1.0 - (1.0 - s) * (1.0 - sv);         /* noisy-or */
#else
            s = 0.5 * (s + sv);                       /* average */
#endif
        }
        {   /* cross-sense links: related although far apart on the chart */
            unsigned long long m = (a->la & b->lb) | (a->lb & b->la);
            size_t li;
            for (li = 0; m; li++, m >>= 1)
                if ((m & 1ULL) && link_pos[li].sim > s)
                    s = link_pos[li].sim;
            if (a->tp & b->tp) {                  /* courier / mail */
                double t = topic_sim(a->tp, b->tp);

                s = t > s ? t : s;
            }
        }
        return s;
    }
}

/* ---------- words that sound alike ---------- */

#define FIX_MAXCP      32     /* longest word / joined pair considered   */

/* mask: one bit per letter present, for a cheap lower bound of the distance */
typedef struct { unsigned c[FIX_MAXCP]; int n; unsigned mask; } FixKey;

/* A word of the input or of a candidate list: text and folded key. */
typedef struct { const char *t; size_t len; FixKey k; } FixWord;

static unsigned fix_mask(const unsigned *c, int n)
{
    unsigned m = 0;
    int i;

    for (i = 0; i < n; i++)
        m |= 1u << (c[i] & 31u);
    return m;
}

/* Distance cannot be lower than this: every letter that one key has and the
 * other lacks needs its own edit, and no such edit costs less than 0.35. */
static double fix_bound(const FixKey *a, const FixKey *b)
{
    unsigned x = a->mask & ~b->mask, y = b->mask & ~a->mask;
    int nx = 0, ny = 0;

    for (; x; x &= x - 1)
        nx++;
    for (; y; y &= y - 1)
        ny++;
    return 0.35 * (nx > ny ? nx : ny);
}

static void fix_key(const char *t, size_t len, FixKey *k)
{
    char f[128];
    size_t n = len < 60 ? lang_normalize(t, len, f, sizeof f, 1) : 0, i = 0;

    k->n = 0;
    while (i < n && k->n < FIX_MAXCP) {
        int l;
        unsigned cp = utf8_decode(f + i, n - i, &l);
        i += (size_t)l;
        if (cp != ' ' && cp != '-' && cp != '\'')
            k->c[k->n++] = cp;
    }
    k->mask = fix_mask(k->c, k->n);
}

static double fix_sub_slow(unsigned a, unsigned b)
{
    static const char *const NEAR[] = { "bp", "dt", "gc", "gk", "ck", "vf",
                                        "zs", "js", "iy" };
    static const char *const MID[] = { "bd", "mn", "bv", "pt", "lr", "cq" };
    size_t i;

    if (a == b)
        return 0.0;
    if (a >= 128 || b >= 128)
        return 1.0;
    for (i = 0; i < sizeof NEAR / sizeof *NEAR; i++)
        if (strchr(NEAR[i], (int)a) && strchr(NEAR[i], (int)b))
            return 0.35;
    for (i = 0; i < sizeof MID / sizeof *MID; i++)
        if (strchr(MID[i], (int)a) && strchr(MID[i], (int)b))
            return 0.5;
    if (strchr("aeiou", (int)a) && strchr("aeiou", (int)b))
        return 0.7;
    return 1.0;
}

/* fix_sub_slow() of every ASCII pair, filled by fix_dictionary() before the
 * first distance is computed. */
static double fix_sub_tab[128][128];

static void fix_sub_build(void)
{
    unsigned a, b;

    for (a = 0; a < 128; a++)
        for (b = 0; b < 128; b++)
            fix_sub_tab[a][b] = a && b ? fix_sub_slow(a, b)
                                       : (a == b ? 0.0 : 1.0);
}

static double fix_sub(unsigned a, unsigned b)
{
    if (a < 128 && b < 128)
        return fix_sub_tab[a][b];
    return a == b ? 0.0 : 1.0;
}

/* Weighted Damerau-Levenshtein distance; gives up (returns 1e9) as soon as
 * the result is certain to exceed `max`. */
static double fix_dist(const FixKey *a, const FixKey *b, double max)
{
    double d[FIX_MAXCP + 1][FIX_MAXCP + 1];
    double prev_min = 0.0;
    int i, j;

    if (fix_bound(a, b) > max + 1e-9)
        return 1e9;
    for (i = 0; i <= a->n; i++)
        d[i][0] = i;
    for (j = 0; j <= b->n; j++)
        d[0][j] = j;
    for (i = 1; i <= a->n; i++) {
        double row_min = i;

        for (j = 1; j <= b->n; j++) {
            unsigned x = a->c[i - 1], y = b->c[j - 1];
            double del = i > 1 && x == a->c[i - 2] ? 0.4 : 1.0;
            double ins = j > 1 && y == b->c[j - 2] ? 0.4 : 1.0;
            double v = d[i - 1][j - 1] + fix_sub(x, y);

            if (d[i - 1][j] + del < v)
                v = d[i - 1][j] + del;
            if (d[i][j - 1] + ins < v)
                v = d[i][j - 1] + ins;
            if (i > 1 && j > 1 && x == b->c[j - 2] && y == a->c[i - 2] &&
                d[i - 2][j - 2] + 0.7 < v)
                v = d[i - 2][j - 2] + 0.7;
            d[i][j] = v;
            if (v < row_min)
                row_min = v;
        }
        /* later rows build on this one or the one before (transposition) */
        if (row_min > max + 1e-9 && prev_min + 0.7 > max + 1e-9)
            return 1e9;
        prev_min = row_min;
    }
    return d[a->n][b->n];
}

/* Speech recognition writes what it heard: "citira contorolui" for "citirea
 * contorului". A word that is known neither to the dictionary nor to the
 * vocabulary has no meaning to compare, so it is compared by sound with the
 * words of the other phrase. With PHRASE_HEARD real words are too ("condor" /
 * "contor"), under stricter limits and for less credit. */
#define SND_MIN_LEN   4
#define SND_RATIO     0.30    /* distance per letter, unknown word          */
#define SND_SCALE     0.90
#define SND_RATIO_K   0.17    /* ... a real word that may be misheard       */
#define SND_SCALE_K   0.70

static void snd_key(const char *key, FixKey *k)
{
    FixKey r;
    int i;

    fix_key(key, strlen(key), &r);
    k->n = 0;
    for (i = 0; i < r.n; i++) {
        unsigned c = r.c[i], nx = i + 1 < r.n ? r.c[i + 1] : 0;

        if (c == 'h' && k->n && strchr("cgpt", (int)(k->c[k->n - 1] & 127))) {
            if (k->c[k->n - 1] == 'p')                      /* ph, ch, gh, th */
                k->c[k->n - 1] = 'f';
            else if (k->c[k->n - 1] == 'c')
                k->c[k->n - 1] = 'k';
            continue;
        }
        if (c == 'h' && !k->n && nx)                        /* silent, or added */
            continue;
        if (c == 'w')
            c = 'v';
        else if (c == 'y')
            c = 'i';
        if (k->n && k->c[k->n - 1] == c)                    /* doubled letter */
            continue;
        k->c[k->n++] = c;
    }
    k->mask = fix_mask(k->c, k->n);
}

/* Similarity by sound, 0 when the two do not sound alike (or should not be
 * compared that way). Does not depend on the sense of the words. */
static double sound_sim(const Wd *a, const Wd *b)
{
    FixKey ka, kb;
    int ua = !a->eid && a->dom == DOMAIN_UNKNOWN, ub = !b->eid && b->dom == DOMAIN_UNKNOWN;
    double lim, d, scale, mx;
    size_t la, lb;

    if (!ua && !ub && !((a->flag | b->flag) & CURVE_FLAG_HEARD))
        return 0.0;
    if (a->fn || b->fn || (a->eid >= NAME_ID && b->eid >= NAME_ID))
        return 0.0;
    lim = ua || ub ? SND_RATIO : SND_RATIO_K;
    scale = ua || ub ? SND_SCALE : SND_SCALE_K;
    la = strlen(a->key);
    lb = strlen(b->key);
    if (la < SND_MIN_LEN || lb < SND_MIN_LEN || la > 2 * lb || lb > 2 * la ||
        (a->key[0] >= '0' && a->key[0] <= '9') || (b->key[0] >= '0' && b->key[0] <= '9'))
        return 0.0;
    snd_key(a->key, &ka);
    snd_key(b->key, &kb);
    if (ka.n < SND_MIN_LEN - 1 || kb.n < SND_MIN_LEN - 1)
        return 0.0;
    mx = ka.n > kb.n ? ka.n : kb.n;
    d = fix_dist(&ka, &kb, lim * mx);
    if (d > lim * mx)
        return 0.0;
    return scale * (1.0 - d / mx);
}

/* Similarity in [0,1] of two words: that of their closest senses. A word with
 * several meanings (mare = sea / great / big) is read in the one that fits the
 * other word; a sense that is not the first one counts slightly less. */
static double word_sim(const Wd *a, const Wd *b)
{
    double s = sense_sim(a, b), t = sound_sim(a, b);
    Wd sa, sb;
    size_t i, j;

    if (t > s)
        s = t;
    if ((!a->alt && !b->alt) || s >= CURVE_ALT_SCALE)
        return s;
    for (j = 0; wd_sense(b, j, &sb); j++) {
        t = CURVE_ALT_SCALE * sense_sim(a, &sb);
        if (t > s)
            s = t;
    }
    for (i = 0; wd_sense(a, i, &sa); i++) {
        t = CURVE_ALT_SCALE * sense_sim(&sa, b);
        if (t > s)
            s = t;
        for (j = 0; wd_sense(b, j, &sb); j++) {
            t = CURVE_ALT_SCALE * sense_sim(&sa, &sb);
            if (t > s)
                s = t;
        }
    }
    return s;
}

/* 1 when two matched words say opposite things: a verb negated on one side
 * only, or a word carried by an auxiliary with different polarity ("am
 * internet" / "nu am internet"). */
static int polarity_clash(const Wd *a, const Wd *b)
{
    int d = a->flag ^ b->flag;

    if ((a->flag | b->flag) & CURVE_FLAG_AUX)
        return 0;                 /* judged on the word they carry */
    if ((d & CURVE_FLAG_NEG) && a->verb && b->verb)
        return 1;
    return ((a->flag & CURVE_FLAG_AUXNEG) && (b->flag & CURVE_FLAG_AUXPOS)) ||
           ((a->flag & CURVE_FLAG_AUXPOS) && (b->flag & CURVE_FLAG_AUXNEG));
}

/* How strongly two words sit on opposite poles of the chart, in [0,1].
 * Function words never take part (prepositions and the like are placed at
 * the poles of the chart to encode up/down, in/out). */
static double oppose(const Wd *a, const Wd *b)
{
    double dx, dy, o;

    if (a->fn || b->fn)
        return 0.0;
    if (a->r < CURVE_OPPOSE_RADIUS || b->r < CURVE_OPPOSE_RADIUS)
        return 0.0;
    dx = a->x - b->x;
    dy = a->y - b->y;
    if (dx * dx + dy * dy < CURVE_OPPOSE_DIST * CURVE_OPPOSE_DIST)
        return 0.0;
    o = (-(a->ux * b->ux + a->uy * b->uy) - CURVE_OPPOSE_COS) /
        (1.0 - CURVE_OPPOSE_COS);
    return o > 0.0 ? (o > 1.0 ? 1.0 : o) : 0.0;
}

typedef struct {
    double opp_a, opp_b;       /* importance mass of words contradicted  */
    double cov_ab, cov_ba;     /* soft coverage a->b, b->a, in [0,1]     */
    double lcs;                /* soft LCS mass                          */
    double ia, ib;             /* importance mass of each phrase         */
    int    neg;                /* 1 = a matched verb is negated on one side */
} Feat;

/* Contradictions inside one slot of the alignment: the words a[ia0..ia1) and
 * b[ib0..ib1) lie between the same two matched words. An unmatched word is
 * contradicted when an unmatched word of the other phrase in the same slot
 * sits on the opposite pole; it counts by how much the opposition exceeds
 * its own best match. */
static void slot_contrast(const Wd *a, const double *besta, size_t ia0,
                          size_t ia1, const Wd *b, const double *bestb,
                          size_t ib0, size_t ib1, Feat *f)
{
    size_t i, j;

    for (i = ia0; i < ia1; i++) {
        double ci = 0.0;
        if (a[i].fn || besta[i] >= CURVE_LEFTOVER_SIM)
            continue;
        for (j = ib0; j < ib1; j++) {
            double o;
            if (b[j].fn || bestb[j] >= CURVE_LEFTOVER_SIM)
                continue;
            o = oppose(&a[i], &b[j]);
            if (o > ci)
                ci = o;
        }
        ci -= besta[i];
        if (ci > 0.0)
            f->opp_a += a[i].imp * ci;
    }
    for (j = ib0; j < ib1; j++) {
        double cj = 0.0;
        if (b[j].fn || bestb[j] >= CURVE_LEFTOVER_SIM)
            continue;
        for (i = ia0; i < ia1; i++) {
            double o;
            if (a[i].fn || besta[i] >= CURVE_LEFTOVER_SIM)
                continue;
            o = oppose(&a[i], &b[j]);
            if (o > cj)
                cj = o;
        }
        cj -= bestb[j];
        if (cj > 0.0)
            f->opp_b += b[j].imp * cj;
    }
}

/* Table of word similarities: that of a[i] and b[j] is s[i * da + j * db]. */
typedef struct {
    const double *s;
    size_t da, db;
} SimM;

/* Gain of pairing word i of a with word j of b in the soft LCS. */
static double pair_gain(const Wd *x, const Wd *y, double s, int pattern)
{
    if (s <= 0.0)
        return 0.0;
    /* pattern mode: the pattern's own weight bounds the credit, so a heavier
     * word in the long phrase (exact noun vs stemmed noun) adds nothing */
    return pattern ? s * x->imp : s * sqrt(x->imp * y->imp);
}

/* Computes the features of the word lists a and b; 0 = out of memory. */
static int features(const Wd *a, size_t na, const Wd *b, size_t nb, SimM m,
                    Feat *f, int pattern)
{
    double sdp[(WD_STACK / 2 + 1) * (WD_STACK / 2 + 1)];
    double sba[WD_STACK / 2], sbb[WD_STACK / 2];
    size_t sia[WD_STACK / 2], sib[WD_STACK / 2];
    double *dp = sdp, *besta = sba, *bestb = sbb;
    size_t *anc_a = sia, *anc_b = sib;
    size_t i, j, w, nanc = 0, minn;
    void *heap = NULL;

    minn = na < nb ? na : nb;
    w = nb + 1;
    if (na > WD_STACK / 2 || nb > WD_STACK / 2) {
        size_t bytes = ((na + 1) * (nb + 1) + na + nb) * sizeof(double) +
                       2 * minn * sizeof(size_t);
        char *p = heap = malloc(bytes);
        if (!p)
            return 0;
        dp = (double *)p;       p += (na + 1) * (nb + 1) * sizeof(double);
        besta = (double *)p;    p += na * sizeof(double);
        bestb = (double *)p;    p += nb * sizeof(double);
        anc_a = (size_t *)p;    p += minn * sizeof(size_t);
        anc_b = (size_t *)p;
    }

    for (j = 0; j <= nb; j++)
        dp[j] = 0.0;
    for (j = 0; j < nb; j++)
        bestb[j] = 0.0;
    f->cov_ab = f->cov_ba = f->ia = f->ib = 0.0;
    f->opp_a = f->opp_b = 0.0;
    f->neg = 0;

    /* one pass: best partner per word (soft coverage) and the soft LCS table
     * (monotone pairing; gain = s * sqrt(imp_i * imp_j)) */
    for (i = 1; i <= na; i++) {
        double best_i = 0.0;
        double *cur = dp + i * w, *prv = dp + (i - 1) * w;

        cur[0] = 0.0;
        f->ia += a[i - 1].imp;
        for (j = 1; j <= nb; j++) {
            double s = m.s[(i - 1) * m.da + (j - 1) * m.db];
            double g = pair_gain(&a[i - 1], &b[j - 1], s, pattern);
            double best = prv[j - 1] + g;

            if (s > best_i)
                best_i = s;
            if (s > bestb[j - 1])
                bestb[j - 1] = s;
            if (prv[j] > best)
                best = prv[j];
            if (cur[j - 1] > best)
                best = cur[j - 1];
            cur[j] = best;
        }
        besta[i - 1] = best_i;
        f->cov_ab += a[i - 1].imp * best_i;
    }
    for (j = 0; j < nb; j++) {
        f->ib += b[j].imp;
        f->cov_ba += b[j].imp * bestb[j];
    }
    f->lcs = dp[na * w + nb];
    f->cov_ab /= f->ia;
    f->cov_ba /= f->ib;

    /* trace the alignment back; its solid matches (similar words) are the
     * anchors that cut both phrases into slots */
    i = na;
    j = nb;
    while (i > 0 && j > 0) {
        double s = m.s[(i - 1) * m.da + (j - 1) * m.db];
        double g = pair_gain(&a[i - 1], &b[j - 1], s, pattern);
        if (g > 0.0 && dp[i * w + j] == dp[(i - 1) * w + (j - 1)] + g) {
            if (s >= CURVE_NEG_SIM && polarity_clash(&a[i - 1], &b[j - 1]))
                f->neg = 1;
            if (s >= CURVE_LEFTOVER_SIM) {
                anc_a[nanc] = i - 1;
                anc_b[nanc] = j - 1;
                nanc++;
            }
            i--;
            j--;
        } else if (dp[i * w + j] == dp[(i - 1) * w + j]) {
            i--;
        } else {
            j--;
        }
    }
    {
        size_t pa = 0, pb = 0, k;   /* start of the current slot */

        for (k = nanc; k-- > 0;) {  /* anchors were found last to first */
            slot_contrast(a, besta, pa, anc_a[k], b, bestb, pb, anc_b[k], f);
            pa = anc_a[k] + 1;
            pb = anc_b[k] + 1;
        }
        slot_contrast(a, besta, pa, na, b, bestb, pb, nb, f);
    }
    free(heap);
    return 1;
}

/* The words of two curves and the table of their similarities. */
typedef struct {
    Wd     sw[WD_STACK], *a, *b;
    double ss[WD_STACK * WD_STACK / 4];
    SimM   m;
    void  *heap;
} WdPair;

/* 0 when a curve is not a phrase curve (see extract_words) or out of memory. */
static int pair_init(WdPair *p, const Curve *ca, const Curve *cb)
{
    size_t na = ca->n_ctrl, nb = cb->n_ctrl, i, j;
    double *s = p->ss;

    p->heap = NULL;
    p->a = p->sw;
    if (na + nb > WD_STACK) {
        p->heap = malloc((na + nb) * sizeof(Wd) + na * nb * sizeof(double));
        if (!p->heap)
            return 0;
        s = p->heap;
        p->a = (Wd *)(s + na * nb);
    }
    p->b = p->a + na;
    if (!extract_words(ca, p->a) || !extract_words(cb, p->b)) {
        free(p->heap);
        p->heap = NULL;
        return 0;
    }
    for (i = 0; i < na; i++)
        for (j = 0; j < nb; j++)
            s[i * nb + j] = word_sim(&p->a[i], &p->b[j]);
    p->m.s = s;
    p->m.da = nb;
    p->m.db = 1;
    return 1;
}

/* Divisor (>= 1) for the contradicted share `opp` of a phrase. */
static double contradiction(double opp, const Feat *f)
{
    if (f->neg)
        opp += CURVE_NEG_SHARE;
    return 1.0 + CURVE_CONTRAST_STRENGTH * (opp < 1.0 ? opp : 1.0);
}

double curve_similarity(const Curve *a, const Curve *b)
{
    WdPair p;
    Feat f;
    double cov, ord;
    int ok;

    if (!a || !b || a->n == 0 || b->n == 0)
        return 0.0;
    if (!pair_init(&p, a, b))
        return legacy_curve_similarity(a, b);
    ok = features(p.a, a->n_ctrl, p.b, b->n_ctrl, p.m, &f, 0);
    free(p.heap);
    if (!ok)
        return 0.0;

    /* symmetric and mass-weighted (soft Dice): words left unmatched on
     * either side lower the score */
    cov = (f.cov_ab * f.ia + f.cov_ba * f.ib) / (f.ia + f.ib);
    ord = 2.0 * f.lcs / (f.ia + f.ib);
    if (ord > 1.0)
        ord = 1.0;
    return 0.5 * (cov + ord) / contradiction((f.opp_a + f.opp_b) / (f.ia + f.ib), &f);
}

/* polyline_similarity() on word lists; *div (may be NULL) receives the
 * divisor that was applied for contradictions, 1.0 = none. */
static double similarity_wd(const Wd *a, size_t na, const Wd *b, size_t nb,
                            SimM m, double *div)
{
    Feat f;
    double cov, ord, rev, opp, dv;

    if (div)
        *div = 1.0;
    if (nb < na) {       /* the phrase with fewer words is the pattern (a on ties) */
        const Wd *t = a;
        size_t n = na, d = m.da;

        a = b;
        b = t;
        na = nb;
        nb = n;
        m.da = m.db;
        m.db = d;
    }
    if (!features(a, na, b, nb, m, &f, na != nb))
        return 0.0;

    if (na == nb) {                       /* same size: symmetric */
        cov = 0.5 * (f.cov_ab + f.cov_ba);
        ord = 2.0 * f.lcs / (f.ia + f.ib);
        rev = cov;
        opp = (f.opp_a + f.opp_b) / (f.ia + f.ib);
    } else {                              /* partial match of the pattern */
        cov = f.cov_ab;                   /* pattern covered by the long one */
        ord = f.lcs / f.ia;
        rev = f.cov_ba;                   /* long phrase covered by pattern  */
        opp = f.opp_a / f.ia;             /* only the pattern can be contradicted */
    }
    if (ord > 1.0)
        ord = 1.0;
    dv = contradiction(opp, &f);
    if (div)
        *div = dv;
    return (cov + CURVE_POLY_ORDER * ord + CURVE_POLY_REVERSE * rev) /
           (1.0 + CURVE_POLY_ORDER + CURVE_POLY_REVERSE) / dv;
}

static double polyline_score(const Curve *a, const Curve *b, double *div)
{
    WdPair p;
    double s;

    if (div)
        *div = 1.0;
    if (!a || !b || a->n == 0 || b->n == 0)
        return 0.0;
    if (!pair_init(&p, a, b))
        return legacy_polyline_similarity(a, b);
    s = similarity_wd(p.a, a->n_ctrl, p.b, b->n_ctrl, p.m, div);
    free(p.heap);
    return s;
}

double polyline_similarity(const Curve *a, const Curve *b)
{
    return polyline_score(a, b, NULL);
}

/* ---------- best segment ---------- */

/* Function words that may stand at either end of a segment: "nu" (no / not)
 * and "da" (yes) change the meaning of what follows or precedes them. Add
 * more here (folded, lowercase, no diacritics). */
static const char *const POLYSEG_KEEP_WORDS[] = { "nu", "da" };

static int is_keep_word(const char *t)
{
    char key[8];
    size_t i;

    if (!t)
        return 0;
    fold_key(t, key, sizeof key);
    for (i = 0; i < sizeof POLYSEG_KEEP_WORDS / sizeof *POLYSEG_KEEP_WORDS; i++)
        if (strcmp(key, POLYSEG_KEEP_WORDS[i]) == 0)
            return 1;
    return 0;
}

/* A function word that may not start or end a segment. */
static int is_blocked_edge(const Curve *c, size_t k)
{
    if (c->flag)
        return (c->flag[k] & (CURVE_FLAG_FUNCTION | CURVE_FLAG_KEEP)) ==
               CURVE_FLAG_FUNCTION;
    return is_function_text(c->word[k]) && !is_keep_word(c->word[k]);
}

/* Can the words w[0..len) be a segment? */
static int window_ok(const Wd *w, size_t len, int need_pos)
{
    size_t k, cn = 0, cv = 0, cu = 0;   /* nouns, verbs, noun-or-verb words */

    if (w[0].edge || w[len - 1].edge)
        return 0;                       /* must start and end on content words */
    if (!need_pos || !POLYSEG_NEED_NOUN_VERB)
        return 1;
    for (k = 0; k < len; k++) {
        cn += w[k].nn != 0;
        cv += w[k].vv != 0;
        cu += w[k].nn || w[k].vv;
    }
    /* a noun and a verb that are two different words */
    return cn >= 1 && cv >= 1 && cu >= 2;
}

/* Best segment of src (lengths minw..maxw, never the whole of it) against
 * other; m is the table (src, other). Returns the best raw score. */
static double best_window(const Wd *src, size_t n, const Wd *other, size_t no,
                          SimM m, int src_is_a, size_t minw, size_t maxw,
                          int need_pos, size_t *out_st, size_t *out_len)
{
    size_t len, st;
    double best = 0.0;

    *out_len = 0;
    for (len = minw; len <= maxw && len <= n; len++) {
        if (len == n)
            continue;                 /* the whole text is not a segment */
        for (st = 0; st + len <= n; st++) {
            SimM v = m;
            double s;

            if (!window_ok(src + st, len, need_pos))
                continue;
            v.s = m.s + st * m.da;
            if (src_is_a) {
                s = similarity_wd(src + st, len, other, no, v, NULL);
            } else {
                size_t t = v.da;
                v.da = v.db;
                v.db = t;
                s = similarity_wd(other, no, src + st, len, v, NULL);
            }
            /* strictly better, or equal and longer */
            if (s > best + 1e-9 ||
                (*out_len && s > best - 1e-9 && len > *out_len)) {
                best = s;
                *out_st = st;
                *out_len = len;
            }
        }
    }
    return best;
}

/* polyline_similarity_ex() on word lists. */
static double similarity_ex_wd(const Wd *a, size_t na, const Wd *b, size_t nb,
                               SimM m, double segmentation_threshold,
                               double *segment_ratio, PolySegment *seg)
{
    double whole = similarity_wd(a, na, b, nb, m, NULL), best = 0.0;
    size_t minn, minw, maxw, st = 0, len = 0, bst = 0, blen = 0;
    int best_in_a = 1, need_pos;

    if (segment_ratio)
        *segment_ratio = 1.0;
    if (seg) {
        seg->start = 0;
        seg->len = na;
        seg->in_a = 1;
        seg->whole = whole;
    }
    if (!(whole < segmentation_threshold))
        return whole;
    minn = na < nb ? na : nb;
    maxw = minn < POLYSEG_MAX_WORDS ? minn : POLYSEG_MAX_WORDS;
    minw = minn == 1 ? 1 : POLYSEG_MIN_WORDS;
    if (maxw < minw)
        return whole;
    need_pos = minw >= 2;

    /* segments come from the longer text (from both when equal) */
    if (na >= nb) {
        double s = best_window(a, na, b, nb, m, 1, minw, maxw, need_pos, &st, &len);
        if (len && s > best) { best = s; bst = st; blen = len; best_in_a = 1; }
    }
    if (nb >= na) {
        SimM t;
        double s;

        t.s = m.s;
        t.da = m.db;
        t.db = m.da;
        s = best_window(b, nb, a, na, t, 0, minw, maxw, need_pos, &st, &len);
        if (len && s > best) { best = s; bst = st; blen = len; best_in_a = 0; }
    }
    if (!blen || best < whole + POLYSEG_MIN_GAIN)
        return whole;

    if (segment_ratio)
        *segment_ratio = (double)blen / (double)(best_in_a ? na : nb);
    if (seg) {
        seg->start = bst;
        seg->len = blen;
        seg->in_a = best_in_a;
    }
    return (1.0 - POLYSEG_WHOLE_BLEND) * best + POLYSEG_WHOLE_BLEND * whole;
}

double polyline_similarity_ex(const Curve *a, const Curve *b,
                              double segmentation_threshold,
                              double *segment_ratio, PolySegment *seg)
{
    WdPair p;
    double s;

    if (segment_ratio)
        *segment_ratio = 1.0;
    if (seg) {
        seg->start = 0;
        seg->len = a ? a->n_ctrl : 0;
        seg->in_a = 1;
        seg->whole = 0.0;
    }
    if (!a || !b || a->n == 0 || b->n == 0)
        return 0.0;
    if (a->n != a->n_ctrl || b->n != b->n_ctrl)   /* splines: no segments */
        segmentation_threshold = 0.0;
    if (!pair_init(&p, a, b)) {
        s = legacy_polyline_similarity(a, b);
        if (seg)
            seg->whole = s;
        return s;
    }
    s = similarity_ex_wd(p.a, a->n_ctrl, p.b, b->n_ctrl, p.m,
                         segmentation_threshold, segment_ratio, seg);
    free(p.heap);
    return s;
}

/* ---------- best match in a list ---------- */

static int bestmatch(double (*sim)(const Curve *, const Curve *),
                     const Curve *a, const Curve *list, size_t count,
                     double threshold, double *best_score)
{
    size_t i;
    int best = -1;
    double best_s = threshold;

    if (best_score)
        *best_score = 0.0;
    if (!a || !list)
        return -1;
    for (i = 0; i < count; i++) {
        double s = sim(a, &list[i]);
        if (s > best_s) {              /* strictly over the threshold; first wins ties */
            best_s = s;
            best = (int)i;
        }
    }
    if (best >= 0 && best_score)
        *best_score = best_s;
    return best;
}

int curve_similarity_bestmatch(const Curve *a, const Curve *list, size_t count,
                               double threshold, double *best_score)
{
    return bestmatch(curve_similarity, a, list, count, threshold, best_score);
}

int polyline_similarity_bestmatch(const Curve *a, const Curve *list, size_t count,
                                  double threshold, double *best_score)
{
    return bestmatch(polyline_similarity, a, list, count, threshold, best_score);
}

int polyline_similarity_bestmatch_ex(const Curve *a, const Curve *list,
                                     size_t count, double threshold,
                                     double segmentation_threshold,
                                     double *best_score, double *best_ratio,
                                     PolySegment *best_seg)
{
    size_t i;
    int best = -1;
    double best_s = threshold;

    if (best_score)
        *best_score = 0.0;
    if (best_ratio)
        *best_ratio = 1.0;
    if (best_seg)
        memset(best_seg, 0, sizeof *best_seg);
    if (!a || !list)
        return -1;
    for (i = 0; i < count; i++) {
        PolySegment sg;
        double ratio;
        double s = polyline_similarity_ex(a, &list[i], segmentation_threshold,
                                          &ratio, &sg);
        if (s > best_s) {              /* strictly over the threshold; first wins ties */
            best_s = s;
            best = (int)i;
            if (best_ratio)
                *best_ratio = ratio;
            if (best_seg)
                *best_seg = sg;
        }
    }
    if (best >= 0 && best_score)
        *best_score = best_s;
    return best;
}

/* ---------- dictionary lookups ---------- */

/* Counts the words of `phrase` (split exactly like phrase_to_curve() does)
 * and how many of them are found in the dictionary of `lang`. A Romanian
 * hyphenated token ("dă-mi") counts as one word if found as a whole,
 * otherwise each of its parts counts as a word. */
static void count_words(const char *phrase, Lang lang, size_t *total,
                        size_t *found)
{
    const char *p = phrase;

    *total = 0;
    *found = 0;
    if (lang == L_EN) {
        while (*p) {
            if (is_letter(*p) || is_digit_ch(*p)) {
                const char *start = p;
                int isnum = 0;
                while (is_letter(*p) || is_digit_ch(*p))
                    p++;
                (*total)++;
                if (has_digit(start, (size_t)(p - start))) {
                    if (find_number(start, (size_t)(p - start), &isnum))
                        (*found)++;
                } else if (find_word_en(start, (size_t)(p - start))) {
                    (*found)++;
                }
            } else {
                p++;
            }
        }
    } else {
        const char *end = phrase + strlen(phrase), *tok;
        size_t tl;
        int tf = lang == L_RO ? 1 : 3;

        while (next_token(&p, end, tf, &tok, &tl)) {
            int isnum = 0;

            if (has_digit(tok, tl) && (find_number(tok, tl, &isnum) || isnum ||
                                       !memchr(tok, '-', tl))) {
                (*total)++;
                if (find_number(tok, tl, &isnum))
                    (*found)++;
            } else if (find_word_lang(lang, tok, tl, NULL) ||
                       compound_number(lang, tok, tl) > 0) {
                (*total)++;
                (*found)++;
            } else if (has_sep(tok, tl)) {
                const char *q = tok, *te = tok + tl;

                while (q < te) {
                    const char *h = q;
                    size_t sl = 0, pl;

                    while (h < te && !(sl = sep_len(h, te)))
                        h++;
                    pl = (size_t)(h - q);
                    if (pl) {
                        (*total)++;
                        if (find_word_lang(lang, q, pl, NULL))
                            (*found)++;
                    }
                    q = h + sl;
                }
            } else {
                (*total)++;
            }
        }
    }
}

double phrase_words_exists(const char *phrase, const char *language)
{
    size_t total, found;

    pc_init();
    if (!phrase)
        return 0.0;
    count_words(phrase, resolve_lang(phrase, language), &total, &found);
    return total ? (double)found / (double)total : 0.0;
}

int phrase_word_exists(const char *word, const char *language)
{
    size_t total, found;

    pc_init();
    if (!word)
        return 0;
    count_words(word, resolve_lang(word, language), &total, &found);
    return total > 0 && found == total;
}

/* ---------- SVG rendering ---------- */

typedef struct {
    char  *p;
    size_t len, cap;
    int    err;
} SBuf;

static void sb_add(SBuf *sb, const char *s)
{
    size_t n = strlen(s);

    if (sb->err)
        return;
    if (sb->len + n + 1 > sb->cap) {
        size_t nc = sb->cap ? sb->cap : 4096;
        char *np;
        while (sb->len + n + 1 > nc)
            nc *= 2;
        np = realloc(sb->p, nc);
        if (!np) {
            sb->err = 1;
            return;
        }
        sb->p = np;
        sb->cap = nc;
    }
    memcpy(sb->p + sb->len, s, n + 1);
    sb->len += n;
}

/* ---------- typo / mishearing correction (see phrase_curve.h) ---------- */

#define FIX_MIN_LEN    4      /* shorter keys are never rewritten        */
#define FIX_RATIO_CTX  0.30   /* max cost / length, context candidate    */
#define FIX_RATIO_DICT 0.20   /* max cost / length, dictionary candidate */
#define FIX_KEEP_UNKNOWN 0.40 /* cost per letter of keeping an unknown   */
#define FIX_KEEP_SUSPECT 0.35 /* ... a known word absent from context    */
#define FIX_BOUNDARY   0.10   /* joining or splitting words              */
#define FIX_DICT_BIAS  0.15   /* context wins over dictionary            */

/* Best candidate for key k in list; returns its cost or 1e9. `joined` allows
 * candidates made of two consecutive list words (context phrases). */
static double fix_search(const FixKey *k, const FixWord *list, size_t n,
                         int joined, double ratio, const char **out,
                         size_t *olen)
{
    double best = 1e9;
    size_t i;
    int two;

    if (k->n < FIX_MIN_LEN)
        return best;
    for (i = 0; i < n; i++)
        for (two = 0; two <= joined; two++) {
            FixKey c = list[i].k;
            size_t len = list[i].len;
            int mx, diff;
            double d;

            if (two) {
                /* same context phrase, only blanks / hyphens between */
                const char *e = list[i].t + list[i].len;
                if (i + 1 >= n || list[i + 1].t < e ||
                    !gap_is_blank(e, list[i + 1].t) ||
                    c.n + list[i + 1].k.n > FIX_MAXCP)
                    continue;
                memcpy(c.c + c.n, list[i + 1].k.c,
                       (size_t)list[i + 1].k.n * sizeof *c.c);
                c.n += list[i + 1].k.n;
                c.mask |= list[i + 1].k.mask;
                len = (size_t)(list[i + 1].t + list[i + 1].len - list[i].t);
            }
            mx = k->n > c.n ? k->n : c.n;
            diff = k->n > c.n ? k->n - c.n : c.n - k->n;
            if (!c.n || diff * 0.4 > ratio * mx)
                continue;
            d = fix_dist(k, &c, ratio * mx);
            if (d <= ratio * mx && d + (two ? FIX_BOUNDARY : 0.0) < best) {
                best = d + (two ? FIX_BOUNDARY : 0.0);
                *out = list[i].t;
                *olen = len;
            }
        }
    return best;
}

static int fix_is_known(Lang L, const char *t, size_t len)
{
    int isnum = 0;

    if (has_digit(t, len) || memchr(t, '-', len) || memchr(t, '\'', len))
        return 1;                       /* never rewrite these */
    if (vocab_find(t, len))
        return 1;
    {
        char key[NAME_KEY];
        size_t n;

        if (name_key(t, len, key, sizeof key) && name_find(L, key, &n))
            return 1;
    }
    return (L == L_EN ? find_word_en(t, len)
                      : find_word_lang(L, t, len, &isnum)) != NULL ||
           compound_number(L, t, len) > 0;
}

/* Folded dictionary keys of each language: built on first use, then
 * read-only and kept for the life of the process. */
static FixWord *fix_dic[L_COUNT];
static size_t fix_dic_n[L_COUNT];
static pc_atomic fix_dic_ready[L_COUNT];

static const FixWord *fix_dictionary(Lang L, size_t *count)
{
    if (!pc_aload(&fix_dic_ready[L])) {
        pc_lock();
        if (!pc_aload(&fix_dic_ready[L])) {
            FixWord *d = malloc(ENGLISH_WORD_COUNT * sizeof *d);
            size_t i, n = 0;
            size_t end = L == L_EN ? RO_ONLY_START : ENGLISH_WORD_COUNT;

            if (!d) {
                pc_unlock();
                return NULL;
            }
            for (i = 0; i < end; i++) {
                const char *s = lang_word(&english_words[i], L);
                if (!*s || strchr(s, ' '))
                    continue;
                d[n].t = s;
                d[n].len = strlen(s);
                fix_key(s, d[n].len, &d[n].k);
                n++;
            }
            fix_dic[L] = d;
            fix_dic_n[L] = n;
            pc_astore(&fix_dic_ready[L], 1);
        }
        pc_unlock();
    }
    *count = fix_dic_n[L];
    return fix_dic[L];
}

#define FIX_MIN_GLUE 7        /* shortest word rebuilt from two pieces */

static int fix_same(const FixKey *a, const FixKey *b)
{
    return a->n == b->n &&
           !memcmp(a->c, b->c, (size_t)a->n * sizeof *a->c);
}

/* 1 when two words are one word typed with a space ("inter net"): together
 * they spell, letter for letter, a context word, or a dictionary word that
 * the context also uses in some form ("internetul"), or a dictionary word
 * while one of the pieces is not a dictionary form itself. */
static int fix_glue(Lang L, const FixWord *a, const FixWord *b,
                    const FixWord *ctx, size_t nc)
{
    char buf[128];
    const BasicWord *bw;
    FixKey k;
    size_t j, len = a->len + b->len;
    int q = 0, qa = 0, qb = 0, in_a = 0, in_b = 0;

    if (len >= 60 || !gap_is_blank(a->t + a->len, b->t) ||
        a->k.n + b->k.n < FIX_MIN_LEN || a->k.n + b->k.n > FIX_MAXCP ||
        has_digit(a->t, a->len) || has_digit(b->t, b->len))
        return 0;
    memcpy(buf, a->t, a->len);
    memcpy(buf + a->len, b->t, b->len);
    fix_key(buf, len, &k);
    for (j = 0; j < nc; j++) {
        in_a |= fix_same(&a->k, &ctx[j].k);
        in_b |= fix_same(&b->k, &ctx[j].k);
    }
    if (in_a && in_b)
        return 0;                       /* both expected as they are */
    for (j = 0; j < nc; j++)
        if (fix_same(&k, &ctx[j].k)) {
            if (k.n >= FIX_MIN_GLUE)
                return 1;
            /* short word: one piece must not be a plain word */
            find_word_lang(L, a->t, a->len, &qa);
            find_word_lang(L, b->t, b->len, &qb);
            return qa != 2 || qb != 2;
        }
    if (k.n < FIX_MIN_GLUE)
        return 0;
    bw = L == L_EN ? find_word_en_q(buf, len, &q)
                   : find_word_lang(L, buf, len, &q);
    if (!bw || q != (L == L_EN ? 1 : 2))
        return 0;
    for (j = 0; j < nc; j++)
        if (bw == (L == L_EN ? find_word_en(ctx[j].t, ctx[j].len)
                       : find_word_lang(L, ctx[j].t, ctx[j].len, NULL)))
            return 1;
    if (L == L_EN) {
        find_word_en_q(a->t, a->len, &qa);
        find_word_en_q(b->t, b->len, &qb);
        return !qa || !qb;
    }
    find_word_lang(L, a->t, a->len, &qa);
    find_word_lang(L, b->t, b->len, &qb);
    return qa != 2 || qb != 2;
}

/* An English loanword spelled as it sounds ("uaifai", "waifai"): "u" before a
 * vowel at the start reads as "w", "ai" as "i". Accepted only when the result
 * is exactly a context word. Returns that word or NULL. */
static const FixWord *fix_loan(const FixKey *k, const FixWord *ctx, size_t nc)
{
    FixKey s;
    size_t j;
    int i = 0, changed = 0;

    s.n = 0;
    if (k->n >= 2 && k->c[0] == 'u' && k->c[1] < 128 &&
        strchr("aei", (int)k->c[1])) {
        s.c[s.n++] = 'w';
        i = 1;
        changed = 1;
    }
    while (i < k->n) {
        if (k->c[i] == 'a' && i + 1 < k->n && k->c[i + 1] == 'i') {
            s.c[s.n++] = 'i';
            i += 2;
            changed = 1;
        } else {
            s.c[s.n++] = k->c[i++];
        }
    }
    if (!changed || s.n < FIX_MIN_LEN)
        return NULL;
    for (j = 0; j < nc; j++)
        if (fix_same(&s, &ctx[j].k))
            return &ctx[j];
    return NULL;
}

/* Appends the words of text to *v; 0 on success. */
static int fix_words(const char *text, FixWord **v, size_t *n, size_t *cap,
                     int stems)
{
    const char *p = text, *end = text + strlen(text), *tok;
    size_t tl;

    while (next_token(&p, end, 3, &tok, &tl)) {
        if (*n + 2 > *cap) {
            size_t nc = *cap ? *cap * 2 : 64;
            FixWord *nv = realloc(*v, nc * sizeof *nv);
            if (!nv)
                return -1;
            *v = nv;
            *cap = nc;
        }
        (*v)[*n].t = tok;
        (*v)[*n].len = tl;
        fix_key(tok, tl, &(*v)[*n].k);
        (*n)++;
        {   /* "wifi-ul": the word before the ending is a candidate too */
            const char *h = memchr(tok, '-', tl);

            if (stems && h && h - tok >= 3 && *n < *cap) {
                (*v)[*n].t = tok;
                (*v)[*n].len = (size_t)(h - tok);
                fix_key(tok, (size_t)(h - tok), &(*v)[*n].k);
                (*n)++;
            }
        }
    }
    return 0;
}

char *phrase_correct(const char *phrase, const char *lang,
                     const char *const *context, int aggressive)
{
    FixWord *in = NULL, *ctx = NULL;
    const FixWord *dic;
    size_t n = 0, nc = 0, nd = 0, ci = 0, cc = 0, i, j;
    double *cost = NULL;
    struct Step { const char *r[2]; size_t rl[2]; size_t used; int glue; } *step = NULL;
    SBuf sb = {NULL, 0, 0, 0};
    const char *pos;
    Lang L;

    if (!phrase)
        return NULL;
    pc_init();
    L = resolve_lang(phrase, lang);
    if (fix_words(phrase, &in, &n, &ci, 0))
        goto fail;
    for (i = 0; context && context[i]; i++)
        if (fix_words(context[i], &ctx, &nc, &cc, 1))
            goto fail;
    dic = fix_dictionary(L, &nd);
    cost = malloc((n + 1) * sizeof *cost);
    step = calloc(n + 1, sizeof *step);
    if (!dic || !cost || !step)
        goto fail;

    cost[n] = 0.0;
    for (i = n; i-- > 0;) {             /* cheapest reading of in[i..n) */
        int known = fix_is_known(L, in[i].t, in[i].len), in_ctx = 0, suspect;
        const char *r = NULL, *r2 = NULL;
        size_t rl = 0, rl2 = 0;
        double d, keep = 0.0;

        for (j = 0; j < nc && !in_ctx; j++)
            in_ctx = ctx[j].k.n == in[i].k.n &&
                     !memcmp(ctx[j].k.c, in[i].k.c,
                             (size_t)in[i].k.n * sizeof(unsigned));
        suspect = !in_ctx && in[i].k.n >= FIX_MIN_LEN &&
                  !has_digit(in[i].t, in[i].len) &&
                  (!known || (aggressive && nc));
        if (suspect)
            keep = in[i].k.n * (known ? FIX_KEEP_SUSPECT : FIX_KEEP_UNKNOWN);
        cost[i] = keep + cost[i + 1];
        step[i].used = 1;

        if (suspect) {
            d = fix_search(&in[i].k, ctx, nc, 1, FIX_RATIO_CTX, &r, &rl);
            if (!known) {
                double e = (nc ? 1.0 : FIX_DICT_BIAS) + fix_search(&in[i].k, dic, nd, 0,
                                           FIX_RATIO_DICT, &r2, &rl2);
                if (e < d) {
                    d = e;
                    r = r2;
                    rl = rl2;
                }
            }
            if (d + cost[i + 1] < cost[i]) {
                cost[i] = d + cost[i + 1];
                step[i].r[0] = r;
                step[i].rl[0] = rl;
            }
            /* split: "cotverde"; not when a context phrase already matched */
            const char *cr = NULL;
            size_t crl = 0;
            if (!known && fix_search(&in[i].k, ctx, nc, 1, FIX_RATIO_CTX,
                                     &cr, &crl) >= 1e9) {
                int cut;
                for (cut = 3; cut <= in[i].k.n - 3; cut++) {
                    FixKey a, b;
                    double da, db;
                    a.n = cut;
                    b.n = in[i].k.n - cut;
                    memcpy(a.c, in[i].k.c, (size_t)a.n * sizeof *a.c);
                    memcpy(b.c, in[i].k.c + cut, (size_t)b.n * sizeof *b.c);
                    a.mask = fix_mask(a.c, a.n);
                    b.mask = fix_mask(b.c, b.n);
                    /* halves: exact or one confusable sound */
                    const FixWord *lists[2] = { ctx, dic };
                    size_t counts[2] = { nc, nd };
                    int side;
                    const char *pr[2] = { NULL, NULL };
                    size_t pl[2] = { 0, 0 };
                    double sum = FIX_BOUNDARY;

                    for (side = 0; side < 2; side++) {
                        const FixKey *h = side ? &b : &a;
                        double bd = 1e9;
                        int s;
                        for (s = 0; s < 2; s++)
                            for (j = 0; j < counts[s]; j++) {
                                const FixWord *w = &lists[s][j];
                                if (w->k.n != h->n)
                                    continue;
                                da = fix_dist(h, &w->k, 0.5);
                                db = da + (s ? FIX_DICT_BIAS : 0.0);
                                if (da <= 0.5 && db < bd) {
                                    bd = db;
                                    pr[side] = w->t;
                                    pl[side] = w->len;
                                }
                            }
                        sum += bd;
                    }
                    if (sum + cost[i + 1] < cost[i]) {
                        cost[i] = sum + cost[i + 1];
                        step[i].r[0] = pr[0];
                        step[i].rl[0] = pl[0];
                        step[i].r[1] = pr[1];
                        step[i].rl[1] = pl[1];
                        step[i].used = 1;
                    }
                }
            }
        }
        /* join two words: "in genta"; the second one must be unknown */
        if (i + 1 < n && !fix_is_known(L, in[i + 1].t, in[i + 1].len) &&
            gap_is_blank(in[i].t + in[i].len, in[i + 1].t) &&
            in[i].k.n + in[i + 1].k.n <= FIX_MAXCP) {
            FixKey k = in[i].k;
            memcpy(k.c + k.n, in[i + 1].k.c,
                   (size_t)in[i + 1].k.n * sizeof *k.c);
            k.n += in[i + 1].k.n;
            k.mask |= in[i + 1].k.mask;
            r = NULL;
            d = fix_search(&k, ctx, nc, 0, FIX_RATIO_CTX, &r, &rl);
            if (!r) {
                d = (nc ? 1.0 : FIX_DICT_BIAS) + fix_search(&k, dic, nd, 0, FIX_RATIO_DICT,
                                               &r, &rl);
            }
            d += FIX_BOUNDARY;
            if (r && d + cost[i + 2] < cost[i]) {
                cost[i] = d + cost[i + 2];
                memset(&step[i], 0, sizeof step[i]);
                step[i].r[0] = r;
                step[i].rl[0] = rl;
                step[i].used = 2;
            }
        }
            if (suspect && !known) {
            const FixWord *w = fix_loan(&in[i].k, ctx, nc);

            if (w) {
                cost[i] = FIX_BOUNDARY + cost[i + 1];
                memset(&step[i], 0, sizeof step[i]);
                step[i].r[0] = w->t;
                step[i].rl[0] = w->len;
                step[i].used = 1;
            }
        }
        if (i + 1 < n && fix_glue(L, &in[i], &in[i + 1], ctx, nc)) {
            cost[i] = FIX_BOUNDARY + cost[i + 2];
            memset(&step[i], 0, sizeof step[i]);
            step[i].r[0] = in[i].t;
            step[i].rl[0] = in[i].len;
            step[i].r[1] = in[i + 1].t;
            step[i].rl[1] = in[i + 1].len;
            step[i].used = 2;
            step[i].glue = 1;
        }
    }

    /* rebuild, keeping the original punctuation around untouched words */
    sb_add(&sb, "");
    pos = phrase;
    for (i = 0; i < n; i += step[i].used) {
        const FixWord *last = &in[i + step[i].used - 1];
        const char *a = step[i].r[0] ? step[i].r[0] : in[i].t;
        size_t al = step[i].r[0] ? step[i].rl[0] : in[i].len;
        const char *parts[3];
        size_t lens[3];
        int q;

        parts[0] = pos;  lens[0] = (size_t)(in[i].t - pos);
        parts[1] = a;    lens[1] = al;
        parts[2] = step[i].r[1];  lens[2] = step[i].rl[1];
        for (q = 0; q < 3; q++) {
            size_t o;
            if (!parts[q])
                continue;
            if (q == 2 && !step[i].glue)
                sb_add(&sb, " ");
            for (o = 0; o < lens[q]; o++) {
                char one[2] = { parts[q][o], 0 };
                sb_add(&sb, one);
            }
        }
        pos = last->t + last->len;
    }
    sb_add(&sb, pos);
    if (sb.err)
        goto fail;
    free(in); free(ctx); free(cost); free(step);
    return sb.p;
fail:
    free(in); free(ctx); free(cost); free(step); free(sb.p);
    return NULL;
}

int phrase_to_curve_ex(const char *phrase, Curve *out, const char *lang,
                       int flags)
{
    char *fixed;
    int rc;

    if (!(flags & PHRASE_FIX_TYPOS) || !phrase || !out)
        return phrase_to_curve(phrase, out, lang);
    fixed = phrase_correct(phrase, lang, NULL, 0);
    if (!fixed) {
        memset(out, 0, sizeof *out);
        return -1;
    }
    rc = phrase_to_curve(fixed, out, lang);
    free(fixed);
    return rc;
}

/* Locale independent number output (always '.' as decimal point), at most
 * two decimals, trailing zeros removed. */
static void sb_num(SBuf *sb, double v)
{
    char buf[40];
    long long scaled;
    unsigned long long a;
    int neg, k;

    if (!(v == v) || v > 1e12 || v < -1e12)      /* NaN / absurd values */
        v = 0.0;
    scaled = (long long)(v * 100.0 + (v < 0 ? -0.5 : 0.5));
    neg = scaled < 0;
    a = (unsigned long long)(neg ? -scaled : scaled);
    k = (int)sizeof buf;
    buf[--k] = '\0';
    if (a % 100) {
        if (a % 10)
            buf[--k] = (char)('0' + a % 10);
        buf[--k] = (char)('0' + (a / 10) % 10);
        buf[--k] = '.';
    }
    a /= 100;
    do {
        buf[--k] = (char)('0' + a % 10);
        a /= 10;
    } while (a);
    if (neg)
        buf[--k] = '-';
    sb_add(sb, buf + k);
}

static void sb_uint(SBuf *sb, size_t v)
{
    char buf[32];
    int k = (int)sizeof buf;

    buf[--k] = '\0';
    do {
        buf[--k] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    sb_add(sb, buf + k);
}

/* Colour of curve number i: a fixed palette first, then golden-angle hues. */
static void svg_color(SBuf *sb, size_t i)
{
    static const char *const PALETTE[] = {
        "#e6194b", "#3c78d8", "#2e9e3e", "#f58220", "#8e44ad", "#00a6a6",
        "#c2185b", "#795548", "#6b8e23", "#1a237e"
    };

    if (i < sizeof PALETTE / sizeof *PALETTE) {
        sb_add(sb, PALETTE[i]);
    } else {
        sb_add(sb, "hsl(");
        sb_num(sb, (double)((i * 137u + i / 3u) % 360u));
        sb_add(sb, ",70%,42%)");
    }
}

/* Text with the XML special characters escaped. */
static void sb_text(SBuf *sb, const char *t)
{
    char one[2] = {0, 0};

    for (; *t; t++) {
        switch (*t) {
        case '&': sb_add(sb, "&amp;"); break;
        case '<': sb_add(sb, "&lt;"); break;
        case '>': sb_add(sb, "&gt;"); break;
        case '"': sb_add(sb, "&quot;"); break;
        default:  one[0] = *t; sb_add(sb, one); break;
        }
    }
}

/* Index in c->pts of control point k, or (size_t)-1 when the curve does not
 * have the layout produced by phrase_to_curve()/phrase_to_polyline(). */
static size_t ctrl_index(const Curve *c, size_t k)
{
    if (!c->word || !c->kind || c->n_ctrl == 0 || k >= c->n_ctrl)
        return (size_t)-1;
    if (c->n == c->n_ctrl)
        return k;
    if (c->n == (c->n_ctrl - 1) * CURVE_SAMPLES_PER_SEGMENT + 1)
        return k * CURVE_SAMPLES_PER_SEGMENT;
    return (size_t)-1;
}

char *phrase_curves_to_svg(const Curve *curve_list, size_t curve_list_size)
{
    SBuf sb = {NULL, 0, 0, 0};
    size_t i, k;
    int g;

    if (!curve_list && curve_list_size > 0)
        return NULL;

    sb_add(&sb, "<svg xmlns=\"http://www.w3.org/2000/svg\" "
                "viewBox=\"0 0 " SVG_PLANE_SIZE_STR " " SVG_PLANE_SIZE_STR "\" "
                "width=\"" SVG_PLANE_SIZE_STR "\" "
                "height=\"" SVG_PLANE_SIZE_STR "\" "
                "font-family=\"sans-serif\" font-size=\"14\">\n");
    sb_add(&sb, "<rect width=\"" SVG_PLANE_SIZE_STR "\" height=\""
                SVG_PLANE_SIZE_STR "\" fill=\"#fafafa\"/>\n");

    /* grid every 100 units with its labels */
    sb_add(&sb, "<g stroke=\"#dddddd\" stroke-width=\"1\">\n");
    for (g = 0; g <= 800; g += 100) {
        sb_add(&sb, "<line x1=\"");
        sb_num(&sb, g);
        sb_add(&sb, "\" y1=\"0\" x2=\"");
        sb_num(&sb, g);
        sb_add(&sb, "\" y2=\"" SVG_PLANE_SIZE_STR "\"/>\n<line x1=\"0\" y1=\"");
        sb_num(&sb, g);
        sb_add(&sb, "\" x2=\"" SVG_PLANE_SIZE_STR "\" y2=\"");
        sb_num(&sb, g);
        sb_add(&sb, "\"/>\n");
    }
    sb_add(&sb, "</g>\n<g fill=\"#999999\" font-size=\"11\">\n");
    for (g = 100; g <= 800; g += 100) {
        sb_add(&sb, "<text x=\"");
        sb_num(&sb, g + 2);
        sb_add(&sb, "\" y=\"12\">");
        sb_num(&sb, g);
        sb_add(&sb, "</text>\n<text x=\"2\" y=\"");
        sb_num(&sb, g - 2);
        sb_add(&sb, "\">");
        sb_num(&sb, g);
        sb_add(&sb, "</text>\n");
    }
    sb_add(&sb, "</g>\n");

    /* every dictionary word as a faint dot (one path, round caps) */
    sb_add(&sb, "<path stroke=\"#9aa5b1\" stroke-opacity=\"0.55\" "
                "stroke-width=\"3\" stroke-linecap=\"round\" d=\"");
    for (k = 0; k < ENGLISH_WORD_COUNT; k++) {
        sb_add(&sb, "M");
        sb_num(&sb, english_words[k].x);
        sb_add(&sb, " ");
        sb_num(&sb, english_words[k].y);
        sb_add(&sb, "h0");
    }
    sb_add(&sb, "\"/>\n");

    /* the curves / polylines, thick solid lines, one colour each */
    for (i = 0; i < curve_list_size; i++) {
        const Curve *c = &curve_list[i];

        if (!c->pts || c->n == 0)
            continue;
        sb_add(&sb, "<g fill=\"none\" stroke=\"");
        svg_color(&sb, i);
        sb_add(&sb, "\" stroke-width=\"4\" stroke-linecap=\"round\" "
                    "stroke-linejoin=\"round\" stroke-opacity=\"0.9\">\n");
        if (c->n > 1) {
            sb_add(&sb, "<polyline points=\"");
            for (k = 0; k < c->n; k++) {
                if (k)
                    sb_add(&sb, " ");
                sb_num(&sb, c->pts[k].x);
                sb_add(&sb, ",");
                sb_num(&sb, c->pts[k].y);
            }
            sb_add(&sb, "\"/>\n");
        }
        if (ctrl_index(c, 0) != (size_t)-1) {
            /* one marker per word: noun = square, verb = circle,
             * other = small dot; the word's text next to it */
            for (k = 0; k < c->n_ctrl; k++) {
                const Point *pt = &c->pts[ctrl_index(c, k)];

                if (c->kind[k] == CURVE_KIND_NOUN) {
                    sb_add(&sb, "<rect fill=\"");
                    svg_color(&sb, i);
                    sb_add(&sb, "\" stroke=\"#ffffff\" stroke-width=\"1.5\" "
                                "width=\"12\" height=\"12\" x=\"");
                    sb_num(&sb, pt->x - 6);
                    sb_add(&sb, "\" y=\"");
                    sb_num(&sb, pt->y - 6);
                } else {
                    int verb = c->kind[k] == CURVE_KIND_VERB;
                    sb_add(&sb, "<circle fill=\"");
                    svg_color(&sb, i);
                    sb_add(&sb, verb ? "\" stroke=\"#ffffff\" stroke-width=\"1.5\" r=\"7"
                                     : "\" stroke=\"none\" r=\"3.5");
                    sb_add(&sb, "\" cx=\"");
                    sb_num(&sb, pt->x);
                    sb_add(&sb, "\" cy=\"");
                    sb_num(&sb, pt->y);
                }
                sb_add(&sb, "\"/>\n");
            }
        } else {                                   /* no word info: start dot */
            sb_add(&sb, "<circle fill=\"");
            svg_color(&sb, i);
            sb_add(&sb, "\" stroke=\"#ffffff\" stroke-width=\"2\" r=\"7\" cx=\"");
            sb_num(&sb, c->pts[0].x);
            sb_add(&sb, "\" cy=\"");
            sb_num(&sb, c->pts[0].y);
            sb_add(&sb, "\"/>\n");
        }
        sb_add(&sb, "</g>\n");

        if (ctrl_index(c, 0) != (size_t)-1) {      /* labels, same colour */
            sb_add(&sb, "<g font-size=\"11\" paint-order=\"stroke\" "
                        "stroke=\"#ffffff\" stroke-width=\"3\" "
                        "stroke-linejoin=\"round\" fill=\"");
            svg_color(&sb, i);
            sb_add(&sb, "\">\n");
            for (k = 0; k < c->n_ctrl; k++) {
                const Point *pt = &c->pts[ctrl_index(c, k)];

                sb_add(&sb, "<text x=\"");
                sb_num(&sb, pt->x + 9);
                sb_add(&sb, "\" y=\"");
                sb_num(&sb, pt->y + ((i & 1) ? 19 : -8));
                sb_add(&sb, "\">");
                sb_text(&sb, c->word[k] ? c->word[k] : "");
                sb_add(&sb, "</text>\n");
            }
            sb_add(&sb, "</g>\n");
        }
    }

    /* legend */
    if (curve_list_size > 0) {
        size_t shown = 0;

        sb_add(&sb, "<g>\n");
        for (i = 0; i < curve_list_size && shown < 20; i++) {
            const Curve *c = &curve_list[i];

            if (!c->pts || c->n == 0)
                continue;
            sb_add(&sb, "<rect width=\"22\" height=\"5\" rx=\"2\" fill=\"");
            svg_color(&sb, i);
            sb_add(&sb, "\" x=\"" "620" "\" y=\"");
            sb_num(&sb, 18 + (double)shown * 20);
            sb_add(&sb, "\"/>\n<text x=\"648\" y=\"");
            sb_num(&sb, 24 + (double)shown * 20);
            sb_add(&sb, "\" fill=\"#333333\">#");
            sb_uint(&sb, i + 1);
            sb_add(&sb, c->n == c->n_ctrl ? " polyline, " : " curve, ");
            sb_uint(&sb, c->n_ctrl);
            sb_add(&sb, " words</text>\n");
            shown++;
        }
        {   /* key of the point shapes */
            double y0 = 18 + (double)shown * 20 + 14;

            sb_add(&sb, "<rect fill=\"#555555\" width=\"12\" height=\"12\" x=\"620\" y=\"");
            sb_num(&sb, y0);
            sb_add(&sb, "\"/>\n<text x=\"638\" y=\"");
            sb_num(&sb, y0 + 10);
            sb_add(&sb, "\" fill=\"#333333\">noun</text>\n"
                        "<circle fill=\"#555555\" r=\"7\" cx=\"700\" cy=\"");
            sb_num(&sb, y0 + 6);
            sb_add(&sb, "\"/>\n<text x=\"712\" y=\"");
            sb_num(&sb, y0 + 10);
            sb_add(&sb, "\" fill=\"#333333\">verb</text>\n"
                        "<circle fill=\"#555555\" r=\"3.5\" cx=\"772\" cy=\"");
            sb_num(&sb, y0 + 6);
            sb_add(&sb, "\"/>\n<text x=\"782\" y=\"");
            sb_num(&sb, y0 + 10);
            sb_add(&sb, "\" fill=\"#333333\">other</text>\n");
        }
        sb_add(&sb, "</g>\n");
    }

    sb_add(&sb, "</svg>\n");
    if (sb.err) {
        free(sb.p);
        return NULL;
    }
    return sb.p;
}

/* ====================================================================== */
/*  Document splitting (txt / md) into small passages                     */
/* ====================================================================== */
/*
 * phrase_document_split() turns a whole document into a list of small
 * passages (see phrase_curve.h). Pipeline:
 *
 *   1. scan   line by line: blank lines, headings, list items, code
 *             fences, tables, rules, block quotes and front matter decide
 *             where a block (paragraph / list item) starts and ends; the
 *             text of a block is cleaned (markdown marks, links, URLs,
 *             line breaks, runs of blanks) and counted in words;
 *   2. pack   blocks longer than max_words are cut at sentence ends (and,
 *             for a sentence longer than max_words, at word boundaries);
 *             blocks shorter than min_words are merged with the next one
 *             of the same section; every passage is emitted.
 */

typedef struct { char *p; size_t n, cap; } PdBuf;

typedef struct {
    char  *text;            /* cleaned text, malloc'd (NULL once moved)    */
    size_t words;
    size_t off, end;        /* byte range in the source document           */
    size_t line;            /* 1-based line of the first word              */
    size_t sec;             /* section counter (changes at headings/rules) */
    size_t page;            /* PDF page (1-based), 0 otherwise             */
    const char *head;       /* nearest heading (owned by PdCtx), or NULL   */
} PdBlock;

typedef struct { size_t conv, src; } PdMark;  /* converted pos -> source pos */

typedef struct {
    PdBlock *b;   size_t nb, capb;
    char   **heads; size_t nh, caph;
    PdBuf    cur;
    size_t   cur_off, cur_end, cur_line, cur_lines;
    size_t   sec;
    size_t   page;
    const char *head;
    int      md, keep_code;
    int      html;                     /* text comes from pd_html_to_text() */
    const char *src; size_t src_len;   /* the original document (html)      */
    PdMark  *marks; size_t nmarks;     /* offset map (html)                 */
    size_t   lc_off, lc_line;          /* line-number cursor (html)         */
} PdCtx;

typedef struct { PhraseChunk *v; size_t n, cap; } PdOut;

typedef struct { size_t s, e, w; } PdSent;

static int pd_reserve(PdBuf *b, size_t extra)
{
    if (b->n + extra + 1 > b->cap) {
        size_t nc = b->cap ? b->cap : 128;
        char *np;

        while (nc < b->n + extra + 1)
            nc *= 2;
        np = (char *)realloc(b->p, nc);
        if (!np)
            return -1;
        b->p = np;
        b->cap = nc;
    }
    return 0;
}

static int pd_putc(PdBuf *b, char c)
{
    if (pd_reserve(b, 1))
        return -1;
    b->p[b->n++] = c;
    b->p[b->n] = 0;
    return 0;
}

static int pd_put(PdBuf *b, const char *s, size_t n)
{
    if (pd_reserve(b, n))
        return -1;
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
    return 0;
}

static char *pd_dup(const char *s, size_t n)
{
    char *r = (char *)malloc(n + 1);

    if (!r)
        return NULL;
    memcpy(r, s, n);
    r[n] = 0;
    return r;
}

static int pd_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static int pd_digit(int c) { return c >= '0' && c <= '9'; }
static int pd_alnum(int c) { return pd_alpha(c) || pd_digit(c); }
static int pd_punct(int c) { return c > 32 && c < 127 && !pd_alnum(c); }

static int pd_ieq_n(const char *a, const char *lit, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++) {
        int x = (unsigned char)a[i], y = (unsigned char)lit[i];

        if (x >= 'A' && x <= 'Z')
            x += 32;
        if (x != y)
            return 0;
    }
    return 1;
}

static int pd_eq(const char *a, const char *b, const char *lit)
{
    size_t n = strlen(lit);

    return (size_t)(b - a) == n && memcmp(a, lit, n) == 0;
}

/* Number of words, counted the way the curve builder splits a phrase. */
static size_t pd_count_words(const char *s, size_t n)
{
    const char *p = s, *end = s + n, *tok;
    size_t tl, k = 0;

    while (next_token(&p, end, 3, &tok, &tl))
        k++;
    return k;
}

/* ---------- text cleaning ---------- */

static int pd_url_stop(char c)
{
    return c == ' ' || c == '\t' || c == '<' || c == '>' || c == '"' ||
           c == '[' || c == ']' || (unsigned char)c < 0x20;
}

static int pd_is_url(const char *s, const char *e, const char *s0)
{
    size_t n = (size_t)(e - s);

    if (s > s0 && pd_alnum((unsigned char)s[-1]))
        return 0;
    if (n >= 8 && pd_ieq_n(s, "https://", 8)) return 1;
    if (n >= 7 && pd_ieq_n(s, "http://", 7))  return 1;
    if (n >= 6 && pd_ieq_n(s, "ftp://", 6))   return 1;
    if (n >= 5 && pd_ieq_n(s, "www.", 4) && pd_alpha((unsigned char)s[4]))
        return 1;
    return 0;
}

/* Appends s[0..e) to b: blanks and control characters collapse to one
 * space (a space is put between the old content of b and the new text),
 * URLs are dropped and, with md, so are the markdown marks (emphasis,
 * code ticks, link targets, images' "!", footnote numbers, HTML tags,
 * table bars). Nothing is added when the line holds no visible text. */
static int pd_clean(PdBuf *b, const char *s, const char *e, int md)
{
    const char *s0 = s;
    int sp = b->n > 0;

    while (s < e) {
        unsigned char ch = (unsigned char)*s;
        char out;

        if (ch == ' ' || ch == '\t' || ch < 0x20 || ch == 0x7F) {
            sp = 1;
            s++;
            continue;
        }
        if (ch == 0xC2 && s + 1 < e && (unsigned char)s[1] == 0xA0) {
            sp = 1;                                      /* NBSP */
            s += 2;
            continue;
        }
        if ((ch == 'h' || ch == 'H' || ch == 'f' || ch == 'F' ||
             ch == 'w' || ch == 'W') && pd_is_url(s, e, s0)) {
            const char *u = s;

            while (u < e && !pd_url_stop(*u))
                u++;
            while (u > s && strchr(".,;:!?)'", u[-1]))
                u--;                    /* keep the punctuation after it */
            if (u < e && *u && strchr(".,;:!?)'", *u))
                sp = 0;
            s = u;
            continue;
        }
        if (md) {
            if (ch == '\\' && s + 1 < e && pd_punct((unsigned char)s[1])) {
                out = s[1];
                s += 2;
                goto emit;
            }
            if (ch == '`' || ch == '*' || ch == '~') {
                s++;
                continue;
            }
            if (ch == '_') {
                int prev_al = b->n > 0 && !sp && pd_alnum((unsigned char)b->p[b->n - 1]);
                int next_al = s + 1 < e && pd_alnum((unsigned char)s[1]);

                s++;
                if (prev_al && next_al)
                    sp = 1;                              /* snake_case */
                continue;
            }
            if (ch == '!' && s + 1 < e && s[1] == '[') {
                s++;
                continue;
            }
            if (ch == '[') {
                const char *q = s + 1;

                while (q < e && pd_digit((unsigned char)*q))
                    q++;
                if (q > s + 1 && q < e && *q == ']' &&
                    !(q + 1 < e && q[1] == '(')) {       /* [12] */
                    s = q + 1;
                    continue;
                }
                s++;
                continue;
            }
            if (ch == ']') {
                s++;
                if (s < e && *s == '(') {                /* link target */
                    int depth = 0;

                    while (s < e) {
                        if (*s == '(')
                            depth++;
                        else if (*s == ')' && --depth == 0) {
                            s++;
                            break;
                        }
                        s++;
                    }
                }
                continue;
            }
            if (ch == '|') {
                sp = 1;
                s++;
                continue;
            }
            if (ch == '<' && s + 1 < e &&
                (pd_alpha((unsigned char)s[1]) || s[1] == '/' || s[1] == '!')) {
                const char *g = s + 1;

                while (g < e && *g != '>')
                    g++;
                if (g < e) {                             /* HTML tag */
                    s = g + 1;
                    sp = 1;
                    continue;
                }
            }
        }
        out = (char)ch;
        s++;
    emit:
        if (sp) {
            if (b->n > 0 && b->p[b->n - 1] != ' ' && pd_putc(b, ' '))
                return -1;
            sp = 0;
        }
        if (pd_putc(b, out))
            return -1;
    }
    return 0;
}

/* ---------- line classification ---------- */

/* "---", "***", "___", "===" (3 or more of one of them, blanks allowed). */
static int pd_is_rule(const char *a, const char *b)
{
    char ch = 0;
    size_t k = 0;

    for (; a < b; a++) {
        if (*a == ' ' || *a == '\t')
            continue;
        if (*a != '-' && *a != '*' && *a != '_' && *a != '=')
            return 0;
        if (ch && *a != ch)
            return 0;
        ch = *a;
        k++;
    }
    return k >= 3;
}

static int pd_is_table_sep(const char *a, const char *b)
{
    int bar = 0, dash = 0;

    for (; a < b; a++) {
        if (*a == '|') bar = 1;
        else if (*a == '-') dash = 1;
        else if (*a != ':' && *a != ' ' && *a != '\t') return 0;
    }
    return bar && dash;
}

/* Length of a list marker ("- ", "* ", "+ ", "• ", "12. ", "3) ") at a. */
static size_t pd_list_marker(const char *a, const char *b)
{
    size_t d;

    if (a + 1 < b && (*a == '-' || *a == '*' || *a == '+') &&
        (a[1] == ' ' || a[1] == '\t'))
        return 2;
    if (b - a >= 4 && (unsigned char)a[0] == 0xE2 && (unsigned char)a[1] == 0x80 &&
        (unsigned char)a[2] == 0xA2 && a[3] == ' ')
        return 4;
    for (d = 0; a + d < b && d < 4 && pd_digit((unsigned char)a[d]); d++)
        ;
    if (d >= 1 && d <= 3 && a + d + 1 < b && (a[d] == '.' || a[d] == ')') &&
        (a[d + 1] == ' ' || a[d + 1] == '\t'))
        return d + 2;
    return 0;
}

static int pd_has_closing(const char *p, const char *end)
{
    int lines = 0;

    while (p < end && lines++ < 200) {
        const char *a = p, *b;

        while (p < end && *p != '\n' && *p != '\r')
            p++;
        b = p;
        while (p < end && (*p == '\n' || *p == '\r'))
            p++;
        while (b > a && (b[-1] == ' ' || b[-1] == '\t'))
            b--;
        if (pd_eq(a, b, "---") || pd_eq(a, b, "..."))
            return 1;
    }
    return 0;
}

#ifndef PHRASE_NO_RICH_TEXT   /* ---- rich text: HTML ---- */
/* ---------- HTML -> text ---------- */
/*
 * pd_html_to_text() turns a web page into a text with the structure the
 * scanner understands: paragraphs separated by blank lines, and lines that
 * start with a control character as structure marks (cannot occur in real
 * text, which has its control characters turned into blanks):
 *     "\x01H title"   heading        "\x01L item"   list item
 *     "\x01R"         horizontal rule (new section)
 * The text of <script>, <style>, <head>, <svg>, <iframe>, <select>, <button>,
 * <noscript>, <template>, <canvas> ..., of <pre> (unless
 * PHRASE_DOC_KEEP_CODE) and, unless PHRASE_DOC_HTML_ALL, of <nav>, <aside>
 * and <footer> is dropped. Unless PHRASE_DOC_HTML_ALL, when the page has a
 * <main> only its content is converted. <title> becomes the first heading.
 * Entities are decoded.
 * Checkpoints (converted position -> source position) are recorded at every
 * break of the text so that offsets can be reported in the original page.
 */

typedef struct {
    PdBuf   out;
    PdMark *mk;
    size_t  nmk, capmk;
    int     pend, sp, gap, in_head;
    const char *prefix;
} PdH;

static const char *const PD_H_SKIP[] = {
    "script", "style", "noscript", "svg", "template", "head", "iframe",
    "canvas", "select", "button", "object", "embed", "math", NULL
};
static const char *const PD_H_CHROME[] = { "nav", "aside", "footer", NULL };
static const char *const PD_H_BLOCK[] = {
    "p", "div", "section", "article", "main", "header", "blockquote", "ul",
    "ol", "dl", "dd", "dt", "table", "thead", "tbody", "tfoot", "tr", "caption",
    "figure", "figcaption", "address", "fieldset", "details", "summary",
    "form", "body", "html", "center", "pre", NULL
};

static const struct { const char *n; unsigned cp; } PD_ENT[] = {
    {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''},
    {"nbsp", 0xA0}, {"hellip", 0x2026}, {"mdash", 0x2014}, {"ndash", 0x2013},
    {"lsquo", 0x2018}, {"rsquo", 0x2019}, {"ldquo", 0x201C}, {"rdquo", 0x201D},
    {"laquo", 0xAB}, {"raquo", 0xBB}, {"bull", 0x2022}, {"copy", 0xA9},
    {"reg", 0xAE}, {"trade", 0x2122}, {"euro", 0x20AC}, {"szlig", 0xDF},
    {"Agrave", 0xC0}, {"Aacute", 0xC1}, {"Acirc", 0xC2}, {"Atilde", 0xC3},
    {"Auml", 0xC4}, {"Aring", 0xC5}, {"Ccedil", 0xC7}, {"Egrave", 0xC8},
    {"Eacute", 0xC9}, {"Ecirc", 0xCA}, {"Euml", 0xCB}, {"Igrave", 0xCC},
    {"Iacute", 0xCD}, {"Icirc", 0xCE}, {"Iuml", 0xCF}, {"Ntilde", 0xD1},
    {"Ograve", 0xD2}, {"Oacute", 0xD3}, {"Ocirc", 0xD4}, {"Otilde", 0xD5},
    {"Ouml", 0xD6}, {"Oslash", 0xD8}, {"Ugrave", 0xD9}, {"Uacute", 0xDA},
    {"Ucirc", 0xDB}, {"Uuml", 0xDC}, {"Yacute", 0xDD}, {"Abreve", 0x102},
    {"Ccaron", 0x10C}, {"Scedil", 0x15E}, {"Scaron", 0x160}, {"Tcedil", 0x162},
    {"Zcaron", 0x17D}, {NULL, 0}
};

static unsigned pd_ent_cp(const char *nm)
{
    size_t k;
    char up[12];

    for (k = 0; PD_ENT[k].n; k++)
        if (strcmp(PD_ENT[k].n, nm) == 0)
            return PD_ENT[k].cp;
    if (nm[0] >= 'a' && nm[0] <= 'z' && strlen(nm) < sizeof up) {
        strcpy(up, nm);                             /* eacute <- Eacute + 32 */
        up[0] = (char)(up[0] - 32);
        for (k = 0; PD_ENT[k].n; k++)
            if (PD_ENT[k].cp >= 0xC0 && PD_ENT[k].cp < 0x200 &&
                strcmp(PD_ENT[k].n, up) == 0)
                return PD_ENT[k].cp + (PD_ENT[k].cp < 0x100 ? 32u : 1u);
    }
    return 0;
}

/* Decodes the entity at h[i] ('&'); returns the source bytes it uses (0 = not
 * an entity), the UTF-8 result in out[0..*olen). */
static size_t pd_entity(const char *h, size_t i, size_t to, char *out, size_t *olen)
{
    size_t j = i + 1;
    unsigned cp = 0;

    if (j < to && h[j] == '#') {
        int hex = 0;
        size_t d = 0;

        j++;
        if (j < to && (h[j] == 'x' || h[j] == 'X')) {
            hex = 1;
            j++;
        }
        for (; j < to && d < 8; j++, d++) {
            int c = (unsigned char)h[j], v;

            if (c >= '0' && c <= '9') v = c - '0';
            else if (hex && c >= 'a' && c <= 'f') v = c - 'a' + 10;
            else if (hex && c >= 'A' && c <= 'F') v = c - 'A' + 10;
            else break;
            cp = cp * (hex ? 16u : 10u) + (unsigned)v;
        }
        if (d == 0 || j >= to || h[j] != ';')
            return 0;
        j++;
    } else {
        char nm[12];
        size_t nl = 0;

        while (j < to && nl < 11 && pd_alnum((unsigned char)h[j]))
            nm[nl++] = h[j++];
        if (nl == 0 || j >= to || h[j] != ';')
            return 0;
        nm[nl] = 0;
        j++;
        cp = pd_ent_cp(nm);
    }
    if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000))
        return 0;
    if (cp < 0x20 || cp == 0xA0 || cp == ' ') {
        out[0] = ' ';
        *olen = 1;
    } else {
        *olen = utf8_encode(cp, out);
    }
    return j - i;
}

/* Case-insensitive search for lit in s[0..n). */
static const char *pd_ifind(const char *s, size_t n, const char *lit)
{
    size_t l = strlen(lit), i;

    if (l == 0 || n < l)
        return NULL;
    for (i = 0; i + l <= n; i++)
        if (pd_ieq_n(s + i, lit, l))
            return s + i;
    return NULL;
}

static int pd_in(const char *n, const char *const *l)
{
    size_t k;

    for (k = 0; l[k]; k++)
        if (strcmp(n, l[k]) == 0)
            return 1;
    return 0;
}

static int pd_h_mark(PdH *s, size_t src)
{
    if (s->nmk == s->capmk) {
        size_t nc = s->capmk ? s->capmk * 2 : 256;
        PdMark *nm = (PdMark *)realloc(s->mk, nc * sizeof *nm);

        if (!nm)
            return -1;
        s->mk = nm;
        s->capmk = nc;
    }
    s->mk[s->nmk].conv = s->out.n;
    s->mk[s->nmk].src = src;
    s->nmk++;
    return 0;
}

static void pd_h_break(PdH *s, int lvl)
{
    if (s->in_head)
        s->sp = 1;                      /* a heading stays on one line */
    else if (lvl > s->pend)
        s->pend = lvl;
}

/* Visible text bytes b[0..n) that come from source position src. */
static int pd_h_put(PdH *s, const char *b, size_t n, size_t src)
{
    if (s->out.n) {
        if (s->pend) {
            if (pd_putc(&s->out, '\n') || (s->pend > 1 && pd_putc(&s->out, '\n')))
                return -1;
        } else if (s->sp && s->out.p[s->out.n - 1] != ' ' &&
                   s->out.p[s->out.n - 1] != '\n') {
            if (pd_putc(&s->out, ' '))
                return -1;
        }
    }
    if (s->prefix) {
        if (pd_put(&s->out, s->prefix, strlen(s->prefix)))
            return -1;
        s->prefix = NULL;
    }
    if (s->gap || s->nmk == 0) {
        if (pd_h_mark(s, src))
            return -1;
        s->gap = 0;
    }
    if (pd_put(&s->out, b, n))
        return -1;
    s->pend = 0;
    s->sp = 0;
    return 0;
}

/* The tag, comment or declaration at h[i] ('<'): handles it and returns the
 * position after it; returns i when it is not a tag (a lone '<' is text) and
 * (size_t)-1 on out of memory. */
static size_t pd_h_tag(PdH *s, const char *h, size_t i, size_t to, int flags)
{
    size_t j = i + 1, nl = 0;
    int closing = 0;
    char name[16], q = 0;

    if (j >= to)
        return i;
    if (h[j] == '!' || h[j] == '?') {
        if (j + 2 < to && h[j] == '!' && h[j + 1] == '-' && h[j + 2] == '-') {
            const char *e = pd_ifind(h + j + 3, to - j - 3, "-->");

            return e ? (size_t)(e - h) + 3 : to;
        }
        while (j < to && h[j] != '>')
            j++;
        return j < to ? j + 1 : to;
    }
    if (h[j] == '/') {
        closing = 1;
        j++;
    }
    if (j >= to || !pd_alpha((unsigned char)h[j]))
        return i;
    while (j < to && pd_alnum((unsigned char)h[j])) {
        if (nl < 15)
            name[nl++] = (char)((h[j] >= 'A' && h[j] <= 'Z') ? h[j] + 32 : h[j]);
        j++;
    }
    name[nl] = 0;
    while (j < to) {                                /* end of the tag */
        if (q) {
            if (h[j] == q)
                q = 0;
        } else if (h[j] == '"' || h[j] == '\'') {
            q = h[j];
        } else if (h[j] == '>') {
            break;
        }
        j++;
    }
    if (j >= to)
        return i;                                   /* unterminated: text */
    j++;

    if (!closing) {
        int chrome = !(flags & PHRASE_DOC_HTML_ALL) && pd_in(name, PD_H_CHROME);
        int pre = strcmp(name, "pre") == 0 && !(flags & PHRASE_DOC_KEEP_CODE);

        if (pd_in(name, PD_H_SKIP) || chrome || pre) {
            char close[20];
            const char *e;

            close[0] = '<';
            close[1] = '/';
            memcpy(close + 2, name, nl + 1);
            e = pd_ifind(h + j, to - j, close);
            if (e) {
                size_t k = (size_t)(e - h) + 2 + nl;

                while (k < to && h[k] != '>')
                    k++;
                if (chrome || pre)
                    pd_h_break(s, 2);
                else
                    s->sp = 1;
                return k < to ? k + 1 : to;
            }
            if (strcmp(name, "script") == 0 || strcmp(name, "style") == 0)
                return to;                          /* unclosed: all is code */
        }
    }
    if (name[0] == 'h' && name[1] >= '1' && name[1] <= '6' && name[2] == 0) {
        if (!closing) {
            pd_h_break(s, 2);
            s->in_head = 1;
            s->prefix = "\x01H ";
        } else {
            s->in_head = 0;
            s->prefix = NULL;
            pd_h_break(s, 2);
        }
    } else if (strcmp(name, "li") == 0) {
        if (!closing) {
            pd_h_break(s, 1);
            s->prefix = "\x01L ";
        } else {
            s->prefix = NULL;
        }
    } else if (strcmp(name, "br") == 0) {
        pd_h_break(s, 1);
    } else if (strcmp(name, "hr") == 0) {
        pd_h_break(s, 2);
        if (!s->in_head && s->out.n) {
            if (pd_put(&s->out, "\n\n\x01R", 4))
                return (size_t)-1;
            s->pend = 2;
            s->prefix = NULL;
        }
    } else if (strcmp(name, "td") == 0 || strcmp(name, "th") == 0) {
        s->sp = 1;
    } else if (pd_in(name, PD_H_BLOCK)) {
        pd_h_break(s, 2);
    }
    return j;
}

static int pd_h_run(PdH *s, const char *h, size_t i, size_t to, int flags)
{
    while (i < to) {
        unsigned char ch = (unsigned char)h[i];

        if (ch == '<') {
            size_t j = pd_h_tag(s, h, i, to, flags);

            if (j == (size_t)-1)
                return -1;
            if (j != i) {
                i = j;
                s->gap = 1;
                continue;
            }
        }
        if (ch == '&') {
            char eb[8];
            size_t el = 0, used = pd_entity(h, i, to, eb, &el);

            if (used) {
                if (el == 1 && eb[0] == ' ')
                    s->sp = 1;
                else if (pd_h_put(s, eb, el, i))
                    return -1;
                i += used;
                s->gap = 1;
                continue;
            }
        }
        if (ch == ' ' || ch < 0x20 || ch == 0x7F) {
            if (ch != ' ' || (i + 1 < to && (h[i + 1] == ' ' ||
                                             (unsigned char)h[i + 1] < 0x20)))
                s->gap = 1;
            s->sp = 1;
            i++;
            continue;
        }
        if (ch == 0xC2 && i + 1 < to && (unsigned char)h[i + 1] == 0xA0) {
            s->sp = 1;
            s->gap = 1;
            i += 2;
            continue;
        }
        if (pd_h_put(s, h + i, 1, i))
            return -1;
        i++;
    }
    return 0;
}

/* The content of the first <name ...>...</name> of h[0..len): 1 and its
 * range, or 0. */
static int pd_find_el(const char *h, size_t len, const char *name,
                      size_t *cs, size_t *ce)
{
    char open[20], close[20];
    size_t nl = strlen(name), from = 0;
    const char *p, *e;

    open[0] = '<';
    memcpy(open + 1, name, nl + 1);
    memcpy(close, "</", 2);
    memcpy(close + 2, name, nl + 1);
    while ((p = pd_ifind(h + from, len - from, open)) != NULL) {
        size_t k = (size_t)(p - h) + 1 + nl;

        if (k < len && (h[k] == '>' || h[k] == ' ' || h[k] == '\t' ||
                        h[k] == '\n' || h[k] == '\r' || h[k] == '/')) {
            while (k < len && h[k] != '>')
                k++;
            if (k >= len)
                return 0;
            k++;
            e = pd_ifind(h + k, len - k, close);
            *cs = k;
            *ce = e ? (size_t)(e - h) : len;
            return 1;
        }
        from = (size_t)(p - h) + 1;
    }
    return 0;
}

static int pd_html_to_text(const char *h, size_t len, int flags, PdBuf *out,
                           PdMark **marks, size_t *nmarks)
{
    PdH s;
    size_t from = 0, to = len, a, b;
    int rc;

    memset(&s, 0, sizeof s);
    if (len >= 3 && memcmp(h, "\xEF\xBB\xBF", 3) == 0)
        from = 3;
    if (pd_find_el(h, len, "title", &a, &b)) {
        s.prefix = "\x01H ";
        s.in_head = 1;
        s.gap = 1;
        rc = pd_h_run(&s, h, a, b, flags);
        s.in_head = 0;
        s.prefix = NULL;
        s.pend = 2;
        if (rc)
            goto fail;
    }
    if (!(flags & PHRASE_DOC_HTML_ALL) && pd_find_el(h, len, "main", &a, &b)) {
        from = a;
        to = b;
    }
    s.gap = 1;
    if (pd_h_run(&s, h, from, to, flags))
        goto fail;
    *out = s.out;
    *marks = s.mk;
    *nmarks = s.nmk;
    return 0;
fail:
    free(s.out.p);
    free(s.mk);
    return -1;
}

static int pd_looks_html(const char *t, size_t len)
{
    size_t n = len < 4096 ? len : 4096, i = 0, k;
    static const char *const tags[] = {
        "<html", "<head", "<body", "<p>", "<p ", "<div", "<h1", "<h2", "<h3",
        "<article", "<section", "<title", "<ul", "<table", "<meta", NULL
    };

    if (n >= 3 && memcmp(t, "\xEF\xBB\xBF", 3) == 0)
        i = 3;
    while (i < n && (t[i] == ' ' || t[i] == '\t' || t[i] == '\n' || t[i] == '\r'))
        i++;
    if (i >= n || t[i] != '<')
        return 0;
    if (pd_ifind(t + i, n - i, "<!doctype html"))
        return 1;
    for (k = 0; tags[k]; k++)
        if (pd_ifind(t + i, n - i, tags[k]))
            return 1;
    return 0;
}

#endif /* !PHRASE_NO_RICH_TEXT (HTML) */

/* Source position of a position of the converted text. */
static size_t pd_map(const PdCtx *c, size_t pos)
{
    size_t lo = 0, hi = c->nmarks, r;

    if (!c->marks || !hi)
        return pos;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;

        if (c->marks[mid].conv <= pos)
            lo = mid + 1;
        else
            hi = mid;
    }
    r = lo == 0 ? c->marks[0].src : c->marks[lo - 1].src + (pos - c->marks[lo - 1].conv);
    return r > c->src_len ? c->src_len : r;
}

static size_t pd_src_line(PdCtx *c, size_t off)
{
    size_t i;

    if (off < c->lc_off || c->lc_line == 0) {
        c->lc_off = 0;
        c->lc_line = 1;
    }
    for (i = c->lc_off; i < off && i < c->src_len; i++)
        if (c->src[i] == '\n')
            c->lc_line++;
    c->lc_off = off;
    return c->lc_line;
}

/* ---------- blocks ---------- */

static int pd_flush(PdCtx *c)
{
    PdBlock *b;
    size_t w;

    if (c->cur.n == 0) {
        c->cur_lines = 0;
        return 0;
    }
    w = pd_count_words(c->cur.p, c->cur.n);
    if (w == 0) {                       /* only marks / numbers' dust */
        c->cur.n = 0;
        c->cur.p[0] = 0;
        c->cur_lines = 0;
        return 0;
    }
    if (c->nb == c->capb) {
        size_t nc = c->capb ? c->capb * 2 : 64;
        PdBlock *nb = (PdBlock *)realloc(c->b, nc * sizeof *nb);

        if (!nb)
            return -1;
        c->b = nb;
        c->capb = nc;
    }
    b = &c->b[c->nb++];
    b->text = c->cur.p;
    b->words = w;
    b->off = c->cur_off;
    b->end = c->cur_end;
    b->line = c->cur_line;
    b->sec = c->sec;
    b->page = c->page;
    b->head = c->head;
    c->cur.p = NULL;
    c->cur.n = c->cur.cap = 0;
    c->cur_lines = 0;
    return 0;
}

/* Starts a new section whose heading is the malloc'd string h (owned by the
 * context from here on); h may be NULL (a rule: new section, same heading). */
static int pd_new_section(PdCtx *c, char *h)
{
    if (pd_flush(c)) {
        free(h);
        return -1;
    }
    c->sec++;
    if (h) {
        if (c->nh == c->caph) {
            size_t nc = c->caph ? c->caph * 2 : 16;
            char **nv = (char **)realloc(c->heads, nc * sizeof *nv);

            if (!nv) {
                free(h);
                return -1;
            }
            c->heads = nv;
            c->caph = nc;
        }
        c->heads[c->nh++] = h;
        c->head = h;
    }
    return 0;
}

static int pd_add_line(PdCtx *c, const char *base, const char *a,
                       const char *b, size_t line_no, int md)
{
    int was_empty = c->cur.n == 0;
    size_t before = c->cur.n;

    if (pd_clean(&c->cur, a, b, md))
        return -1;
    if (c->cur.n == before)             /* nothing visible on this line */
        return 0;
    if (was_empty) {
        c->cur_off = (size_t)(a - base);
        c->cur_line = line_no;
        if (c->html) {
            c->cur_off = pd_map(c, c->cur_off);
            c->cur_line = pd_src_line(c, c->cur_off);
        }
        c->cur_lines = 0;
    }
    c->cur_lines++;
    c->cur_end = c->html ? pd_map(c, (size_t)(b - base) - 1) + 1
                         : (size_t)(b - base);
    return 0;
}

static int pd_scan(PdCtx *c, const char *text, size_t len)
{
    const char *p = text, *end = text + len;
    size_t line_no = 0;
    int in_fence = 0, in_front = 0;
    char fch = 0;

    if (len >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0)
        p += 3;
    while (p < end) {
        const char *ls = p, *le = p, *a, *b;

        line_no++;
        while (le < end && *le != '\n' && *le != '\r')
            le++;
        p = le;
        if (p < end) {
            if (*p == '\r' && p + 1 < end && p[1] == '\n')
                p += 2;
            else
                p++;
        }
        a = ls;
        b = le;
        while (a < b && (*a == ' ' || *a == '\t'))
            a++;
        while (b > a && (b[-1] == ' ' || b[-1] == '\t'))
            b--;

        if (in_front) {
            if (pd_eq(a, b, "---") || pd_eq(a, b, "..."))
                in_front = 0;
            continue;
        }
        if (in_fence) {
            if (b - a >= 3 && a[0] == fch && a[1] == fch && a[2] == fch) {
                in_fence = 0;
                if (pd_flush(c))
                    return -1;
                continue;
            }
            if (!c->keep_code)
                continue;
            if (a == b) {
                if (pd_flush(c))
                    return -1;
                continue;
            }
            if (pd_add_line(c, text, a, b, line_no, 0))
                return -1;
            continue;
        }
        if (a == b) {
            if (pd_flush(c))
                return -1;
            continue;
        }
        if (c->html) {                      /* text made by pd_html_to_text */
            if ((unsigned char)*a == 1 && b - a >= 2) {
                char k = a[1];

                a += 2;
                while (a < b && *a == ' ')
                    a++;
                if (k == 'H') {
                    PdBuf h = { NULL, 0, 0 };

                    if (pd_clean(&h, a, b, 0)) {
                        free(h.p);
                        return -1;
                    }
                    if (pd_new_section(c, h.n ? h.p : NULL))
                        return -1;
                    if (!h.n)
                        free(h.p);
                    continue;
                }
                if (k == 'R') {
                    if (pd_new_section(c, NULL))
                        return -1;
                    continue;
                }
                if (k == 'P') {                         /* PDF page start */
                    if (pd_flush(c))
                        return -1;
                    c->page++;
                    continue;
                }
                if (k == 'L' && pd_flush(c))
                    return -1;
            }
            if (a < b && pd_add_line(c, text, a, b, line_no, 0))
                return -1;
            continue;
        }

        if (c->md) {
            if (line_no == 1 && pd_eq(a, b, "---") && pd_has_closing(p, end)) {
                in_front = 1;                           /* YAML front matter */
                continue;
            }
            if (b - a >= 3 && (a[0] == '`' || a[0] == '~') &&
                a[1] == a[0] && a[2] == a[0]) {
                if (pd_flush(c))
                    return -1;
                in_fence = 1;
                fch = a[0];
                continue;
            }
            if (*a == '#') {
                const char *q = a;

                while (q < b && *q == '#')
                    q++;
                if (q - a <= 6 && (q == b || *q == ' ' || *q == '\t')) {
                    PdBuf h = { NULL, 0, 0 };
                    const char *he = b;

                    while (he > q && (he[-1] == '#' || he[-1] == ' ' || he[-1] == '\t'))
                        he--;
                    if (pd_clean(&h, q, he, 1)) {
                        free(h.p);
                        return -1;
                    }
                    if (pd_new_section(c, h.n ? h.p : NULL))
                        return -1;
                    if (!h.n)
                        free(h.p);
                    continue;
                }
            }
            if (pd_is_table_sep(a, b))
                continue;
        }
        if (pd_is_rule(a, b)) {
            if (c->md && c->cur_lines == 1 && c->cur.n && (*a == '=' || *a == '-')) {
                char *h = c->cur.p;             /* setext heading */

                c->cur.p = NULL;
                c->cur.n = c->cur.cap = 0;
                c->cur_lines = 0;
                if (pd_new_section(c, h))
                    return -1;
                continue;
            }
            if (pd_new_section(c, NULL))
                return -1;
            continue;
        }

        while (a < b && *a == '>') {                    /* block quote */
            a++;
            while (a < b && (*a == ' ' || *a == '\t'))
                a++;
        }
        if (a == b) {
            if (pd_flush(c))
                return -1;
            continue;
        }
        {
            size_t m = pd_list_marker(a, b);

            if (m) {                                    /* new list item */
                if (pd_flush(c))
                    return -1;
                a += m;
                while (a < b && (*a == ' ' || *a == '\t'))
                    a++;
                if (c->md && b - a >= 4 && a[0] == '[' &&
                    (a[1] == ' ' || a[1] == 'x' || a[1] == 'X') &&
                    a[2] == ']' && a[3] == ' ')
                    a += 4;
            }
        }
        if (a < b && pd_add_line(c, text, a, b, line_no, c->md))
            return -1;
    }
    return pd_flush(c);
}

static void pd_ctx_free(PdCtx *c)
{
    size_t i;

    for (i = 0; i < c->nb; i++)
        free(c->b[i].text);
    free(c->b);
    for (i = 0; i < c->nh; i++)
        free(c->heads[i]);
    free(c->heads);
    free(c->cur.p);
    free(c->marks);
}

static int pd_looks_markdown(const char *text, size_t len)
{
    const char *p = text, *end = text + len;

    while (p < end) {
        const char *a = p;
        const char *q;

        while (p < end && *p != '\n' && *p != '\r')
            p++;
        while (a < p && (*a == ' ' || *a == '\t'))
            a++;
        if (p - a >= 3 && ((a[0] == '`' && a[1] == '`' && a[2] == '`') ||
                           (a[0] == '~' && a[1] == '~' && a[2] == '~')))
            return 1;
        for (q = a; q < p && *q == '#'; q++)
            ;
        if (q > a && q - a <= 6 && q < p && (*q == ' ' || *q == '\t'))
            return 1;
        if (p - a >= 4 && a[0] == '!' && a[1] == '[')
            return 1;
        while (p < end && (*p == '\n' || *p == '\r'))
            p++;
    }
    return 0;
}

/* ---------- sentences ---------- */

static size_t pd_term_len(const char *s, size_t avail)
{
    unsigned char c;

    if (avail == 0)
        return 0;
    c = (unsigned char)s[0];
    if (c == '.' || c == '!' || c == '?')
        return 1;
    if (c == 0xD8 && avail >= 2 && (unsigned char)s[1] == 0x9F)       /* ؟ */
        return 2;
    if (avail >= 3) {
        unsigned char c1 = (unsigned char)s[1], c2 = (unsigned char)s[2];

        if (c == 0xE2 && c1 == 0x80 && c2 == 0xA6) return 3;          /* … */
        if (c == 0xE3 && c1 == 0x80 && c2 == 0x82) return 3;          /* 。 */
        if (c == 0xEF && c1 == 0xBC && (c2 == 0x81 || c2 == 0x9F)) return 3; /* ！？ */
    }
    return 0;
}

static size_t pd_closer_len(const char *s, size_t avail)
{
    unsigned char c;

    if (avail == 0)
        return 0;
    c = (unsigned char)s[0];
    if (c == '"' || c == '\'' || c == ')' || c == ']' || c == '}')
        return 1;
    if (c == 0xC2 && avail >= 2 && (unsigned char)s[1] == 0xBB)       /* » */
        return 2;
    if (c == 0xE2 && avail >= 3 && (unsigned char)s[1] == 0x80 &&
        ((unsigned char)s[2] == 0x9D || (unsigned char)s[2] == 0x99)) /* ” ’ */
        return 3;
    return 0;
}

/* A '.' at t[i] (the sentence run ends at j) does not end a sentence when it
 * follows an initial or a common abbreviation, or when a lowercase letter
 * follows. */
static int pd_no_split(const char *t, size_t n, size_t st, size_t i, size_t j)
{
    static const char *const ab[] = {
        "dr", "mr", "mrs", "ms", "prof", "sr", "jr", "st", "vs", "nr", "str",
        "dl", "fig", "cca", "pag", "inc", "ltd", "vol", NULL
    };
    size_t ws = i, wl, k;

    while (ws > st && (pd_alpha((unsigned char)t[ws - 1]) ||
                       (unsigned char)t[ws - 1] >= 0x80))
        ws--;
    wl = i - ws;
    if (wl == 1 && t[ws] != 'I')
        return 1;
    if (wl >= 2 && wl <= 4)
        for (k = 0; ab[k]; k++)
            if (strlen(ab[k]) == wl && pd_ieq_n(t + ws, ab[k], wl))
                return 1;
    k = j;
    while (k < n && t[k] == ' ')
        k++;
    if (k < n) {
        int l;
        unsigned cp = utf8_decode(t + k, n - k, &l);

        if (cp < 0x250 && is_letter_cp(cp) && lower_cp(cp) == cp)
            return 1;
    }
    return 0;
}

static int pd_sent_push(PdSent **v, size_t *k, size_t *cap, const char *t,
                        size_t s, size_t e)
{
    while (e > s && t[e - 1] == ' ')
        e--;
    if (e == s)
        return 0;
    if (*k == *cap) {
        size_t nc = *cap ? *cap * 2 : 16;
        PdSent *nv = (PdSent *)realloc(*v, nc * sizeof **v);

        if (!nv)
            return -1;
        *v = nv;
        *cap = nc;
    }
    (*v)[*k].s = s;
    (*v)[*k].e = e;
    (*v)[*k].w = pd_count_words(t + s, e - s);
    (*k)++;
    return 0;
}

/* Splits t[0..n) (single-spaced) into sentences. */
static int pd_sentences(const char *t, size_t n, PdSent **out, size_t *cnt)
{
    PdSent *v = NULL;
    size_t k = 0, cap = 0, i = 0, st = 0;

    while (i < n) {
        size_t tl = pd_term_len(t + i, n - i), j;

        if (!tl) {
            i++;
            continue;
        }
        j = i + tl;
        for (;;) {
            size_t m = pd_term_len(t + j, n - j);

            if (!m)
                m = pd_closer_len(t + j, n - j);
            if (!m)
                break;
            j += m;
        }
        if (j < n && t[j] != ' ') {                 /* 3.14, e.g.x, a.b */
            i = j;
            continue;
        }
        if (t[i] == '.' && pd_no_split(t, n, st, i, j)) {
            i = j;
            continue;
        }
        if (pd_sent_push(&v, &k, &cap, t, st, j))
            goto fail;
        while (j < n && t[j] == ' ')
            j++;
        st = j;
        i = j;
    }
    if (st < n && pd_sent_push(&v, &k, &cap, t, st, n))
        goto fail;
    *out = v;
    *cnt = k;
    return 0;
fail:
    free(v);
    return -1;
}

/* ---------- output ---------- */

/* Adds the passage s[0..n) (blanks at both ends trimmed) with the position
 * and heading of block m. */
static int pd_emit_span(PdOut *o, const PdBlock *m, const char *s, size_t n,
                        int flags)
{
    PhraseChunk *ch;
    size_t hl = 0;

    while (n && *s == ' ') {
        s++;
        n--;
    }
    while (n && s[n - 1] == ' ')
        n--;
    if (n == 0)
        return 0;
    if (o->n + 2 > o->cap) {
        size_t nc = o->cap ? o->cap * 2 : 32;
        PhraseChunk *nv = (PhraseChunk *)realloc(o->v, nc * sizeof *nv);

        if (!nv)
            return -1;
        o->v = nv;
        o->cap = nc;
    }
    ch = &o->v[o->n];
    memset(ch, 0, sizeof *ch);
    if ((flags & PHRASE_DOC_HEADING_IN_TEXT) && m->head && *m->head) {
        const char *sep;
        size_t sl;

        hl = strlen(m->head);
        sep = strchr(".!?:", m->head[hl - 1]) ? " " : ". ";
        sl = strlen(sep);
        ch->text = (char *)malloc(hl + sl + n + 1);
        if (!ch->text)
            return -1;
        memcpy(ch->text, m->head, hl);
        memcpy(ch->text + hl, sep, sl);
        memcpy(ch->text + hl + sl, s, n);
        ch->text[hl + sl + n] = 0;
    } else {
        ch->text = pd_dup(s, n);
        if (!ch->text)
            return -1;
    }
    if (m->head) {
        ch->heading = pd_dup(m->head, strlen(m->head));
        if (!ch->heading) {
            free(ch->text);
            ch->text = NULL;
            return -1;
        }
    }
    ch->offset = m->off;
    ch->length = m->end - m->off;
    ch->line = m->line;
    ch->page = m->page;
    ch->n_words = pd_count_words(ch->text, strlen(ch->text));
    o->n++;
    return 0;
}

/* A sentence longer than maxw words: cut every maxw words. */
static int pd_hard_split(PdOut *o, const PdBlock *m, const char *s, size_t n,
                         size_t maxw, int flags)
{
    const char *p = s, *end = s + n, *tok, *ps = s;
    size_t tl, cnt = 0;

    while (next_token(&p, end, 3, &tok, &tl)) {
        if (cnt == maxw) {
            if (pd_emit_span(o, m, ps, (size_t)(tok - ps), flags))
                return -1;
            ps = tok;
            cnt = 0;
        }
        cnt++;
    }
    if (cnt)
        return pd_emit_span(o, m, ps, (size_t)(end - ps), flags);
    return 0;
}

/* A block longer than maxw words: groups of whole sentences of at most maxw
 * words (with PHRASE_DOC_OVERLAP the last sentence of a group opens the
 * next one). */
static int pd_split_block(PdOut *o, const PdBlock *b, size_t maxw, int flags)
{
    PdSent *S = NULL;
    size_t ns = 0, gs = 0, acc = 0, k;
    const char *t = b->text;
    int rc = -1;

    if (pd_sentences(t, strlen(t), &S, &ns))
        return -1;
    for (k = 0; k < ns; k++) {
        if (S[k].w > maxw) {
            if (acc && pd_emit_span(o, b, t + S[gs].s, S[k - 1].e - S[gs].s, flags))
                goto done;
            acc = 0;
            if (pd_hard_split(o, b, t + S[k].s, S[k].e - S[k].s, maxw, flags))
                goto done;
            gs = k + 1;
            continue;
        }
        if (acc && acc + S[k].w > maxw) {
            size_t ng = k;

            if (pd_emit_span(o, b, t + S[gs].s, S[k - 1].e - S[gs].s, flags))
                goto done;
            acc = 0;
            if ((flags & PHRASE_DOC_OVERLAP) && k - 1 > gs &&
                S[k - 1].w <= maxw / 3 && S[k - 1].w + S[k].w <= maxw) {
                ng = k - 1;
                acc = S[k - 1].w;
            }
            gs = ng;
        }
        acc += S[k].w;
    }
    if (acc && pd_emit_span(o, b, t + S[gs].s, S[ns - 1].e - S[gs].s, flags))
        goto done;
    rc = 0;
done:
    free(S);
    return rc;
}

static int pd_emit_block(PdOut *o, const PdBlock *b, int flags)
{
    return pd_emit_span(o, b, b->text, strlen(b->text), flags);
}

static int pd_pack(PdCtx *c, PdOut *o, size_t maxw, size_t minw, int flags)
{
    PdBlock acc;
    int have = 0;
    size_t i;

    memset(&acc, 0, sizeof acc);
    for (i = 0; i < c->nb; i++) {
        PdBlock *b = &c->b[i];

        if (b->words > maxw) {
            if (have) {
                int rc = pd_emit_block(o, &acc, flags);

                free(acc.text);
                have = 0;
                if (rc)
                    return -1;
            }
            if (pd_split_block(o, b, maxw, flags))
                return -1;
            continue;
        }
        if (have && acc.words < minw && acc.words + b->words <= maxw &&
            acc.sec == b->sec) {
            size_t la = strlen(acc.text), lb = strlen(b->text);
            char *t = (char *)malloc(la + 1 + lb + 1);

            if (!t) {
                free(acc.text);
                return -1;
            }
            memcpy(t, acc.text, la);
            t[la] = ' ';
            memcpy(t + la + 1, b->text, lb + 1);
            free(acc.text);
            acc.text = t;
            acc.words += b->words;
            acc.end = b->end;
            continue;
        }
        if (have) {
            int rc = pd_emit_block(o, &acc, flags);

            free(acc.text);
            have = 0;
            if (rc)
                return -1;
        }
        acc = *b;
        b->text = NULL;                         /* moved */
        have = 1;
    }
    if (have) {
        int rc = pd_emit_block(o, &acc, flags);

        free(acc.text);
        if (rc)
            return -1;
    }
    return 0;
}

#ifndef PHRASE_NO_RICH_TEXT   /* ---- rich text: PDF, DOCX, ODT (ZIP + XML) ---- */
/* ====================================================================== */
/*  PDF text extraction                                                   */
/* ====================================================================== */
/*
 * pd_pdf_to_text() reads the text of a PDF without any library:
 *   - the objects are found by scanning the file ("N G obj"), so a damaged
 *     or missing cross-reference table does not matter; objects packed in
 *     object streams (PDF 1.5) are unpacked;
 *   - streams: FlateDecode, ASCIIHexDecode and ASCII85Decode (own inflate);
 *   - the page tree gives the page order; every page's content stream(s) and
 *     the form XObjects they draw are interpreted for the text operators
 *     (Tj TJ ' " Td TD Tm T* Tf TL Tc Tw Tz BT ET q Q Do);
 *   - characters are decoded with the font's /ToUnicode CMap, else with its
 *     /Encoding (WinAnsi, MacRoman, Standard, /Differences with glyph names);
 *   - lines, paragraphs and word gaps are rebuilt from the text positions
 *     and the font widths.
 * Not handled: encrypted files, LZW and other exotic filters, predictors,
 * fonts that map neither through ToUnicode nor through an encoding (many
 * subset TrueType/CID fonts without ToUnicode), scanned pages without a
 * text layer (those need OCR).
 */

static int pdf_isws(int c)
{
    return c == 0 || c == 9 || c == 10 || c == 12 || c == 13 || c == 32;
}

static int pdf_isdelim(int c)
{
    return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' ||
           c == '{' || c == '}' || c == '/' || c == '%';
}

/* ---------- inflate (RFC 1951; after Mark Adler's puff) ---------- */

typedef struct {
    const unsigned char *in;
    size_t inlen, incnt;
    unsigned long bitbuf;
    int bitcnt;
    PdBuf *out;
    size_t limit;
} PdInf;

typedef struct { short count[16]; short symbol[288]; } PdHuff;

static int pdi_bits(PdInf *s, int need)
{
    unsigned long val = s->bitbuf;

    while (s->bitcnt < need) {
        if (s->incnt >= s->inlen)
            return -1;
        val |= (unsigned long)s->in[s->incnt++] << s->bitcnt;
        s->bitcnt += 8;
    }
    s->bitbuf = val >> need;
    s->bitcnt -= need;
    return (int)(val & ((1UL << need) - 1));
}

static int pdi_putc(PdInf *s, int c)
{
    if (s->out->n >= s->limit)
        return -1;
    return pd_putc(s->out, (char)c);
}

static int pdi_decode(PdInf *s, const PdHuff *h)
{
    int len, code = 0, first = 0, index = 0;

    for (len = 1; len <= 15; len++) {
        int b = pdi_bits(s, 1), count;

        if (b < 0)
            return -1;
        code |= b;
        count = h->count[len];
        if (code - count < first)
            return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -2;
}

static int pdi_construct(PdHuff *h, const short *length, int n)
{
    int symbol, len, left;
    short offs[16];

    for (len = 0; len <= 15; len++)
        h->count[len] = 0;
    for (symbol = 0; symbol < n; symbol++)
        h->count[length[symbol]]++;
    if (h->count[0] == n)
        return 0;
    left = 1;
    for (len = 1; len <= 15; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0)
            return left;
    }
    offs[1] = 0;
    for (len = 1; len < 15; len++)
        offs[len + 1] = (short)(offs[len] + h->count[len]);
    for (symbol = 0; symbol < n; symbol++)
        if (length[symbol] != 0)
            h->symbol[offs[length[symbol]]++] = (short)symbol;
    return left;
}

static int pdi_codes(PdInf *s, const PdHuff *lc, const PdHuff *dc)
{
    static const short lens[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19,
        23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
    static const short lext[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
        2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
    static const short dists[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65,
        97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
        8193, 12289, 16385, 24577 };
    static const short dext[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6,
        6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
    int symbol;

    do {
        symbol = pdi_decode(s, lc);
        if (symbol < 0)
            return symbol;
        if (symbol < 256) {
            if (pdi_putc(s, symbol))
                return -3;
        } else if (symbol > 256) {
            int len, e;
            size_t dist;

            symbol -= 257;
            if (symbol >= 29)
                return -4;
            e = pdi_bits(s, lext[symbol]);
            if (e < 0)
                return -1;
            len = lens[symbol] + e;
            symbol = pdi_decode(s, dc);
            if (symbol < 0)
                return symbol;
            if (symbol >= 30)
                return -4;
            e = pdi_bits(s, dext[symbol]);
            if (e < 0)
                return -1;
            dist = (size_t)dists[symbol] + (size_t)e;
            if (dist > s->out->n)
                return -5;
            while (len--)
                if (pdi_putc(s, (unsigned char)s->out->p[s->out->n - dist]))
                    return -3;
        }
    } while (symbol != 256);
    return 0;
}

static int pdi_fixed(PdInf *s)
{
    short lengths[288];
    PdHuff lc, dc;
    int i;

    for (i = 0; i < 144; i++) lengths[i] = 8;
    for (; i < 256; i++) lengths[i] = 9;
    for (; i < 280; i++) lengths[i] = 7;
    for (; i < 288; i++) lengths[i] = 8;
    pdi_construct(&lc, lengths, 288);
    for (i = 0; i < 30; i++) lengths[i] = 5;
    pdi_construct(&dc, lengths, 30);
    return pdi_codes(s, &lc, &dc);
}

static int pdi_dynamic(PdInf *s)
{
    static const short order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12,
                                     3, 13, 2, 14, 1, 15 };
    short lengths[320];
    PdHuff lc, dc;
    int nlen, ndist, ncode, i, index, err;

    nlen = pdi_bits(s, 5);
    ndist = pdi_bits(s, 5);
    ncode = pdi_bits(s, 4);
    if (nlen < 0 || ndist < 0 || ncode < 0)
        return -1;
    nlen += 257;
    ndist += 1;
    ncode += 4;
    if (nlen > 286 || ndist > 30)
        return -2;
    for (i = 0; i < ncode; i++) {
        int b = pdi_bits(s, 3);

        if (b < 0)
            return -1;
        lengths[order[i]] = (short)b;
    }
    for (; i < 19; i++)
        lengths[order[i]] = 0;
    if (pdi_construct(&lc, lengths, 19) != 0)
        return -3;
    index = 0;
    while (index < nlen + ndist) {
        int symbol = pdi_decode(s, &lc);

        if (symbol < 0)
            return symbol;
        if (symbol < 16) {
            lengths[index++] = (short)symbol;
        } else {
            int len = 0, rep;

            if (symbol == 16) {
                int b;

                if (index == 0)
                    return -4;
                len = lengths[index - 1];
                b = pdi_bits(s, 2);
                if (b < 0)
                    return -1;
                rep = 3 + b;
            } else if (symbol == 17) {
                int b = pdi_bits(s, 3);

                if (b < 0)
                    return -1;
                rep = 3 + b;
            } else {
                int b = pdi_bits(s, 7);

                if (b < 0)
                    return -1;
                rep = 11 + b;
            }
            if (index + rep > nlen + ndist)
                return -5;
            while (rep--)
                lengths[index++] = (short)len;
        }
    }
    if (lengths[256] == 0)
        return -6;
    err = pdi_construct(&lc, lengths, nlen);
    if (err < 0)
        return -7;
    err = pdi_construct(&dc, lengths + nlen, ndist);
    if (err < 0)
        return -7;
    return pdi_codes(s, &lc, &dc);
}

/* Raw deflate data in[0..n) appended to out; returns 0 or an error (out
 * keeps what was decoded before it, damaged streams still give text). */
static int pd_inflate(const unsigned char *in, size_t n, PdBuf *out, size_t limit)
{
    PdInf s;
    int last, type, err = 0;

    memset(&s, 0, sizeof s);
    s.in = in;
    s.inlen = n;
    s.out = out;
    s.limit = limit;
    do {
        last = pdi_bits(&s, 1);
        type = pdi_bits(&s, 2);
        if (last < 0 || type < 0) {
            err = -1;
            break;
        }
        if (type == 0) {
            unsigned len;

            s.bitbuf = 0;
            s.bitcnt = 0;
            if (s.incnt + 4 > s.inlen) {
                err = -1;
                break;
            }
            len = (unsigned)s.in[s.incnt] | ((unsigned)s.in[s.incnt + 1] << 8);
            s.incnt += 4;
            if (s.incnt + len > s.inlen) {
                len = (unsigned)(s.inlen - s.incnt);
                err = -1;
            }
            if (out->n + len > limit || pd_put(out, (const char *)s.in + s.incnt, len)) {
                err = -3;
                break;
            }
            s.incnt += len;
            if (err)
                break;
        } else if (type == 1) {
            err = pdi_fixed(&s);
        } else if (type == 2) {
            err = pdi_dynamic(&s);
        } else {
            err = -1;
        }
        if (err)
            break;
    } while (!last);
    return err;
}

/* zlib stream (2-byte header ... adler) or, failing that, raw deflate. */
static int pd_zlib(const unsigned char *in, size_t n, PdBuf *out)
{
    size_t skip = 0;
    int err;

    if (n >= 2 && (in[0] & 0x0F) == 8 && (((unsigned)in[0] << 8) | in[1]) % 31 == 0) {
        skip = 2;
        if (in[1] & 0x20)
            skip += 4;
    }
    err = pd_inflate(in + skip, n > skip ? n - skip : 0, out, (size_t)256 << 20);
    return (err && out->n == 0) ? -1 : 0;
}

static int pd_hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int pd_asciihex(const unsigned char *in, size_t n, PdBuf *out)
{
    int hi = -1;
    size_t i;

    for (i = 0; i < n && in[i] != '>'; i++) {
        int v = pd_hexval(in[i]);

        if (v < 0)
            continue;
        if (hi < 0) {
            hi = v;
        } else {
            if (pd_putc(out, (char)(hi * 16 + v)))
                return -1;
            hi = -1;
        }
    }
    if (hi >= 0 && pd_putc(out, (char)(hi * 16)))
        return -1;
    return 0;
}

static int pd_ascii85(const unsigned char *in, size_t n, PdBuf *out)
{
    unsigned long acc = 0;
    int cnt = 0;
    size_t i;

    for (i = 0; i < n; i++) {
        int c = in[i];

        if (pdf_isws(c))
            continue;
        if (c == '~')
            break;
        if (c == 'z' && cnt == 0) {
            if (pd_put(out, "\0\0\0\0", 4))
                return -1;
            continue;
        }
        if (c < '!' || c > 'u')
            continue;
        acc = acc * 85 + (unsigned long)(c - '!');
        if (++cnt == 5) {
            char b[4];

            b[0] = (char)(acc >> 24);
            b[1] = (char)(acc >> 16);
            b[2] = (char)(acc >> 8);
            b[3] = (char)acc;
            if (pd_put(out, b, 4))
                return -1;
            acc = 0;
            cnt = 0;
        }
    }
    if (cnt > 1) {
        char b[4];
        int k;

        for (k = cnt; k < 5; k++)
            acc = acc * 85 + 84;
        b[0] = (char)(acc >> 24);
        b[1] = (char)(acc >> 16);
        b[2] = (char)(acc >> 8);
        b[3] = (char)acc;
        if (pd_put(out, b, (size_t)cnt - 1))
            return -1;
    }
    return 0;
}

/* ---------- PDF syntax (lazy: values are read in place) ---------- */

typedef struct { const char *p, *e; } PV;       /* a value: start, bound */

static PV pv_null(void)
{
    PV v;

    v.p = v.e = NULL;
    return v;
}

static int pv_ok(PV v)
{
    return v.p != NULL && v.p < v.e;
}

static PV pv_ws(PV v)
{
    while (v.p < v.e) {
        if (pdf_isws((unsigned char)*v.p)) {
            v.p++;
        } else if (*v.p == '%') {
            while (v.p < v.e && *v.p != '\n' && *v.p != '\r')
                v.p++;
        } else {
            break;
        }
    }
    return v;
}

/* "N G R" at v: 1, the object number and the position after it. */
static int pv_ref(PV v, long *num, PV *after)
{
    const char *p;
    long a = 0;
    int nd = 0;

    v = pv_ws(v);
    p = v.p;
    while (p < v.e && *p >= '0' && *p <= '9' && nd < 10) {
        a = a * 10 + (*p - '0');
        p++;
        nd++;
    }
    if (!nd || p >= v.e || !pdf_isws((unsigned char)*p))
        return 0;
    v.p = p;
    v = pv_ws(v);
    p = v.p;
    nd = 0;
    while (p < v.e && *p >= '0' && *p <= '9' && nd < 6) {
        p++;
        nd++;
    }
    if (!nd || p >= v.e || !pdf_isws((unsigned char)*p))
        return 0;
    v.p = p;
    v = pv_ws(v);
    if (v.p < v.e && *v.p == 'R' &&
        (v.p + 1 >= v.e || pdf_isws((unsigned char)v.p[1]) ||
         pdf_isdelim((unsigned char)v.p[1]))) {
        *num = a;
        if (after) {
            after->p = v.p + 1;
            after->e = v.e;
        }
        return 1;
    }
    return 0;
}

static PV pv_skip_d(PV v, int depth)
{
    v = pv_ws(v);
    if (v.p >= v.e || depth > 30) {
        v.p = v.e;
        return v;
    }
    switch (*v.p) {
    case '/':
        v.p++;
        while (v.p < v.e && !pdf_isws((unsigned char)*v.p) &&
               !pdf_isdelim((unsigned char)*v.p))
            v.p++;
        return v;
    case '(': {
        int d = 0;

        while (v.p < v.e) {
            char c = *v.p++;

            if (c == '\\') {
                if (v.p < v.e)
                    v.p++;
            } else if (c == '(') {
                d++;
            } else if (c == ')' && --d == 0) {
                break;
            }
        }
        return v;
    }
    case '<':
        if (v.p + 1 < v.e && v.p[1] == '<') {
            v.p += 2;
            for (;;) {
                v = pv_ws(v);
                if (v.p + 1 >= v.e) {
                    v.p = v.e;
                    return v;
                }
                if (v.p[0] == '>' && v.p[1] == '>') {
                    v.p += 2;
                    return v;
                }
                v = pv_skip_d(v, depth + 1);            /* key   */
                v = pv_skip_d(v, depth + 1);            /* value */
            }
        }
        while (v.p < v.e && *v.p != '>')
            v.p++;
        if (v.p < v.e)
            v.p++;
        return v;
    case '[':
        v.p++;
        for (;;) {
            v = pv_ws(v);
            if (v.p >= v.e)
                return v;
            if (*v.p == ']') {
                v.p++;
                return v;
            }
            v = pv_skip_d(v, depth + 1);
        }
    default: {
        const char *st = v.p;
        long n;
        PV af;

        if (*v.p >= '0' && *v.p <= '9' && pv_ref(v, &n, &af))
            return af;
        while (v.p < v.e && !pdf_isws((unsigned char)*v.p) &&
               !pdf_isdelim((unsigned char)*v.p))
            v.p++;
        if (v.p == st)
            v.p++;                                      /* stray ) > ] } */
        return v;
    }
    }
}

static PV pv_skip(PV v)
{
    return pv_skip_d(v, 0);
}

static int pv_is_name(PV v, const char *n)
{
    size_t l = strlen(n);

    v = pv_ws(v);
    if (v.p >= v.e || *v.p != '/')
        return 0;
    v.p++;
    return (size_t)(v.e - v.p) >= l && memcmp(v.p, n, l) == 0 &&
           (v.p + l >= v.e || pdf_isws((unsigned char)v.p[l]) ||
            pdf_isdelim((unsigned char)v.p[l]));
}

/* Value of /key in the dictionary at d (not dereferenced), or a null PV. */
static PV pv_dict_get(PV d, const char *key)
{
    size_t kl = strlen(key);

    d = pv_ws(d);
    if (d.p == NULL || d.p + 1 >= d.e || d.p[0] != '<' || d.p[1] != '<')
        return pv_null();
    d.p += 2;
    for (;;) {
        PV val;
        const char *q;

        d = pv_ws(d);
        if (d.p + 1 >= d.e || *d.p != '/')
            return pv_null();
        q = d.p + 1;
        while (q < d.e && !pdf_isws((unsigned char)*q) && !pdf_isdelim((unsigned char)*q))
            q++;
        val.p = q;
        val.e = d.e;
        val = pv_ws(val);
        if (val.p >= val.e)
            return pv_null();
        if ((size_t)(q - (d.p + 1)) == kl && memcmp(d.p + 1, key, kl) == 0)
            return val;
        d = pv_skip(val);
    }
}

static int pv_name(PV v, char *buf, size_t cap)
{
    size_t n = 0;

    v = pv_ws(v);
    if (v.p >= v.e || *v.p != '/' || cap == 0)
        return 0;
    v.p++;
    while (v.p < v.e && !pdf_isws((unsigned char)*v.p) &&
           !pdf_isdelim((unsigned char)*v.p)) {
        char c = *v.p++;

        if (c == '#' && v.p + 1 < v.e && pd_hexval(v.p[0]) >= 0 && pd_hexval(v.p[1]) >= 0) {
            c = (char)(pd_hexval(v.p[0]) * 16 + pd_hexval(v.p[1]));
            v.p += 2;
        }
        if (n + 1 < cap)
            buf[n++] = c;
    }
    buf[n] = 0;
    return 1;
}

static int pv_num(PV v, double *out)
{
    char buf[48];
    size_t n = 0;
    int digits = 0;

    v = pv_ws(v);
    while (v.p < v.e && n < sizeof buf - 1 &&
           ((*v.p >= '0' && *v.p <= '9') || *v.p == '-' || *v.p == '+' || *v.p == '.')) {
        if (*v.p >= '0' && *v.p <= '9')
            digits = 1;
        buf[n++] = *v.p++;
    }
    if (!digits)
        return 0;
    buf[n] = 0;
    *out = strtod(buf, NULL);
    return 1;
}

static int pv_int(PV v, long *out)
{
    double d;

    if (!pv_num(v, &d))
        return 0;
    *out = (long)d;
    return 1;
}

/* Decodes the literal "(...)" or hex "<...>" string at s into out; returns
 * the position after it. */
static const char *pdf_str_decode(const char *s, const char *e, PdBuf *out)
{
    if (s >= e)
        return e;
    if (*s == '<') {
        int hi = -1;

        s++;
        while (s < e && *s != '>') {
            int v = pd_hexval((unsigned char)*s++);

            if (v < 0)
                continue;
            if (hi < 0) {
                hi = v;
            } else {
                pd_putc(out, (char)(hi * 16 + v));
                hi = -1;
            }
        }
        if (hi >= 0)
            pd_putc(out, (char)(hi * 16));
        return s < e ? s + 1 : e;
    } else {
        int depth = 0;

        while (s < e) {
            char c = *s++;

            if (c == '(') {
                if (depth++ == 0)
                    continue;
            } else if (c == ')') {
                if (--depth == 0)
                    break;
            } else if (c == '\\' && s < e) {
                char x = *s++;

                switch (x) {
                case 'n': c = '\n'; break;
                case 'r': c = '\r'; break;
                case 't': c = '\t'; break;
                case 'b': c = '\b'; break;
                case 'f': c = '\f'; break;
                case '\r':
                    if (s < e && *s == '\n')
                        s++;
                    continue;
                case '\n':
                    continue;
                default:
                    if (x >= '0' && x <= '7') {
                        int v = x - '0', k;

                        for (k = 0; k < 2 && s < e && *s >= '0' && *s <= '7'; k++)
                            v = v * 8 + (*s++ - '0');
                        c = (char)v;
                    } else {
                        c = x;
                    }
                }
            }
            pd_putc(out, c);
        }
        return s;
    }
}

/* ---------- the document: object table ---------- */

typedef struct { long num; size_t order; int buf; size_t off; } PdfEnt;

typedef struct {
    const char *d;
    size_t n;
    PdfEnt *ent;
    size_t nent, capent, nsorted;
    char **ostm_p;
    size_t *ostm_n;
    size_t nostm;
    size_t order;
    int encrypted;
} PdfDoc;

static const char *pd_find(const char *h, const char *e, const char *lit)
{
    size_t l = strlen(lit);

    while (h < e) {
        const char *q = (const char *)memchr(h, lit[0], (size_t)(e - h));

        if (!q || (size_t)(e - q) < l)
            return NULL;
        if (memcmp(q, lit, l) == 0)
            return q;
        h = q + 1;
    }
    return NULL;
}

static int pdf_add_ent(PdfDoc *D, long num, int buf, size_t off)
{
    if (D->nent == D->capent) {
        size_t nc = D->capent ? D->capent * 2 : 1024;
        PdfEnt *ne = (PdfEnt *)realloc(D->ent, nc * sizeof *ne);

        if (!ne)
            return -1;
        D->ent = ne;
        D->capent = nc;
    }
    D->ent[D->nent].num = num;
    D->ent[D->nent].order = D->order++;
    D->ent[D->nent].buf = buf;
    D->ent[D->nent].off = off;
    D->nent++;
    return 0;
}

static int pdf_ent_cmp(const void *a, const void *b)
{
    const PdfEnt *x = (const PdfEnt *)a, *y = (const PdfEnt *)b;

    if (x->num != y->num)
        return x->num < y->num ? -1 : 1;
    if (x->order != y->order)
        return x->order < y->order ? -1 : 1;
    return 0;
}

static PV pdf_obj(PdfDoc *D, long num)
{
    size_t lo = 0, hi = D->nsorted;
    const PdfEnt *en;
    PV v;

    while (lo < hi) {
        size_t mid = (lo + hi) / 2;

        if (D->ent[mid].num <= num)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo == 0 || D->ent[lo - 1].num != num)
        return pv_null();
    en = &D->ent[lo - 1];
    if (en->buf < 0) {
        v.p = D->d + en->off;
        v.e = D->d + D->n;
    } else {
        v.p = D->ostm_p[en->buf] + en->off;
        v.e = D->ostm_p[en->buf] + D->ostm_n[en->buf];
    }
    return v;
}

static PV pdf_deref(PdfDoc *D, PV v)
{
    int i;
    long num;

    for (i = 0; i < 10 && pv_ok(v); i++) {
        if (!pv_ref(v, &num, NULL))
            break;
        v = pdf_obj(D, num);
    }
    return pv_ok(v) ? pv_ws(v) : pv_null();
}

static int pdf_scan(PdfDoc *D)
{
    const char *base = D->d, *e = base + D->n, *p = base;

    while (p < e) {
        const char *q = pd_find(p, e, "obj"), *a, *ne, *eo, *st;
        long num = 0;
        int nd = 0;

        if (!q)
            break;
        p = q + 3;
        if (q == base || !pdf_isws((unsigned char)q[-1]))
            continue;                                   /* "endobj" etc. */
        if (q + 3 < e && !(pdf_isws((unsigned char)q[3]) || pdf_isdelim((unsigned char)q[3])))
            continue;
        a = q - 1;
        while (a > base && pdf_isws((unsigned char)*a))
            a--;
        if (!(*a >= '0' && *a <= '9'))
            continue;
        while (a > base && a[-1] >= '0' && a[-1] <= '9')
            a--;                                        /* generation */
        if (a == base || !pdf_isws((unsigned char)a[-1]))
            continue;
        a--;
        while (a > base && pdf_isws((unsigned char)*a))
            a--;
        if (!(*a >= '0' && *a <= '9'))
            continue;
        ne = a + 1;
        while (a > base && a[-1] >= '0' && a[-1] <= '9')
            a--;
        for (; a < ne && nd < 10; a++, nd++)
            num = num * 10 + (*a - '0');
        if (a < ne)
            continue;
        if (pdf_add_ent(D, num, -1, (size_t)(q + 3 - base)))
            return -1;

        eo = pd_find(p, e, "endobj");
        if (!eo)
            eo = e;
        st = pd_find(p, eo, "stream");
        while (st && st > p && st[-1] == 'd')
            st = pd_find(st + 6, eo, "stream");
        if (st) {
            const char *es = pd_find(st + 6, e, "endstream");

            p = es ? es + 9 : e;
        } else {
            p = eo < e ? eo + 6 : e;
        }
    }
    return 0;
}

/* Decoded data of the stream object `obj` appended to out. */
static int pdf_filters(PdfDoc *D, PV dict, const unsigned char *raw, size_t n, PdBuf *out);

static int pdf_stream(PdfDoc *D, PV obj, PdBuf *out)
{
    PV dict = pv_ws(obj), after, len;
    const char *s, *dstart, *dend = NULL;
    long L;

    if (!pv_ok(dict))
        return -1;
    after = pv_ws(pv_skip(dict));
    if (after.e - after.p < 6 || memcmp(after.p, "stream", 6) != 0)
        return -1;
    s = after.p + 6;
    if (s < after.e && *s == '\r')
        s++;
    if (s < after.e && *s == '\n')
        s++;
    dstart = s;
    len = pdf_deref(D, pv_dict_get(dict, "Length"));
    if (pv_ok(len) && pv_int(len, &L) && L >= 0 && (size_t)L <= (size_t)(after.e - dstart)) {
        const char *t = dstart + L;

        while (t < after.e && pdf_isws((unsigned char)*t))
            t++;
        if (after.e - t >= 9 && memcmp(t, "endstream", 9) == 0)
            dend = dstart + L;
    }
    if (!dend) {
        const char *es = pd_find(dstart, after.e, "endstream");

        if (!es)
            return -1;
        dend = es;
        if (dend > dstart && dend[-1] == '\n')
            dend--;
        if (dend > dstart && dend[-1] == '\r')
            dend--;
    }
    return pdf_filters(D, dict, (const unsigned char *)dstart, (size_t)(dend - dstart), out);
}

static int pdf_filters(PdfDoc *D, PV dict, const unsigned char *raw, size_t n, PdBuf *out)
{
    PV f = pdf_deref(D, pv_dict_get(dict, "Filter"));
    char names[8][24];
    int nf = 0, i, rc = 0;
    PdBuf a = { NULL, 0, 0 }, b = { NULL, 0, 0 };
    const unsigned char *cur = raw;
    size_t curn = n;

    if (pv_ok(f)) {
        if (*f.p == '/') {
            pv_name(f, names[nf++], 24);
        } else if (*f.p == '[') {
            PV it = f;

            it.p++;
            while (nf < 8) {
                PV el;

                it = pv_ws(it);
                if (it.p >= it.e || *it.p == ']')
                    break;
                el = pdf_deref(D, it);
                if (pv_ok(el) && *el.p == '/')
                    pv_name(el, names[nf++], 24);
                it = pv_skip(it);
            }
        }
    }
    for (i = 0; i < nf; i++) {
        PdBuf *dst = (i & 1) ? &b : &a;

        dst->n = 0;
        if (dst->p)
            dst->p[0] = 0;
        if (!strcmp(names[i], "FlateDecode") || !strcmp(names[i], "Fl"))
            rc = pd_zlib(cur, curn, dst);
        else if (!strcmp(names[i], "ASCIIHexDecode") || !strcmp(names[i], "AHx"))
            rc = pd_asciihex(cur, curn, dst);
        else if (!strcmp(names[i], "ASCII85Decode") || !strcmp(names[i], "A85"))
            rc = pd_ascii85(cur, curn, dst);
        else
            rc = -1;                                    /* LZW, images ... */
        if (rc)
            break;
        cur = (const unsigned char *)dst->p;
        curn = dst->n;
    }
    if (!rc && curn && pd_put(out, (const char *)cur, curn))
        rc = -1;
    free(a.p);
    free(b.p);
    return rc;
}

/* Unpacks the object streams (/Type /ObjStm) into the object table. */
static int pdf_unpack_objstm(PdfDoc *D)
{
    size_t i, n0 = D->nent;

    for (i = 0; i < n0; i++) {
        PV o, d, v;
        PdBuf st = { NULL, 0, 0 };
        long cnt = 0, first = 0, k;
        const char *hp;
        PV t;

        if (D->ent[i].buf >= 0)
            continue;
        o.p = D->d + D->ent[i].off;
        o.e = D->d + D->n;
        o = pv_ws(o);
        if (!pv_ok(o))
            continue;
        d = o;
        t = pv_dict_get(d, "Type");
        if (!pv_ok(t) || !pv_is_name(t, "ObjStm"))
            continue;
        v = pdf_deref(D, pv_dict_get(d, "N"));
        if (!pv_ok(v) || !pv_int(v, &cnt))
            continue;
        v = pdf_deref(D, pv_dict_get(d, "First"));
        if (!pv_ok(v) || !pv_int(v, &first))
            continue;
        if (pdf_stream(D, o, &st) || cnt <= 0 || first <= 0 || (size_t)first > st.n) {
            free(st.p);
            continue;
        }
        {
            char **np = (char **)realloc(D->ostm_p, (D->nostm + 1) * sizeof *np);
            size_t *nn;

            if (!np) {
                free(st.p);
                return -1;
            }
            D->ostm_p = np;
            nn = (size_t *)realloc(D->ostm_n, (D->nostm + 1) * sizeof *nn);
            if (!nn) {
                free(st.p);
                return -1;
            }
            D->ostm_n = nn;
            D->ostm_p[D->nostm] = st.p;
            D->ostm_n[D->nostm] = st.n;
            D->nostm++;
        }
        hp = st.p;
        {
            PV h;

            h.p = hp;
            h.e = st.p + first;
            for (k = 0; k < cnt; k++) {
                long onum, ooff;

                h = pv_ws(h);
                if (h.p >= h.e || !pv_int(h, &onum))
                    break;
                h = pv_skip(h);
                h = pv_ws(h);
                if (h.p >= h.e || !pv_int(h, &ooff))
                    break;
                h = pv_skip(h);
                if (ooff >= 0 && (size_t)(first + ooff) < st.n)
                    if (pdf_add_ent(D, onum, (int)D->nostm - 1, (size_t)(first + ooff)))
                        return -1;
            }
        }
    }
    if (D->nent)
        qsort(D->ent, D->nent, sizeof *D->ent, pdf_ent_cmp);
    D->nsorted = D->nent;
    return 0;
}

typedef struct { PV page, res; } PdfPage;
typedef struct { PdfPage *v; size_t n, cap; } PdfPages;

static int pdf_walk(PdfDoc *D, PV node, PV inh, int depth, PdfPages *P)
{
    PV nd = pdf_deref(D, node), kids, res;

    if (!pv_ok(nd) || depth > 40 || P->n > 200000)
        return 0;
    if (nd.p + 1 >= nd.e || nd.p[0] != '<')
        return 0;
    res = pv_dict_get(nd, "Resources");
    if (pv_ok(res))
        inh = res;
    kids = pdf_deref(D, pv_dict_get(nd, "Kids"));
    if (pv_ok(kids) && *kids.p == '[') {
        PV it = kids;

        it.p++;
        for (;;) {
            it = pv_ws(it);
            if (it.p >= it.e || *it.p == ']')
                break;
            if (pdf_walk(D, it, inh, depth + 1, P))
                return -1;
            it = pv_skip(it);
        }
        return 0;
    }
    if (P->n == P->cap) {
        size_t nc = P->cap ? P->cap * 2 : 64;
        PdfPage *np = (PdfPage *)realloc(P->v, nc * sizeof *np);

        if (!np)
            return -1;
        P->v = np;
        P->cap = nc;
    }
    P->v[P->n].page = nd;
    P->v[P->n].res = inh;
    P->n++;
    return 0;
}

/* The pages in order: through the /Root /Pages tree, else every /Type /Page
 * object in object-number order. */
static int pdf_pages(PdfDoc *D, PdfPages *P)
{
    const char *p = D->d, *e = p + D->n, *q = p;
    PV best = pv_null(), none = pv_null();

    while ((q = pd_find(q, e, "/Root")) != NULL) {
        PV v;
        long num;

        v.p = q + 5;
        v.e = e;
        if (pv_ref(v, &num, NULL)) {
            PV cat = pdf_obj(D, num);

            if (pv_ok(cat)) {
                PV pg = pv_dict_get(cat, "Pages");

                if (pv_ok(pg))
                    best = pg;
            }
        }
        q += 5;
    }
    if (pv_ok(best) && pdf_walk(D, best, none, 0, P))
        return -1;
    if (P->n == 0) {
        size_t i;

        for (i = 0; i < D->nent; i++) {
            PV o = pdf_obj(D, D->ent[i].num), t;

            if (i + 1 < D->nent && D->ent[i + 1].num == D->ent[i].num)
                continue;                               /* superseded */
            if (!pv_ok(o))
                continue;
            t = pv_dict_get(o, "Type");
            if (pv_ok(t) && pv_is_name(t, "Page")) {
                if (P->n == P->cap) {
                    size_t nc = P->cap ? P->cap * 2 : 64;
                    PdfPage *np = (PdfPage *)realloc(P->v, nc * sizeof *np);

                    if (!np)
                        return -1;
                    P->v = np;
                    P->cap = nc;
                }
                P->v[P->n].page = pv_ws(o);
                P->v[P->n].res = pv_dict_get(o, "Resources");
                P->n++;
            }
        }
    }
    return 0;
}

/* ---------- fonts ---------- */

typedef struct { unsigned lo, hi, last, pfx_off; unsigned pfx_len; } PdCm;
typedef struct { unsigned lo, hi; double w; } PdCw;

typedef struct {
    const char *key;                    /* the font object (cache key)      */
    int code2;                          /* 2-byte codes (Type0)             */
    int nbytes_cs;                      /* from the ToUnicode codespace     */
    int undecodable;                    /* Type0 without ToUnicode          */
    PdCm *cm;
    size_t ncm, capcm;
    char *pool;
    size_t npool, cappool;
    unsigned enc[256];                  /* simple fonts: code -> code point */
    double w[256];                      /* simple fonts: widths (<0 = none) */
    double dw;
    PdCw *cw;
    size_t ncw, capcw;
} PdFont;

static const unsigned PD_CP1252[32] = {
    0x20AC, 0, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030,
    0x0160, 0x2039, 0x0152, 0, 0x017D, 0, 0, 0x2018, 0x2019, 0x201C, 0x201D,
    0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0, 0x017E, 0x0178
};

static const unsigned PD_MACROMAN[128] = {
    0xC4, 0xC5, 0xC7, 0xC9, 0xD1, 0xD6, 0xDC, 0xE1, 0xE0, 0xE2, 0xE4, 0xE3, 0xE5, 0xE7, 0xE9, 0xE8,
    0xEA, 0xEB, 0xED, 0xEC, 0xEE, 0xEF, 0xF1, 0xF3, 0xF2, 0xF4, 0xF6, 0xF5, 0xFA, 0xF9, 0xFB, 0xFC,
    0x2020, 0xB0, 0xA2, 0xA3, 0xA7, 0x2022, 0xB6, 0xDF, 0xAE, 0xA9, 0x2122, 0xB4, 0xA8, 0x2260, 0xC6, 0xD8,
    0x221E, 0xB1, 0x2264, 0x2265, 0xA5, 0xB5, 0x2202, 0x2211, 0x220F, 0x3C0, 0x222B, 0xAA, 0xBA, 0x3A9, 0xE6, 0xF8,
    0xBF, 0xA1, 0xAC, 0x221A, 0x192, 0x2248, 0x2206, 0xAB, 0xBB, 0x2026, 0x20, 0xC0, 0xC3, 0xD5, 0x152, 0x153,
    0x2013, 0x2014, 0x201C, 0x201D, 0x2018, 0x2019, 0xF7, 0x25CA, 0xFF, 0x178, 0x2044, 0x20AC, 0x2039, 0x203A, 0xFB01, 0xFB02,
    0x2021, 0xB7, 0x201A, 0x201E, 0x2030, 0xC2, 0xCA, 0xC1, 0xCB, 0xC8, 0xCD, 0xCE, 0xCF, 0xCC, 0xD3, 0xD4,
    0, 0xD2, 0xDA, 0xDB, 0xD9, 0x131, 0x2C6, 0x2DC, 0xAF, 0x2D8, 0x2D9, 0x2DA, 0xB8, 0x2DD, 0x2DB, 0x2C7
};

static const struct { const char *n; unsigned cp; } PD_GLYPH[] = {
    {"space", 0x20}, {"exclam", 0x21}, {"quotedbl", 0x22}, {"numbersign", 0x23},
    {"dollar", 0x24}, {"percent", 0x25}, {"ampersand", 0x26}, {"quotesingle", 0x27},
    {"parenleft", 0x28}, {"parenright", 0x29}, {"asterisk", 0x2A}, {"plus", 0x2B},
    {"comma", 0x2C}, {"hyphen", 0x2D}, {"minus", 0x2212}, {"period", 0x2E},
    {"slash", 0x2F}, {"zero", 0x30}, {"one", 0x31}, {"two", 0x32}, {"three", 0x33},
    {"four", 0x34}, {"five", 0x35}, {"six", 0x36}, {"seven", 0x37}, {"eight", 0x38},
    {"nine", 0x39}, {"colon", 0x3A}, {"semicolon", 0x3B}, {"less", 0x3C},
    {"equal", 0x3D}, {"greater", 0x3E}, {"question", 0x3F}, {"at", 0x40},
    {"bracketleft", 0x5B}, {"backslash", 0x5C}, {"bracketright", 0x5D},
    {"asciicircum", 0x5E}, {"underscore", 0x5F}, {"grave", 0x60},
    {"braceleft", 0x7B}, {"bar", 0x7C}, {"braceright", 0x7D}, {"asciitilde", 0x7E},
    {"bullet", 0x2022}, {"endash", 0x2013}, {"emdash", 0x2014}, {"quoteleft", 0x2018},
    {"quoteright", 0x2019}, {"quotesinglbase", 0x201A}, {"quotedblleft", 0x201C},
    {"quotedblright", 0x201D}, {"quotedblbase", 0x201E}, {"guillemotleft", 0xAB},
    {"guillemotright", 0xBB}, {"guilsinglleft", 0x2039}, {"guilsinglright", 0x203A},
    {"ellipsis", 0x2026}, {"dagger", 0x2020}, {"daggerdbl", 0x2021},
    {"perthousand", 0x2030}, {"fi", 0xFB01}, {"fl", 0xFB02}, {"ff", 0xFB00},
    {"ffi", 0xFB03}, {"ffl", 0xFB04}, {"copyright", 0xA9}, {"registered", 0xAE},
    {"trademark", 0x2122}, {"degree", 0xB0}, {"section", 0xA7}, {"paragraph", 0xB6},
    {"Euro", 0x20AC}, {"nbspace", 0xA0}, {"nonbreakingspace", 0xA0},
    {"sfthyphen", 0xAD}, {"periodcentered", 0xB7}, {"plusminus", 0xB1},
    {"multiply", 0xD7}, {"divide", 0xF7}, {"exclamdown", 0xA1},
    {"questiondown", 0xBF}, {"cent", 0xA2}, {"sterling", 0xA3}, {"yen", 0xA5},
    {"currency", 0xA4}, {"brokenbar", 0xA6}, {"dieresis", 0xA8},
    {"ordfeminine", 0xAA}, {"logicalnot", 0xAC}, {"macron", 0xAF}, {"acute", 0xB4},
    {"mu", 0xB5}, {"cedilla", 0xB8}, {"ordmasculine", 0xBA}, {"onequarter", 0xBC},
    {"onehalf", 0xBD}, {"threequarters", 0xBE}, {"onesuperior", 0xB9},
    {"twosuperior", 0xB2}, {"threesuperior", 0xB3},
    {"Abreve", 0x102}, {"abreve", 0x103}, {"Aogonek", 0x104}, {"aogonek", 0x105},
    {"Cacute", 0x106}, {"cacute", 0x107}, {"Ccaron", 0x10C}, {"ccaron", 0x10D},
    {"Dcaron", 0x10E}, {"dcaron", 0x10F}, {"Dcroat", 0x110}, {"dcroat", 0x111},
    {"Eogonek", 0x118}, {"eogonek", 0x119}, {"Ecaron", 0x11A}, {"ecaron", 0x11B},
    {"Gbreve", 0x11E}, {"gbreve", 0x11F}, {"Idotaccent", 0x130}, {"dotlessi", 0x131},
    {"Lslash", 0x141}, {"lslash", 0x142}, {"Nacute", 0x143}, {"nacute", 0x144},
    {"Ncaron", 0x147}, {"ncaron", 0x148}, {"OE", 0x152}, {"oe", 0x153},
    {"Rcaron", 0x158}, {"rcaron", 0x159}, {"Sacute", 0x15A}, {"sacute", 0x15B},
    {"Scedilla", 0x15E}, {"scedilla", 0x15F}, {"Scaron", 0x160}, {"scaron", 0x161},
    {"Tcedilla", 0x162}, {"tcedilla", 0x163}, {"Tcaron", 0x164}, {"tcaron", 0x165},
    {"Uring", 0x16E}, {"uring", 0x16F}, {"Uhungarumlaut", 0x170},
    {"uhungarumlaut", 0x171}, {"Ydieresis", 0x178}, {"Zacute", 0x179},
    {"zacute", 0x17A}, {"Zdotaccent", 0x17B}, {"zdotaccent", 0x17C},
    {"Zcaron", 0x17D}, {"zcaron", 0x17E}, {"Scommaaccent", 0x218},
    {"scommaaccent", 0x219}, {"Tcommaaccent", 0x21A}, {"tcommaaccent", 0x21B},
    {"florin", 0x192}, {"circumflex", 0x2C6}, {"tilde", 0x2DC}, {NULL, 0}
};

static const char *const PD_L1U[32] = {
    "Agrave", "Aacute", "Acircumflex", "Atilde", "Adieresis", "Aring", "AE", "Ccedilla",
    "Egrave", "Eacute", "Ecircumflex", "Edieresis", "Igrave", "Iacute", "Icircumflex",
    "Idieresis", "Eth", "Ntilde", "Ograve", "Oacute", "Ocircumflex", "Otilde",
    "Odieresis", "", "Oslash", "Ugrave", "Uacute", "Ucircumflex", "Udieresis",
    "Yacute", "Thorn", "germandbls"
};
static const char *const PD_L1L[32] = {
    "agrave", "aacute", "acircumflex", "atilde", "adieresis", "aring", "ae", "ccedilla",
    "egrave", "eacute", "ecircumflex", "edieresis", "igrave", "iacute", "icircumflex",
    "idieresis", "eth", "ntilde", "ograve", "oacute", "ocircumflex", "otilde",
    "odieresis", "", "oslash", "ugrave", "uacute", "ucircumflex", "udieresis",
    "yacute", "thorn", "ydieresis"
};

/* Adobe glyph name -> code point (the Latin subset, uniXXXX, uXXXX). */
static unsigned pd_glyph_cp(const char *name)
{
    char nm[64];
    size_t i, l;

    for (l = 0; name[l] && name[l] != '.' && l < sizeof nm - 1; l++)
        nm[l] = name[l];
    nm[l] = 0;
    if (l == 1 && pd_alpha((unsigned char)nm[0]))
        return (unsigned char)nm[0];
    if (l == 7 && memcmp(nm, "uni", 3) == 0) {
        unsigned v = 0;

        for (i = 3; i < 7; i++) {
            int h = pd_hexval((unsigned char)nm[i]);

            if (h < 0)
                return 0;
            v = v * 16 + (unsigned)h;
        }
        return v;
    }
    if (l >= 5 && l <= 7 && nm[0] == 'u') {
        unsigned v = 0;

        for (i = 1; i < l; i++) {
            int h = pd_hexval((unsigned char)nm[i]);

            if (h < 0)
                return 0;
            v = v * 16 + (unsigned)h;
        }
        return v;
    }
    for (i = 0; i < 32; i++) {
        if (PD_L1U[i][0] && strcmp(nm, PD_L1U[i]) == 0)
            return 0xC0 + (unsigned)i;
        if (PD_L1L[i][0] && strcmp(nm, PD_L1L[i]) == 0)
            return 0xE0 + (unsigned)i;
    }
    for (i = 0; PD_GLYPH[i].n; i++)
        if (strcmp(nm, PD_GLYPH[i].n) == 0)
            return PD_GLYPH[i].cp;
    return 0;
}

static void pd_base_encoding(unsigned *enc, int base)
{
    unsigned c;

    for (c = 0; c < 256; c++) {
        unsigned cp = 0;

        if (c >= 0x20 && c < 0x7F)
            cp = c;
        else if (c >= 0x80 && base == 1)
            cp = PD_MACROMAN[c - 0x80];
        else if (c >= 0x80 && c < 0xA0)
            cp = PD_CP1252[c - 0x80];
        else if (c >= 0xA0)
            cp = c == 0xA0 ? 0x20 : c;
        enc[c] = cp;
    }
    if (base == 2) {                                    /* StandardEncoding */
        enc[0x27] = 0x2019;
        enc[0x60] = 0x2018;
        enc[0xAE] = 0xFB01;
        enc[0xAF] = 0xFB02;
        for (c = 0x80; c < 0xA0; c++)
            enc[c] = 0;
    }
}

static int pdf_cm_cmp(const void *a, const void *b)
{
    const PdCm *x = (const PdCm *)a, *y = (const PdCm *)b;

    return x->lo < y->lo ? -1 : x->lo > y->lo;
}

static int pdf_cw_cmp(const void *a, const void *b)
{
    const PdCw *x = (const PdCw *)a, *y = (const PdCw *)b;

    return x->lo < y->lo ? -1 : x->lo > y->lo;
}

static int pdf_cm_add(PdFont *f, unsigned lo, unsigned hi, const unsigned *cps, size_t n)
{
    PdCm *c;
    size_t i;
    char tmp[8];

    if (n == 0 || n > 8 || hi < lo)
        return 0;
    if (f->ncm == f->capcm) {
        size_t nc = f->capcm ? f->capcm * 2 : 256;
        PdCm *nm = (PdCm *)realloc(f->cm, nc * sizeof *nm);

        if (!nm)
            return -1;
        f->cm = nm;
        f->capcm = nc;
    }
    c = &f->cm[f->ncm];
    c->lo = lo;
    c->hi = hi;
    c->last = cps[n - 1];
    c->pfx_off = (unsigned)f->npool;
    c->pfx_len = 0;
    for (i = 0; i + 1 < n; i++) {
        size_t l = utf8_encode(cps[i], tmp);

        if (f->npool + l > f->cappool) {
            size_t nc = f->cappool ? f->cappool * 2 : 256;
            char *np = (char *)realloc(f->pool, nc);

            if (!np)
                return -1;
            f->pool = np;
            f->cappool = nc;
        }
        memcpy(f->pool + f->npool, tmp, l);
        f->npool += l;
        c->pfx_len += (unsigned)l;
    }
    f->ncm++;
    return 0;
}

/* One token of a CMap: 1 = <hex> (bytes in buf), 2 = '[', 3 = ']', 4 = a
 * keyword starting with "end", 5 = another word / character. */
static int pdf_cm_tok(const char **pp, const char *e, unsigned char *buf, size_t cap, size_t *n)
{
    const char *p = *pp;

    while (p < e && pdf_isws((unsigned char)*p))
        p++;
    *pp = p;
    if (p >= e)
        return 0;
    if (*p == '<' && !(p + 1 < e && p[1] == '<')) {
        int hi = -1;

        *n = 0;
        p++;
        while (p < e && *p != '>') {
            int v = pd_hexval((unsigned char)*p++);

            if (v < 0)
                continue;
            if (hi < 0) {
                hi = v;
            } else {
                if (*n < cap)
                    buf[(*n)++] = (unsigned char)(hi * 16 + v);
                hi = -1;
            }
        }
        if (hi >= 0 && *n < cap)
            buf[(*n)++] = (unsigned char)(hi * 16);
        *pp = p < e ? p + 1 : e;
        return 1;
    }
    if (*p == '[') {
        *pp = p + 1;
        return 2;
    }
    if (*p == ']') {
        *pp = p + 1;
        return 3;
    }
    if (pd_alpha((unsigned char)*p)) {
        int is_end = (e - p >= 3 && memcmp(p, "end", 3) == 0);

        while (p < e && !pdf_isws((unsigned char)*p) && !pdf_isdelim((unsigned char)*p))
            p++;
        *pp = p;
        return is_end ? 4 : 5;
    }
    *pp = p + 1;
    return 5;
}

static unsigned pd_be(const unsigned char *b, size_t n)
{
    unsigned v = 0;
    size_t i;

    for (i = 0; i < n && i < 4; i++)
        v = (v << 8) | b[i];
    return v;
}

/* UTF-16BE bytes -> code points. */
static size_t pd_utf16(const unsigned char *b, size_t n, unsigned *cps, size_t cap)
{
    size_t i = 0, k = 0;

    if (n == 1) {
        cps[0] = b[0];
        return 1;
    }
    while (i + 1 < n && k < cap) {
        unsigned u = ((unsigned)b[i] << 8) | b[i + 1];

        i += 2;
        if (u >= 0xD800 && u < 0xDC00 && i + 1 < n) {
            unsigned l = ((unsigned)b[i] << 8) | b[i + 1];

            if (l >= 0xDC00 && l < 0xE000) {
                u = 0x10000 + ((u - 0xD800) << 10) + (l - 0xDC00);
                i += 2;
            }
        }
        cps[k++] = u;
    }
    return k;
}

static void pdf_parse_cmap(PdFont *f, const char *s, size_t n)
{
    const char *p = s, *e = s + n;

    for (;;) {
        const char *q = pd_find(p, e, "begin");
        unsigned char a[16], b[16], c[64];
        size_t na, nb, nc;
        int k;

        if (!q)
            break;
        if (e - q >= 19 && memcmp(q, "begincodespacerange", 19) == 0) {
            p = q + 19;
            for (;;) {
                k = pdf_cm_tok(&p, e, a, sizeof a, &na);
                if (k == 0 || k == 4)
                    break;
                if (k == 1 && (int)na > f->nbytes_cs)
                    f->nbytes_cs = (int)na;
            }
        } else if (e - q >= 11 && memcmp(q, "beginbfchar", 11) == 0) {
            p = q + 11;
            for (;;) {
                unsigned cps[8];
                size_t ncp;

                k = pdf_cm_tok(&p, e, a, sizeof a, &na);
                if (k == 0 || k == 4)
                    break;
                if (k != 1)
                    continue;
                k = pdf_cm_tok(&p, e, c, sizeof c, &nc);
                if (k != 1)
                    continue;
                ncp = pd_utf16(c, nc, cps, 8);
                if (pdf_cm_add(f, pd_be(a, na), pd_be(a, na), cps, ncp))
                    return;
            }
        } else if (e - q >= 12 && memcmp(q, "beginbfrange", 12) == 0) {
            p = q + 12;
            for (;;) {
                unsigned lo, hi, cps[8];
                size_t ncp;

                k = pdf_cm_tok(&p, e, a, sizeof a, &na);
                if (k == 0 || k == 4)
                    break;
                if (k != 1)
                    continue;
                k = pdf_cm_tok(&p, e, b, sizeof b, &nb);
                if (k != 1)
                    continue;
                lo = pd_be(a, na);
                hi = pd_be(b, nb);
                k = pdf_cm_tok(&p, e, c, sizeof c, &nc);
                if (k == 1) {
                    ncp = pd_utf16(c, nc, cps, 8);
                    if (pdf_cm_add(f, lo, hi, cps, ncp))
                        return;
                } else if (k == 2) {
                    unsigned code = lo;

                    for (;;) {
                        k = pdf_cm_tok(&p, e, c, sizeof c, &nc);
                        if (k != 1)
                            break;
                        ncp = pd_utf16(c, nc, cps, 8);
                        if (pdf_cm_add(f, code, code, cps, ncp))
                            return;
                        code++;
                    }
                } else if (k == 0 || k == 4) {
                    break;
                }
            }
        } else {
            p = q + 5;
        }
    }
    if (f->ncm)
        qsort(f->cm, f->ncm, sizeof *f->cm, pdf_cm_cmp);
}

static size_t pdf_cm_lookup(const PdFont *f, unsigned code, char *out)
{
    size_t lo = 0, hi = f->ncm, k;

    while (lo < hi) {
        size_t mid = (lo + hi) / 2;

        if (f->cm[mid].lo <= code)
            lo = mid + 1;
        else
            hi = mid;
    }
    for (k = 1; k <= 4 && lo >= k; k++) {
        const PdCm *c = &f->cm[lo - k];

        if (code >= c->lo && code <= c->hi) {
            size_t n = c->pfx_len;

            if (n)
                memcpy(out, f->pool + c->pfx_off, n);
            n += utf8_encode(c->last + (code - c->lo), out + n);
            return n;
        }
    }
    return 0;
}

static double pdf_font_width(const PdFont *f, unsigned code)
{
    if (f->code2) {
        size_t lo = 0, hi = f->ncw, k;

        while (lo < hi) {
            size_t mid = (lo + hi) / 2;

            if (f->cw[mid].lo <= code)
                lo = mid + 1;
            else
                hi = mid;
        }
        for (k = 1; k <= 3 && lo >= k; k++)
            if (code >= f->cw[lo - k].lo && code <= f->cw[lo - k].hi)
                return f->cw[lo - k].w;
        return f->dw;
    }
    return (code < 256 && f->w[code] >= 0) ? f->w[code] : f->dw;
}

static int pdf_cw_add(PdFont *f, unsigned lo, unsigned hi, double w)
{
    if (f->ncw == f->capcw) {
        size_t nc = f->capcw ? f->capcw * 2 : 256;
        PdCw *nw = (PdCw *)realloc(f->cw, nc * sizeof *nw);

        if (!nw)
            return -1;
        f->cw = nw;
        f->capcw = nc;
    }
    f->cw[f->ncw].lo = lo;
    f->cw[f->ncw].hi = hi;
    f->cw[f->ncw].w = w;
    f->ncw++;
    return 0;
}

static void pdf_font_encoding(PdfDoc *D, PdFont *f, PV d)
{
    PV e = pdf_deref(D, pv_dict_get(d, "Encoding")), diffs = pv_null();
    char nm[40];
    int base = 0;

    if (pv_ok(e) && *e.p == '/') {
        if (pv_name(e, nm, sizeof nm)) {
            if (!strcmp(nm, "MacRomanEncoding"))
                base = 1;
            else if (!strcmp(nm, "StandardEncoding"))
                base = 2;
        }
    } else if (pv_ok(e) && e.p + 1 < e.e && e.p[0] == '<') {
        PV be = pdf_deref(D, pv_dict_get(e, "BaseEncoding"));

        if (pv_ok(be) && pv_name(be, nm, sizeof nm)) {
            if (!strcmp(nm, "MacRomanEncoding"))
                base = 1;
            else if (!strcmp(nm, "StandardEncoding"))
                base = 2;
        }
        diffs = pdf_deref(D, pv_dict_get(e, "Differences"));
    }
    pd_base_encoding(f->enc, base);
    if (pv_ok(diffs) && *diffs.p == '[') {
        PV it = diffs;
        long code = 0;

        it.p++;
        for (;;) {
            it = pv_ws(it);
            if (it.p >= it.e || *it.p == ']')
                break;
            if (*it.p == '/') {
                if (pv_name(it, nm, sizeof nm) && code >= 0 && code < 256)
                    f->enc[code] = pd_glyph_cp(nm);
                code++;
            } else {
                long v;

                if (pv_int(it, &v))
                    code = v;
            }
            it = pv_skip(it);
        }
    }
}

static void pdf_font_widths(PdfDoc *D, PdFont *f, PV d, int is0)
{
    if (is0) {
        PV df = pdf_deref(D, pv_dict_get(d, "DescendantFonts")), x, w;
        double dwv;

        if (!pv_ok(df) || *df.p != '[')
            return;
        x = df;
        x.p++;
        x = pdf_deref(D, pv_ws(x));
        if (!pv_ok(x))
            return;
        w = pdf_deref(D, pv_dict_get(x, "DW"));
        f->dw = (pv_ok(w) && pv_num(w, &dwv)) ? dwv : 1000;
        w = pdf_deref(D, pv_dict_get(x, "W"));
        if (pv_ok(w) && *w.p == '[') {
            PV it = w;

            it.p++;
            for (;;) {
                long c1;
                double v;

                it = pv_ws(it);
                if (it.p >= it.e || *it.p == ']')
                    break;
                if (!pv_int(it, &c1))
                    break;
                it = pv_skip(it);
                it = pv_ws(it);
                if (it.p >= it.e)
                    break;
                if (*it.p == '[') {
                    long c = c1;

                    it.p++;
                    for (;;) {
                        it = pv_ws(it);
                        if (it.p >= it.e || *it.p == ']') {
                            it.p++;
                            break;
                        }
                        if (pv_num(it, &v))
                            pdf_cw_add(f, (unsigned)c, (unsigned)c, v);
                        c++;
                        it = pv_skip(it);
                    }
                } else {
                    long c2;

                    if (!pv_int(it, &c2))
                        break;
                    it = pv_skip(it);
                    it = pv_ws(it);
                    if (pv_num(it, &v))
                        pdf_cw_add(f, (unsigned)c1, (unsigned)c2, v);
                    it = pv_skip(it);
                }
            }
            if (f->ncw)
                qsort(f->cw, f->ncw, sizeof *f->cw, pdf_cw_cmp);
        }
    } else {
        PV fc = pdf_deref(D, pv_dict_get(d, "FirstChar"));
        PV ws = pdf_deref(D, pv_dict_get(d, "Widths"));
        PV fd = pdf_deref(D, pv_dict_get(d, "FontDescriptor"));
        long first = 0;
        double mw;

        if (pv_ok(fd)) {
            PV m = pdf_deref(D, pv_dict_get(fd, "MissingWidth"));

            if (pv_ok(m) && pv_num(m, &mw) && mw > 0)
                f->dw = mw;
        }
        if (pv_ok(fc))
            pv_int(fc, &first);
        if (pv_ok(ws) && *ws.p == '[') {
            PV it = ws;
            long c = first;

            it.p++;
            for (;;) {
                double v;
                PV el;

                it = pv_ws(it);
                if (it.p >= it.e || *it.p == ']')
                    break;
                el = pdf_deref(D, it);
                if (pv_ok(el) && pv_num(el, &v) && c >= 0 && c < 256)
                    f->w[c] = v;
                c++;
                it = pv_skip(it);
            }
        }
    }
}

static PdFont *pdf_font_load(PdfDoc *D, PV fobj)
{
    PdFont *f = (PdFont *)calloc(1, sizeof *f);
    PV d = pv_ws(fobj), t, tu;
    char nm[32];
    int is0, i;

    if (!f)
        return NULL;
    f->key = fobj.p;
    f->dw = 500;
    for (i = 0; i < 256; i++)
        f->w[i] = -1;
    t = pv_dict_get(d, "Subtype");
    is0 = pv_ok(t) && pv_name(t, nm, sizeof nm) && strcmp(nm, "Type0") == 0;
    f->code2 = is0;
    tu = pdf_deref(D, pv_dict_get(d, "ToUnicode"));
    if (pv_ok(tu)) {
        PdBuf cm = { NULL, 0, 0 };

        if (pdf_stream(D, tu, &cm) == 0 && cm.n)
            pdf_parse_cmap(f, cm.p, cm.n);
        free(cm.p);
    }
    if (!is0)
        pdf_font_encoding(D, f, d);
    else if (!f->ncm)
        f->undecodable = 1;
    if (f->ncm && f->nbytes_cs)
        f->code2 = f->nbytes_cs >= 2;
    pdf_font_widths(D, f, d, is0);
    return f;
}

static void pdf_font_free(PdFont *f)
{
    if (!f)
        return;
    free(f->cm);
    free(f->pool);
    free(f->cw);
    free(f);
}

/* ---------- content streams ---------- */

typedef struct {
    double fsize, tc, tw, th, tl;
    PdFont *font;
} PdTS;

typedef struct {
    PdfDoc *D;
    PdBuf *out;
    PdFont **fonts;
    size_t nfonts, capfonts;
    PdTS ts, stk[32];
    int sp;
    double tm[6], tlm[6];
    int have_last, pend, started, depth, oom;
    double last_x, last_y, prev_gap;
    int dry, in_head;                   /* dry: first pass, only measures    */
    double body, cur_eff;               /* body text size; size of this run  */
    struct { double key, w; } hist[48];
    int nhist;
} PdfCtx;

typedef struct {
    int type;                           /* 1 number 2 string 3 name 4 array 5 other */
    double num;
    const char *s, *e;
} PdOp;

static PdFont *pdf_get_font(PdfCtx *c, PV res, const char *name)
{
    PV fd = pdf_deref(c->D, pv_dict_get(res, "Font")), fv, fo;
    size_t i;
    PdFont *f;

    if (!pv_ok(fd))
        return NULL;
    fv = pv_dict_get(fd, name);
    fo = pdf_deref(c->D, fv);
    if (!pv_ok(fo))
        return NULL;
    for (i = 0; i < c->nfonts; i++)
        if (c->fonts[i]->key == fo.p)
            return c->fonts[i];
    f = pdf_font_load(c->D, fo);
    if (!f) {
        c->oom = 1;
        return NULL;
    }
    if (c->nfonts == c->capfonts) {
        size_t nc = c->capfonts ? c->capfonts * 2 : 16;
        PdFont **nf = (PdFont **)realloc(c->fonts, nc * sizeof *nf);

        if (!nf) {
            pdf_font_free(f);
            c->oom = 1;
            return NULL;
        }
        c->fonts = nf;
        c->capfonts = nc;
    }
    c->fonts[c->nfonts++] = f;
    return f;
}

/* Text (UTF-8) of one character; pending separators are written first. */
static void pdf_put(PdfCtx *c, const char *u, size_t n)
{
    PdBuf *o = c->out;

    int is_head;

    if (n == 0)
        return;
    if ((n == 1 && (u[0] == ' ' || (unsigned char)u[0] < 0x20)) ||
        (n == 2 && (unsigned char)u[0] == 0xC2 && (unsigned char)u[1] == 0xA0)) {
        if (!c->dry && c->pend < 1)
            c->pend = 1;
        return;
    }
    if (c->dry) {                                       /* size histogram */
        double key = floor(c->cur_eff * 2 + 0.5) / 2;
        int i;

        for (i = 0; i < c->nhist; i++)
            if (c->hist[i].key == key)
                break;
        if (i == c->nhist) {
            if (c->nhist == 48)
                return;
            c->hist[c->nhist].key = key;
            c->hist[c->nhist].w = 0;
            c->nhist++;
        }
        c->hist[i].w += 1;
        return;
    }
    is_head = c->body > 0 && c->cur_eff >= 1.15 * c->body;
    if (is_head != c->in_head && c->started)
        c->pend = 3;
    else if (is_head && c->pend > 2)
        c->pend = 2;                                    /* wrapped heading */
    if (c->started && c->pend) {
        if (c->pend >= 3) {
            if (pd_put(o, "\n\n", 2))
                c->oom = 1;
        } else if (c->pend == 2) {
            char last = o->n ? o->p[o->n - 1] : 0;
            char prev = o->n > 1 ? o->p[o->n - 2] : 0;

            if (last == '-' && (pd_alpha((unsigned char)prev) || (unsigned char)prev >= 0x80) &&
                (((unsigned char)u[0] >= 'a' && (unsigned char)u[0] <= 'z') ||
                 ((unsigned char)u[0] >= 0xC3 && (unsigned char)u[0] <= 0xC5)))
                o->n--, o->p[o->n] = 0;                 /* inter-\nnet */
            else if (pd_putc(o, ' '))
                c->oom = 1;
        } else if (o->n && o->p[o->n - 1] != ' ' && o->p[o->n - 1] != '\n') {
            if (pd_putc(o, ' '))
                c->oom = 1;
        }
    }
    if (is_head && !c->in_head && pd_put(o, "\x01H ", 3))
        c->oom = 1;
    c->in_head = is_head;
    c->pend = 0;
    c->started = 1;
    if (pd_put(o, u, n))
        c->oom = 1;
}

/* Called at the start of every text-showing operator: compares the current
 * text position with the end of the previous text. */
static void pdf_begin_run(PdfCtx *c)
{
    double eff = c->ts.fsize * sqrt(c->tm[2] * c->tm[2] + c->tm[3] * c->tm[3]);
    double x = c->tm[4], y = c->tm[5], dy;

    if (eff <= 0)
        eff = c->ts.fsize > 0 ? c->ts.fsize : 10;
    c->cur_eff = eff;
    if (!c->have_last)
        return;
    dy = c->last_y - y;
    if (fabs(dy) <= 0.5 * eff) {
        double gap = x - c->last_x;

        if (gap > 0.17 * eff || gap < -eff)
            if (c->pend < 1)
                c->pend = 1;
    } else if (dy > 0) {                                /* next line down */
        if ((c->prev_gap > 0 && dy > 1.45 * c->prev_gap) || dy > 2.2 * eff) {
            c->pend = 3;
        } else {
            if (c->pend < 2)
                c->pend = 2;
            c->prev_gap = dy;
        }
    } else if (dy < -eff) {                             /* back up: column */
        c->pend = 3;
    } else if (c->pend < 1) {
        c->pend = 1;
    }
}

static void pdf_show(PdfCtx *c, const char *bytes, size_t n)
{
    const PdFont *f = c->ts.font;
    const unsigned char *b = (const unsigned char *)bytes;
    size_t i = 0;

    if (!f || f->undecodable)
        return;
    while (i < n) {
        unsigned code;
        char u[64];
        size_t ul = 0;
        double w;

        if (f->code2 && i + 1 < n) {
            code = ((unsigned)b[i] << 8) | b[i + 1];
            i += 2;
        } else {
            code = b[i++];
        }
        if (f->ncm)
            ul = pdf_cm_lookup(f, code, u);
        if (!ul && !f->code2 && code < 256 && f->enc[code])
            ul = utf8_encode(f->enc[code], u);
        if (ul)
            pdf_put(c, u, ul);
        w = pdf_font_width(f, code) / 1000.0 * c->ts.fsize + c->ts.tc;
        if (!f->code2 && code == 32)
            w += c->ts.tw;
        w *= c->ts.th;
        c->tm[4] += w * c->tm[0];
        c->tm[5] += w * c->tm[1];
        c->last_x = c->tm[4];
        c->last_y = c->tm[5];
        c->have_last = 1;
    }
}

static void pdf_show_op(PdfCtx *c, const PdOp *o)
{
    PdBuf sb = { NULL, 0, 0 };

    pdf_begin_run(c);
    if (o->type == 2) {
        pdf_str_decode(o->s, o->e, &sb);
        pdf_show(c, sb.p, sb.n);
    } else if (o->type == 4) {
        PV it;

        it.p = o->s;
        it.e = o->e;
        for (;;) {
            it = pv_ws(it);
            if (it.p >= it.e)
                break;
            if (*it.p == '(' || *it.p == '<') {
                sb.n = 0;
                if (sb.p)
                    sb.p[0] = 0;
                pdf_str_decode(it.p, it.e, &sb);
                pdf_show(c, sb.p, sb.n);
            } else {
                double v;

                if (pv_num(it, &v)) {
                    double adj = -v / 1000.0 * c->ts.fsize * c->ts.th;

                    c->tm[4] += adj * c->tm[0];
                    c->tm[5] += adj * c->tm[1];
                    c->last_x = c->tm[4];
                    c->last_y = c->tm[5];
                    if (v < -170 && c->pend < 1)
                        c->pend = 1;
                }
            }
            it = pv_skip(it);
        }
    }
    free(sb.p);
}

static void pdf_td(PdfCtx *c, double tx, double ty)
{
    c->tlm[4] += tx * c->tlm[0] + ty * c->tlm[2];
    c->tlm[5] += tx * c->tlm[1] + ty * c->tlm[3];
    memcpy(c->tm, c->tlm, sizeof c->tm);
}

static void pdf_ident(double *m)
{
    m[0] = 1; m[1] = 0; m[2] = 0; m[3] = 1; m[4] = 0; m[5] = 0;
}

static void pdf_run(PdfCtx *c, const char *s, size_t n, PV res);

static void pdf_do(PdfCtx *c, PV res, const PdOp *o)
{
    char nm[48];
    PV xd = pdf_deref(c->D, pv_dict_get(res, "XObject")), xo, d, t, xr;
    size_t l = (size_t)(o->e - o->s);
    PdBuf st = { NULL, 0, 0 };
    PdTS save;
    double sm[6], sl[6];

    if (c->depth >= 5 || !pv_ok(xd) || l == 0 || l >= sizeof nm)
        return;
    memcpy(nm, o->s, l);
    nm[l] = 0;
    xo = pdf_deref(c->D, pv_dict_get(xd, nm));
    if (!pv_ok(xo))
        return;
    d = xo;
    t = pv_dict_get(d, "Subtype");
    if (!pv_ok(t) || !pv_is_name(t, "Form"))
        return;
    if (pdf_stream(c->D, xo, &st) || st.n == 0) {
        free(st.p);
        return;
    }
    xr = pdf_deref(c->D, pv_dict_get(d, "Resources"));
    save = c->ts;
    memcpy(sm, c->tm, sizeof sm);
    memcpy(sl, c->tlm, sizeof sl);
    c->depth++;
    pdf_run(c, st.p, st.n, pv_ok(xr) ? xr : res);
    c->depth--;
    c->ts = save;
    memcpy(c->tm, sm, sizeof sm);
    memcpy(c->tlm, sl, sizeof sl);
    free(st.p);
}

static void pdf_run(PdfCtx *c, const char *s, size_t n, PV res)
{
    const char *p = s, *e = s + n;
    PdOp a[24];
    int na = 0;

    while (p < e && !c->oom) {
        unsigned char ch;
        PdOp o;
        int push = 1;

        while (p < e && pdf_isws((unsigned char)*p))
            p++;
        if (p >= e)
            break;
        ch = (unsigned char)*p;
        memset(&o, 0, sizeof o);
        if (ch == '%') {
            while (p < e && *p != '\n' && *p != '\r')
                p++;
            continue;
        }
        if (ch == '(' || (ch == '<' && !(p + 1 < e && p[1] == '<'))) {
            PV v;

            v.p = p;
            v.e = e;
            v = pv_skip(v);
            o.type = 2;
            o.s = p;
            o.e = v.p;
            p = v.p;
        } else if (ch == '<') {
            PV v;

            v.p = p;
            v.e = e;
            v = pv_skip(v);
            o.type = 5;
            p = v.p;
        } else if (ch == '[') {
            PV v;

            v.p = p;
            v.e = e;
            v = pv_skip(v);
            o.type = 4;
            o.s = p + 1;
            o.e = (v.p > p + 1 && v.p[-1] == ']') ? v.p - 1 : v.p;
            p = v.p;
        } else if (ch == '/') {
            const char *q = p + 1;

            while (q < e && !pdf_isws((unsigned char)*q) && !pdf_isdelim((unsigned char)*q))
                q++;
            o.type = 3;
            o.s = p + 1;
            o.e = q;
            p = q;
        } else if ((ch >= '0' && ch <= '9') || ch == '-' || ch == '+' || ch == '.') {
            PV v;
            const char *q = p;

            v.p = p;
            v.e = e;
            while (q < e && !pdf_isws((unsigned char)*q) && !pdf_isdelim((unsigned char)*q))
                q++;
            if (pv_num(v, &o.num))
                o.type = 1;
            else
                push = 0;
            p = q;
        } else if (ch == ']' || ch == ')' || ch == '>' || ch == '{' || ch == '}') {
            p++;
            continue;
        } else {
            char op[8];
            size_t l = 0;
            const char *q = p;

            while (q < e && !pdf_isws((unsigned char)*q) && !pdf_isdelim((unsigned char)*q)) {
                if (l < sizeof op - 1)
                    op[l++] = *q;
                q++;
            }
            op[l] = 0;
            p = q;
            if (l == 0)
                p++;
            if (!strcmp(op, "Tj")) {
                if (na >= 1) pdf_show_op(c, &a[na - 1]);
            } else if (!strcmp(op, "TJ")) {
                if (na >= 1) pdf_show_op(c, &a[na - 1]);
            } else if (!strcmp(op, "Td")) {
                if (na >= 2 && a[na - 2].type == 1 && a[na - 1].type == 1)
                    pdf_td(c, a[na - 2].num, a[na - 1].num);
            } else if (!strcmp(op, "TD")) {
                if (na >= 2 && a[na - 2].type == 1 && a[na - 1].type == 1) {
                    c->ts.tl = -a[na - 1].num;
                    pdf_td(c, a[na - 2].num, a[na - 1].num);
                }
            } else if (!strcmp(op, "Tm")) {
                if (na >= 6) {
                    int k;

                    for (k = 0; k < 6; k++)
                        c->tm[k] = c->tlm[k] = a[na - 6 + k].num;
                }
            } else if (!strcmp(op, "T*")) {
                pdf_td(c, 0, -c->ts.tl);
            } else if (!strcmp(op, "Tf")) {
                if (na >= 2 && a[na - 2].type == 3 && a[na - 1].type == 1) {
                    char nm[48];
                    size_t nl = (size_t)(a[na - 2].e - a[na - 2].s);

                    if (nl < sizeof nm) {
                        memcpy(nm, a[na - 2].s, nl);
                        nm[nl] = 0;
                        c->ts.font = pdf_get_font(c, res, nm);
                    } else {
                        c->ts.font = NULL;
                    }
                    c->ts.fsize = a[na - 1].num;
                }
            } else if (!strcmp(op, "BT")) {
                pdf_ident(c->tm);
                pdf_ident(c->tlm);
            } else if (!strcmp(op, "'")) {
                pdf_td(c, 0, -c->ts.tl);
                if (na >= 1) pdf_show_op(c, &a[na - 1]);
            } else if (!strcmp(op, "\"")) {
                if (na >= 3) {
                    c->ts.tw = a[na - 3].num;
                    c->ts.tc = a[na - 2].num;
                }
                pdf_td(c, 0, -c->ts.tl);
                if (na >= 1) pdf_show_op(c, &a[na - 1]);
            } else if (!strcmp(op, "TL")) {
                if (na >= 1) c->ts.tl = a[na - 1].num;
            } else if (!strcmp(op, "Tc")) {
                if (na >= 1) c->ts.tc = a[na - 1].num;
            } else if (!strcmp(op, "Tw")) {
                if (na >= 1) c->ts.tw = a[na - 1].num;
            } else if (!strcmp(op, "Tz")) {
                if (na >= 1) c->ts.th = a[na - 1].num / 100.0;
            } else if (!strcmp(op, "q")) {
                if (c->sp < 32) c->stk[c->sp++] = c->ts;
            } else if (!strcmp(op, "Q")) {
                if (c->sp > 0) c->ts = c->stk[--c->sp];
            } else if (!strcmp(op, "Do")) {
                if (na >= 1 && a[na - 1].type == 3) pdf_do(c, res, &a[na - 1]);
            } else if (!strcmp(op, "BI")) {                     /* inline image */
                const char *q2 = p;

                for (;;) {
                    q2 = pd_find(q2, e, "EI");
                    if (!q2) {
                        q2 = e;
                        break;
                    }
                    if (pdf_isws((unsigned char)q2[-1]) &&
                        (q2 + 2 >= e || pdf_isws((unsigned char)q2[2]))) {
                        q2 += 2;
                        break;
                    }
                    q2 += 2;
                }
                p = q2;
            }
            na = 0;
            continue;
        }
        if (push) {
            if (na == 24) {
                memmove(a, a + 1, 23 * sizeof a[0]);
                na = 23;
            }
            a[na++] = o;
        }
    }
}

static void pdf_page_reset(PdfCtx *c)
{
    memset(&c->ts, 0, sizeof c->ts);
    c->ts.th = 1;
    c->sp = 0;
    pdf_ident(c->tm);
    pdf_ident(c->tlm);
    c->have_last = 0;
    c->pend = 0;
    c->started = 0;
    c->prev_gap = 0;
    c->in_head = 0;
    c->last_x = c->last_y = 0;
}

static int pdf_run_pages(PdfCtx *C, PdfPages *P)
{
    PdfDoc *D = C->D;
    size_t i;

    for (i = 0; i < P->n && !C->oom; i++) {
        PV res = pdf_deref(D, P->v[i].res), ct;

        if (!C->dry && pd_put(C->out, "\n\n\x01P\n\n", 6))
            return -1;
        pdf_page_reset(C);
        ct = pdf_deref(D, pv_dict_get(P->v[i].page, "Contents"));
        if (!pv_ok(ct))
            continue;
        if (*ct.p == '[') {
            PV it = ct;

            it.p++;
            for (;;) {
                PV so;
                PdBuf st = { NULL, 0, 0 };

                it = pv_ws(it);
                if (it.p >= it.e || *it.p == ']')
                    break;
                so = pdf_deref(D, it);
                if (pv_ok(so) && pdf_stream(D, so, &st) == 0 && st.n)
                    pdf_run(C, st.p, st.n, res);
                free(st.p);
                it = pv_skip(it);
            }
        } else {
            PdBuf st = { NULL, 0, 0 };

            if (pdf_stream(D, ct, &st) == 0 && st.n)
                pdf_run(C, st.p, st.n, res);
            free(st.p);
        }
    }
    return 0;
}

/* Text of the PDF in data[0..len): paragraphs separated by blank lines and
 * every page started by a line "\x01P". Returns 0 or -1 (not a PDF,
 * encrypted, no pages, out of memory). */
static int pd_pdf_to_text(const char *data, size_t len, PdBuf *out)
{
    PdfDoc D;
    PdfPages P;
    PdfCtx C;
    size_t k;
    int rc = -1;
    const char *hdr, *enc;

    memset(&D, 0, sizeof D);
    memset(&P, 0, sizeof P);
    memset(&C, 0, sizeof C);
    D.d = data;
    D.n = len;
    hdr = pd_find(data, data + (len < 1024 ? len : 1024), "%PDF-");
    if (!hdr)
        return -1;
    enc = pd_find(data, data + len, "/Encrypt");
    if (enc) {
        PV v;

        v.p = enc + 8;
        v.e = data + len;
        v = pv_ws(v);
        if (v.p < v.e && ((*v.p >= '0' && *v.p <= '9') || *v.p == '<'))
            return -1;                                  /* encrypted */
    }
    if (pdf_scan(&D))
        goto done;
    if (D.nent)
        qsort(D.ent, D.nent, sizeof *D.ent, pdf_ent_cmp);
    D.nsorted = D.nent;
    if (pdf_unpack_objstm(&D))
        goto done;
    if (pdf_pages(&D, &P) || P.n == 0)
        goto done;

    C.D = &D;
    C.out = out;
    C.dry = 1;                                          /* pass 1: sizes */
    if (pdf_run_pages(&C, &P))
        goto done;
    {
        int bi = -1, j;

        for (j = 0; j < C.nhist; j++)
            if (bi < 0 || C.hist[j].w > C.hist[bi].w)
                bi = j;
        C.body = bi >= 0 ? C.hist[bi].key : 0;
    }
    C.dry = 0;                                          /* pass 2: text  */
    if (pdf_run_pages(&C, &P))
        goto done;
    rc = C.oom ? -1 : 0;
done:
    for (k = 0; k < C.nfonts; k++)
        pdf_font_free(C.fonts[k]);
    free(C.fonts);
    for (k = 0; k < D.nostm; k++)
        free(D.ostm_p[k]);
    free(D.ostm_p);
    free(D.ostm_n);
    free(D.ent);
    free(P.v);
    return rc;
}

char *phrase_pdf_text(const void *data, size_t len, size_t *out_len)
{
    PdBuf b = { NULL, 0, 0 };
    size_t i, k = 0;

    if (out_len)
        *out_len = 0;
    if (!data || pd_pdf_to_text((const char *)data, len, &b)) {
        free(b.p);
        return NULL;
    }
    if (!b.p) {
        b.p = (char *)malloc(1);
        if (!b.p)
            return NULL;
        b.n = 0;
    }
    for (i = 0; i < b.n; i++) {                         /* "\x01P" -> form feed */
        if (b.p[i] == 1 && i + 1 < b.n && b.p[i + 1] == 'P') {
            b.p[k++] = '\f';
            i++;
        } else {
            b.p[k++] = b.p[i];
        }
    }
    b.p[k] = 0;
    if (out_len)
        *out_len = k;
    return b.p;
}

/* ====================================================================== */
/*  DOCX text extraction                                                  */
/* ====================================================================== */
/*
 * A .docx is a ZIP archive; its text is in word/document.xml. pd_docx_to_text()
 * reads the ZIP central directory, inflates word/document.xml (and
 * word/styles.xml, to know which paragraph styles are headings / list
 * styles) with the inflate above and walks the XML:
 *   - w:p paragraphs become blank-line separated paragraphs; a heading style
 *     ("heading N", Title, Subtitle, or an outline level) becomes a
 *     "\x01H" line, a numbered / bulleted paragraph a "\x01L" line;
 *   - the text is that of w:t (tracked deletions - w:delText - and field
 *     codes are not text); w:tab and w:br are blanks, a page break ends the
 *     paragraph; mc:Fallback copies of text boxes are skipped;
 *   - a table row becomes one paragraph (cells separated by blanks);
 *   - headers, footers, footnotes and comments are not read.
 */

typedef struct { char *id; int head, list; } PdStyle;
typedef struct { PdStyle *v; size_t n, cap; } PdStyles;

static unsigned pd_u16(const unsigned char *p) { return (unsigned)p[0] | ((unsigned)p[1] << 8); }
static unsigned long pd_u32(const unsigned char *p)
{
    return (unsigned long)p[0] | ((unsigned long)p[1] << 8) |
           ((unsigned long)p[2] << 16) | ((unsigned long)p[3] << 24);
}

/* Contents of the member `name` of the ZIP archive z[0..n) appended to out.
 * 0 = ok, 1 = no such member, -1 = damaged / unsupported. */
static int pd_zip_read(const unsigned char *z, size_t n, const char *name, PdBuf *out)
{
    size_t nl = strlen(name), i, start, cd, entries, k;
    int found;

    if (n < 22)
        return -1;
    start = n > 65557 ? n - 65557 : 0;
    found = 0;
    for (i = n - 22 + 1; i > start; ) {                 /* end of central dir */
        i--;
        if (z[i] == 'P' && z[i + 1] == 'K' && z[i + 2] == 5 && z[i + 3] == 6) {
            found = 1;
            break;
        }
    }
    if (!found)
        return -1;
    entries = pd_u16(z + i + 10);
    cd = (size_t)pd_u32(z + i + 16);
    if (cd == 0xFFFFFFFFUL || cd >= n)
        return -1;                                      /* zip64 */
    for (k = 0; k < entries; k++) {
        unsigned method, fl, el, cl;
        unsigned long csize, usize, lho;
        size_t p;

        if (cd + 46 > n || pd_u32(z + cd) != 0x02014B50UL)
            return -1;
        method = pd_u16(z + cd + 10);
        csize = pd_u32(z + cd + 20);
        usize = pd_u32(z + cd + 24);
        fl = pd_u16(z + cd + 28);
        el = pd_u16(z + cd + 30);
        cl = pd_u16(z + cd + 32);
        lho = pd_u32(z + cd + 42);
        if (cd + 46 + fl > n)
            return -1;
        if (fl == nl && memcmp(z + cd + 46, name, nl) == 0) {
            unsigned lfl, lel;

            if (lho + 30 > n || pd_u32(z + lho) != 0x04034B50UL)
                return -1;
            lfl = pd_u16(z + lho + 26);
            lel = pd_u16(z + lho + 28);
            p = (size_t)lho + 30 + lfl + lel;
            if (p > n || csize > n - p)
                return -1;
            if (usize > ((unsigned long)256 << 20))
                return -1;
            if (method == 0)
                return pd_put(out, (const char *)z + p, csize) ? -1 : 0;
            if (method == 8) {
                int err = pd_inflate(z + p, csize, out, (size_t)256 << 20);

                return (err && out->n == 0) ? -1 : 0;
            }
            return -1;
        }
        cd += 46 + fl + el + cl;
    }
    return 1;
}

/* ---------- a small XML tokenizer ---------- */

typedef struct {
    const char *ts, *te;        /* text before the tag */
    const char *a, *b;          /* the tag: '<' .. '>' (b is past the '>') */
    char name[48];              /* local name (prefix removed) */
    int closing, selfclose, special;
} PdX;

/* 0 at the end of the input (the last text is still in ts..te). */
static int pd_xml_next(const char **pp, const char *e, PdX *t)
{
    const char *p = *pp, *q, *g;
    size_t l = 0;

    t->ts = p;
    t->closing = t->selfclose = t->special = 0;
    t->name[0] = 0;
    q = p < e ? (const char *)memchr(p, '<', (size_t)(e - p)) : NULL;
    if (!q) {
        t->te = e;
        t->a = t->b = NULL;
        *pp = e;
        return 0;
    }
    t->te = q;
    t->a = q;
    if (q + 1 < e && (q[1] == '!' || q[1] == '?')) {
        t->special = 1;
        if (e - q >= 4 && memcmp(q, "<!--", 4) == 0) {
            g = pd_find(q + 4, e, "-->");
            t->b = g ? g + 3 : e;
        } else if (e - q >= 9 && memcmp(q, "<![CDATA[", 9) == 0) {
            g = pd_find(q + 9, e, "]]>");
            t->b = g ? g + 3 : e;
        } else {
            g = (const char *)memchr(q, '>', (size_t)(e - q));
            t->b = g ? g + 1 : e;
        }
        *pp = t->b;
        return 1;
    }
    {
        char quote = 0;

        g = q + 1;
        while (g < e) {
            if (quote) {
                if (*g == quote)
                    quote = 0;
            } else if (*g == '"' || *g == '\'') {
                quote = *g;
            } else if (*g == '>') {
                break;
            }
            g++;
        }
    }
    t->b = g < e ? g + 1 : e;
    *pp = t->b;
    {
        const char *s = q + 1, *x;

        if (s < e && *s == '/') {
            t->closing = 1;
            s++;
        }
        x = s;
        while (x < t->b && *x != ' ' && *x != '\t' && *x != '\n' && *x != '\r' &&
               *x != '/' && *x != '>')
            x++;
        {
            const char *ls = s, *c;

            for (c = s; c < x; c++)
                if (*c == ':')
                    ls = c + 1;
            for (; ls < x && l < sizeof t->name - 1; ls++)
                t->name[l++] = *ls;
            t->name[l] = 0;
        }
        if (t->b - t->a >= 2 && t->b[-2] == '/')
            t->selfclose = 1;
    }
    return 1;
}

/* The value of the attribute whose local name is `attr` in tag t. */
static int pd_xml_attr(const PdX *t, const char *attr, char *out, size_t cap)
{
    const char *p = t->a + 1, *e = t->b;
    size_t al = strlen(attr);

    if (p < e && *p == '/')
        p++;
    while (p < e && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r' && *p != '>' && *p != '/')
        p++;                                            /* element name */
    for (;;) {
        const char *ns, *ne, *ls;
        char q;

        while (p < e && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
            p++;
        if (p >= e || *p == '>' || *p == '/')
            return 0;
        ns = p;
        while (p < e && *p != '=' && *p != ' ' && *p != '\t' && *p != '>' && *p != '/')
            p++;
        ne = p;
        while (p < e && (*p == ' ' || *p == '\t'))
            p++;
        if (p >= e || *p != '=')
            continue;
        p++;
        while (p < e && (*p == ' ' || *p == '\t'))
            p++;
        if (p >= e || (*p != '"' && *p != '\''))
            return 0;
        q = *p++;
        {
            const char *vs = p, *c;

            while (p < e && *p != q)
                p++;
            ls = ns;
            for (c = ns; c < ne; c++)
                if (*c == ':')
                    ls = c + 1;
            if ((size_t)(ne - ls) == al && memcmp(ls, attr, al) == 0) {
                size_t l = (size_t)(p - vs);

                if (l >= cap)
                    l = cap - 1;
                memcpy(out, vs, l);
                out[l] = 0;
                return 1;
            }
            if (p < e)
                p++;
        }
    }
}

/* Text of an element (entities decoded, controls to blanks). */
static int pd_xml_text(PdBuf *b, const char *s, const char *e)
{
    while (s < e) {
        unsigned char c = (unsigned char)*s;

        if (c == '&') {
            char eb[8];
            size_t el = 0, used = pd_entity(s, 0, (size_t)(e - s), eb, &el);

            if (used) {
                if (pd_put(b, eb, el))
                    return -1;
                s += used;
                continue;
            }
        }
        if (c < 0x20 || c == 0x7F) {
            if (pd_putc(b, ' '))
                return -1;
        } else if (pd_putc(b, (char)c)) {
            return -1;
        }
        s++;
    }
    return 0;
}

/* ---------- styles ---------- */

static PdStyle *pd_style_get(PdStyles *S, const char *id)
{
    size_t i;

    for (i = 0; i < S->n; i++)
        if (strcmp(S->v[i].id, id) == 0)
            return &S->v[i];
    if (S->n == S->cap) {
        size_t nc = S->cap ? S->cap * 2 : 32;
        PdStyle *nv = (PdStyle *)realloc(S->v, nc * sizeof *nv);

        if (!nv)
            return NULL;
        S->v = nv;
        S->cap = nc;
    }
    S->v[S->n].id = pd_dup(id, strlen(id));
    if (!S->v[S->n].id)
        return NULL;
    S->v[S->n].head = S->v[S->n].list = 0;
    return &S->v[S->n++];
}

static void pd_styles_free(PdStyles *S)
{
    size_t i;

    for (i = 0; i < S->n; i++)
        free(S->v[i].id);
    free(S->v);
    memset(S, 0, sizeof *S);
}

static int pd_styles_parse(const char *x, size_t n, PdStyles *S)
{
    const char *p = x, *e = x + n;
    PdX t;
    PdStyle *cur = NULL;
    char val[96];

    while (pd_xml_next(&p, e, &t)) {
        if (t.special)
            continue;
        if (!strcmp(t.name, "style")) {
            if (t.closing) {
                cur = NULL;
            } else if (pd_xml_attr(&t, "styleId", val, sizeof val)) {
                cur = pd_style_get(S, val);
                if (!cur)
                    return -1;
                if (t.selfclose)
                    cur = NULL;
            }
        } else if (cur && !t.closing && !strcmp(t.name, "name")) {
            if (pd_xml_attr(&t, "val", val, sizeof val)) {
                size_t i;

                for (i = 0; val[i]; i++)
                    if (val[i] >= 'A' && val[i] <= 'Z')
                        val[i] = (char)(val[i] + 32);
                if (!strncmp(val, "heading", 7) || !strcmp(val, "title") ||
                    !strcmp(val, "subtitle"))
                    cur->head = 1;
                else if (!strncmp(val, "list bullet", 11) || !strncmp(val, "list number", 11) ||
                         !strcmp(val, "list paragraph"))
                    cur->list = 1;
            }
        } else if (cur && !t.closing && !strcmp(t.name, "numPr")) {
            cur->list = 1;
        } else if (cur && !t.closing && !strcmp(t.name, "outlineLvl")) {
            if (pd_xml_attr(&t, "val", val, sizeof val) && val[0] >= '0' && val[0] <= '8')
                cur->head = 1;
        }
    }
    return 0;
}

/* ---------- document.xml ---------- */

typedef struct {
    PdBuf txt;                  /* the paragraph being read */
    char style[96];
    int numbered, outline, in_ppr, in_t, fallback, tbl;
    int force_head;             /* ODT: this paragraph is a text:h */
} PdDx;

/* Writes the paragraph in d as one unit of the marked text. */
static int pd_dx_flush(PdDx *d, PdStyles *S, PdBuf *out)
{
    size_t i, k = 0;
    int head = d->force_head, list = d->numbered;
    PdStyle *st;
    char *t = d->txt.p;

    if (t) {                                            /* collapse blanks */
        int sp = 1;

        for (i = 0; i < d->txt.n; i++) {
            if (t[i] == ' ' || t[i] == '\t') {
                if (!sp)
                    t[k++] = ' ';
                sp = 1;
            } else {
                t[k++] = t[i];
                sp = 0;
            }
        }
        while (k && t[k - 1] == ' ')
            k--;
        t[k] = 0;
    }
    if (k) {
        if (d->style[0] && !d->tbl) {
            st = pd_style_get(S, d->style);
            if (st) {
                head = st->head;
                list = list || st->list;
            }
        }
        if (d->outline >= 0 && d->outline <= 8)
            head = 1;
        if (d->tbl)
            head = list = 0;
        if (head) {
            if (pd_put(out, "\x01H ", 3))
                return -1;
        } else if (list) {
            if (pd_put(out, "\x01L ", 3))
                return -1;
        }
        if (pd_put(out, t, k) || pd_put(out, "\n\n", 2))
            return -1;
    }
    d->txt.n = 0;
    if (d->txt.p)
        d->txt.p[0] = 0;
    d->style[0] = 0;
    d->numbered = 0;
    d->force_head = 0;
    d->outline = -1;
    return 0;
}

static int pd_docx_body(const char *x, size_t n, PdStyles *S, PdBuf *out)
{
    const char *p = x, *e = x + n;
    PdX t;
    PdDx d;
    char val[96];
    int rc = -1;

    memset(&d, 0, sizeof d);
    d.outline = -1;
    while (pd_xml_next(&p, e, &t)) {
        if (d.in_t && !d.fallback && t.te > t.ts && pd_xml_text(&d.txt, t.ts, t.te))
            goto done;
        if (!t.a)
            break;
        if (t.special)
            continue;
        if (d.fallback) {                               /* mc:Fallback copy */
            if (t.closing && !strcmp(t.name, "Fallback"))
                d.fallback = 0;
            continue;
        }
        if (!strcmp(t.name, "Fallback") && !t.closing && !t.selfclose) {
            d.fallback = 1;
        } else if (!strcmp(t.name, "t")) {
            d.in_t = !t.closing && !t.selfclose;
        } else if (t.closing) {
            if (!strcmp(t.name, "p")) {
                if (d.tbl) {
                    if (pd_putc(&d.txt, ' '))
                        goto done;
                } else if (pd_dx_flush(&d, S, out)) {
                    goto done;
                }
            } else if (!strcmp(t.name, "pPr")) {
                d.in_ppr = 0;
            } else if (!strcmp(t.name, "tc")) {
                if (pd_putc(&d.txt, ' '))
                    goto done;
            } else if (!strcmp(t.name, "tr")) {
                if (pd_dx_flush(&d, S, out))
                    goto done;
            } else if (!strcmp(t.name, "tbl")) {
                if (d.tbl > 0)
                    d.tbl--;
                if (d.tbl == 0 && pd_dx_flush(&d, S, out))
                    goto done;
            }
        } else if (!strcmp(t.name, "p")) {
            if (!d.tbl && pd_dx_flush(&d, S, out))      /* nested paragraph */
                goto done;
        } else if (!strcmp(t.name, "pPr")) {
            d.in_ppr = !t.selfclose;
        } else if (!strcmp(t.name, "pStyle") && d.in_ppr) {
            if (pd_xml_attr(&t, "val", val, sizeof val)) {
                strncpy(d.style, val, sizeof d.style - 1);
                d.style[sizeof d.style - 1] = 0;
            }
        } else if (!strcmp(t.name, "numPr") && d.in_ppr) {
            d.numbered = 1;
        } else if (!strcmp(t.name, "outlineLvl") && d.in_ppr) {
            if (pd_xml_attr(&t, "val", val, sizeof val) && val[0] >= '0' && val[0] <= '9')
                d.outline = val[0] - '0';
        } else if (!strcmp(t.name, "tbl")) {
            if (!d.tbl && pd_dx_flush(&d, S, out))
                goto done;
            d.tbl++;
        } else if (!strcmp(t.name, "tab") || !strcmp(t.name, "cr")) {
            if (!d.in_ppr && pd_putc(&d.txt, ' '))
                goto done;
        } else if (!strcmp(t.name, "br")) {
            if (pd_xml_attr(&t, "type", val, sizeof val) && !strcmp(val, "page") && !d.tbl) {
                if (pd_dx_flush(&d, S, out))
                    goto done;
            } else if (pd_putc(&d.txt, ' ')) {
                goto done;
            }
        } else if (!strcmp(t.name, "noBreakHyphen")) {
            if (pd_putc(&d.txt, '-'))
                goto done;
        }
    }
    if (pd_dx_flush(&d, S, out))
        goto done;
    rc = 0;
done:
    free(d.txt.p);
    return rc;
}

/* Marked text of the .docx in data[0..len) (as pd_pdf_to_text()). 0 or -1. */
static int pd_docx_to_text(const char *data, size_t len, PdBuf *out)
{
    PdBuf doc = { NULL, 0, 0 }, sty = { NULL, 0, 0 };
    PdStyles S;
    int rc = -1;

    memset(&S, 0, sizeof S);
    if (pd_zip_read((const unsigned char *)data, len, "word/document.xml", &doc) != 0 || !doc.n)
        goto done;
    if (pd_zip_read((const unsigned char *)data, len, "word/styles.xml", &sty) == 0 && sty.n)
        if (pd_styles_parse(sty.p, sty.n, &S))
            goto done;
    rc = pd_docx_body(doc.p, doc.n, &S, out);
done:
    free(doc.p);
    free(sty.p);
    pd_styles_free(&S);
    return rc;
}

/* Plain / markdown-like text of a .docx: headings as "# title", list items as
 * "- item", paragraphs separated by blank lines. */
char *phrase_docx_text(const void *data, size_t len, size_t *out_len)
{
    PdBuf b = { NULL, 0, 0 }, r = { NULL, 0, 0 };
    size_t i;

    if (out_len)
        *out_len = 0;
    if (!data || pd_docx_to_text((const char *)data, len, &b)) {
        free(b.p);
        return NULL;
    }
    for (i = 0; i < b.n; i++) {
        if (b.p[i] == 1 && i + 2 < b.n && (b.p[i + 1] == 'H' || b.p[i + 1] == 'L')) {
            if (pd_put(&r, b.p[i + 1] == 'H' ? "# " : "- ", 2)) {
                free(b.p);
                free(r.p);
                return NULL;
            }
            i += 2;
        } else if (pd_putc(&r, b.p[i])) {
            free(b.p);
            free(r.p);
            return NULL;
        }
    }
    free(b.p);
    if (!r.p) {
        r.p = (char *)malloc(1);
        if (!r.p)
            return NULL;
        r.p[0] = 0;
    }
    if (out_len)
        *out_len = r.n;
    return r.p;
}

/* ====================================================================== */
/*  ODT (OpenDocument text) extraction                                    */
/* ====================================================================== */
/*
 * An .odt is a ZIP archive whose text is in content.xml: text:h headings,
 * text:p paragraphs, text:list-item list items, table rows as units,
 * text:s / text:tab / text:line-break as blanks. Skipped with their content:
 * tracked changes, footnotes and endnotes, comments, generated indexes
 * (table of contents ...), drawing titles / descriptions and style tables.
 * The result is the marked text of pd_docx_to_text().
 */

static int pd_odt_skip(const char *n)
{
    static const char *const skip[] = {
        "tracked-changes", "note", "annotation", "title", "desc", "sequence-decls",
        "variable-decls", "user-field-decls", "font-face-decls",
        "scripts", "table-of-content", "alphabetical-index", "illustration-index",
        "table-index", "object-index", "user-index", "bibliography", NULL
    };
    size_t i;

    for (i = 0; skip[i]; i++)
        if (strcmp(n, skip[i]) == 0)
            return 1;
    return 0;
}

/* Paragraph style names that mean a heading: "Heading_20_1", "Title" ... */
static int pd_odt_headname(const char *n)
{
    char l[48];
    size_t i;

    for (i = 0; n[i] && i < sizeof l - 1; i++)
        l[i] = (char)((n[i] >= 'A' && n[i] <= 'Z') ? n[i] + 32 : n[i]);
    l[i] = 0;
    return !strncmp(l, "heading", 7) || !strcmp(l, "title") || !strcmp(l, "subtitle");
}

static int pd_odt_body(const char *x, size_t n, PdBuf *out)
{
    const char *p = x, *e = x + n;
    PdX t;
    PdDx d;
    PdStyles S;
    char val[96], par[96], skip_name[48];
    int skip_n = 0, list_depth = 0, rc = -1;

    memset(&d, 0, sizeof d);
    memset(&S, 0, sizeof S);
    d.outline = -1;
    skip_name[0] = 0;
    while (pd_xml_next(&p, e, &t)) {
        if (!skip_n && t.te > t.ts && pd_xml_text(&d.txt, t.ts, t.te))
            goto done;
        if (!t.a)
            break;
        if (t.special)
            continue;
        if (skip_n) {                                   /* inside a skipped element */
            if (!strcmp(t.name, skip_name) && !t.selfclose)
                skip_n += t.closing ? -1 : 1;
            continue;
        }
        if (!t.closing && !t.selfclose && pd_odt_skip(t.name)) {
            strcpy(skip_name, t.name);
            skip_n = 1;
            continue;
        }
        if (!strcmp(t.name, "style") && !t.closing &&
            pd_xml_attr(&t, "name", val, sizeof val)) {       /* automatic style */
            if (pd_xml_attr(&t, "parent-style-name", par, sizeof par) &&
                pd_odt_headname(par)) {
                PdStyle *st = pd_style_get(&S, val);

                if (!st)
                    goto done;
                st->head = 1;
            }
        } else if (!strcmp(t.name, "p") || !strcmp(t.name, "h")) {
            if (t.closing) {
                if (d.tbl) {
                    if (pd_putc(&d.txt, ' '))
                        goto done;
                } else if (pd_dx_flush(&d, &S, out)) {
                    goto done;
                }
            } else {
                if (!d.tbl && pd_dx_flush(&d, &S, out))
                    goto done;
                d.force_head = t.name[0] == 'h';
                if (!d.force_head && pd_xml_attr(&t, "style-name", val, sizeof val)) {
                    size_t k;

                    if (pd_odt_headname(val))
                        d.force_head = 1;
                    for (k = 0; k < S.n && !d.force_head; k++)
                        if (S.v[k].head && strcmp(S.v[k].id, val) == 0)
                            d.force_head = 1;
                }
                d.numbered = list_depth > 0;
                if (t.selfclose && pd_dx_flush(&d, &S, out))
                    goto done;
            }
        } else if (!strcmp(t.name, "list-item") || !strcmp(t.name, "list-header")) {
            if (!t.selfclose)
                list_depth += t.closing ? -1 : 1;
            if (list_depth < 0)
                list_depth = 0;
        } else if (!strcmp(t.name, "table") && !t.selfclose) {
            if (t.closing) {
                if (d.tbl > 0)
                    d.tbl--;
                if (d.tbl == 0 && pd_dx_flush(&d, &S, out))
                    goto done;
            } else {
                if (!d.tbl && pd_dx_flush(&d, &S, out))
                    goto done;
                d.tbl++;
            }
        } else if (!strcmp(t.name, "table-row") && t.closing) {
            if (pd_dx_flush(&d, &S, out))
                goto done;
        } else if (!strcmp(t.name, "table-cell") && t.closing) {
            if (pd_putc(&d.txt, ' '))
                goto done;
        } else if (!t.closing && !strcmp(t.name, "s")) {
            long c = 1;

            if (pd_xml_attr(&t, "c", val, sizeof val))
                c = atol(val);
            if (c < 1 || c > 1000)
                c = 1;
            if (pd_putc(&d.txt, ' '))
                goto done;
        } else if (!t.closing && (!strcmp(t.name, "tab") || !strcmp(t.name, "line-break"))) {
            if (pd_putc(&d.txt, ' '))
                goto done;
        }
    }
    if (pd_dx_flush(&d, &S, out))
        goto done;
    rc = 0;
done:
    free(d.txt.p);
    pd_styles_free(&S);
    return rc;
}

static int pd_odt_to_text(const char *data, size_t len, PdBuf *out)
{
    PdBuf doc = { NULL, 0, 0 };
    int rc = -1;

    if (pd_zip_read((const unsigned char *)data, len, "content.xml", &doc) == 0 && doc.n)
        rc = pd_odt_body(doc.p, doc.n, out);
    free(doc.p);
    return rc;
}

/* Plain / markdown-like text of an OpenDocument text file (.odt): headings
 * as "# title", list items as "- item", paragraphs separated by blank lines.
 * NULL if it is not an OpenDocument file or on out of memory. */
char *phrase_odt_text(const void *data, size_t len, size_t *out_len)
{
    PdBuf b = { NULL, 0, 0 }, r = { NULL, 0, 0 };
    size_t i;

    if (out_len)
        *out_len = 0;
    if (!data || pd_odt_to_text((const char *)data, len, &b)) {
        free(b.p);
        return NULL;
    }
    for (i = 0; i < b.n; i++) {
        if (b.p[i] == 1 && i + 2 < b.n && (b.p[i + 1] == 'H' || b.p[i + 1] == 'L')) {
            if (pd_put(&r, b.p[i + 1] == 'H' ? "# " : "- ", 2)) {
                free(b.p);
                free(r.p);
                return NULL;
            }
            i += 2;
        } else if (pd_putc(&r, b.p[i])) {
            free(b.p);
            free(r.p);
            return NULL;
        }
    }
    free(b.p);
    if (!r.p) {
        r.p = (char *)malloc(1);
        if (!r.p)
            return NULL;
        r.p[0] = 0;
    }
    if (out_len)
        *out_len = r.n;
    return r.p;
}

#else /* PHRASE_NO_RICH_TEXT: the public extractors exist but support nothing */

char *phrase_pdf_text(const void *data, size_t len, size_t *out_len)
{
    (void)data; (void)len;
    if (out_len)
        *out_len = 0;
    return NULL;
}

char *phrase_docx_text(const void *data, size_t len, size_t *out_len)
{
    (void)data; (void)len;
    if (out_len)
        *out_len = 0;
    return NULL;
}

char *phrase_odt_text(const void *data, size_t len, size_t *out_len)
{
    (void)data; (void)len;
    if (out_len)
        *out_len = 0;
    return NULL;
}

#endif /* !PHRASE_NO_RICH_TEXT (PDF, DOCX, ODT) */

static PhraseChunk *pd_split_impl(const char *text, size_t len, size_t *count,
                                  size_t max_words, size_t min_words,
                                  int flags)
{
    PdCtx c;
    PdOut o;
    PdBuf conv = { NULL, 0, 0 };
    int ok;
#ifndef PHRASE_NO_RICH_TEXT
    int html, pdf, docx;
#endif

    if (count)
        *count = 0;
    if (!text)
        return NULL;
    if (max_words == 0)
        max_words = PHRASE_DOC_DEFAULT_MAX_WORDS;
    if (min_words == 0)
        min_words = PHRASE_DOC_DEFAULT_MIN_WORDS;
    if (min_words > max_words)
        min_words = max_words;

    memset(&c, 0, sizeof c);
    memset(&o, 0, sizeof o);
    c.keep_code = (flags & PHRASE_DOC_KEEP_CODE) != 0;
#ifndef PHRASE_NO_RICH_TEXT
    pdf = (flags & PHRASE_DOC_PDF) ||
          (len >= 5 && memcmp(text, "%PDF-", 5) == 0);
    docx = !pdf && ((flags & PHRASE_DOC_DOCX) ||
           (flags & PHRASE_DOC_ODT) ||
           (len >= 4 && memcmp(text, "PK\x03\x04", 4) == 0));
    html = !pdf && !docx && ((flags & PHRASE_DOC_HTML) ||
           (!(flags & (PHRASE_DOC_MARKDOWN | PHRASE_DOC_PLAIN)) &&
            pd_looks_html(text, len)));
    if (pdf || docx) {
        int bad;

        if (pdf) {
            bad = pd_pdf_to_text(text, len, &conv);
        } else {
            bad = (flags & PHRASE_DOC_ODT) ? -1 : pd_docx_to_text(text, len, &conv);
            if (bad && !(flags & PHRASE_DOC_DOCX)) {     /* not Word: OpenDocument? */
                free(conv.p);
                conv.p = NULL;
                conv.n = conv.cap = 0;
                bad = pd_odt_to_text(text, len, &conv);
            }
        }
        if (bad) {
            free(conv.p);
            return NULL;
        }
        c.html = 1;                     /* marked text, like HTML's */
        c.src = conv.p ? conv.p : "";
        c.src_len = conv.n;
        c.md = 0;
    } else if (html) {
        if (pd_html_to_text(text, len, flags, &conv, &c.marks, &c.nmarks)) {
            free(conv.p);
            return NULL;
        }
        c.html = 1;
        c.src = text;
        c.src_len = len;
        c.md = 0;
    } else
#else
    /* rich text is compiled out: a format that was asked for (or that is recognised by its
     * header: PDF, Word / OpenDocument ZIP) cannot be read -> NULL. HTML is not auto-detected
     * (the page is split as plain text) and PHRASE_DOC_HTML_ALL is ignored. */
    if ((flags & (PHRASE_DOC_PDF | PHRASE_DOC_DOCX | PHRASE_DOC_ODT | PHRASE_DOC_HTML)) ||
        (len >= 5 && memcmp(text, "%PDF-", 5) == 0) ||
        (len >= 4 && memcmp(text, "PK\x03\x04", 4) == 0))
        return NULL;
#endif
    if (flags & PHRASE_DOC_MARKDOWN)
        c.md = 1;
    else if (flags & PHRASE_DOC_PLAIN)
        c.md = 0;
    else
        c.md = pd_looks_markdown(text, len);

#ifndef PHRASE_NO_RICH_TEXT
    ok = (html || pdf || docx) ? pd_scan(&c, conv.p ? conv.p : "", conv.n)
                       : pd_scan(&c, text, len);
#else
    ok = pd_scan(&c, text, len);
#endif
    free(conv.p);
    if (ok || pd_pack(&c, &o, max_words, min_words, flags)) {
        size_t i;

        for (i = 0; i < o.n; i++) {
            free(o.v[i].text);
            free(o.v[i].heading);
        }
        free(o.v);
        pd_ctx_free(&c);
        return NULL;
    }
    pd_ctx_free(&c);
    if (!o.v) {
        o.v = (PhraseChunk *)calloc(1, sizeof *o.v);
        if (!o.v)
            return NULL;
    }
    memset(&o.v[o.n], 0, sizeof o.v[o.n]);     /* terminator */
    if (count)
        *count = o.n;
    return o.v;
}

PhraseChunk *phrase_document_split(const char *text, size_t *count,
                                   size_t max_words, size_t min_words,
                                   int flags)
{
    if (count)
        *count = 0;
    if (!text)
        return NULL;
    return pd_split_impl(text, strlen(text), count, max_words, min_words, flags);
}

PhraseChunk *phrase_document_split_buffer(const void *data, size_t len,
                                          size_t *count, size_t max_words,
                                          size_t min_words, int flags)
{
    if (count)
        *count = 0;
    if (!data)
        return NULL;
    return pd_split_impl((const char *)data, len, count, max_words, min_words, flags);
}

PhraseChunk *phrase_document_split_file(const char *path, size_t *count,
                                        size_t max_words, size_t min_words,
                                        int flags)
{
    FILE *f;
    char *buf = NULL;
    size_t n = 0, cap = 0;
    PhraseChunk *r;

    if (count)
        *count = 0;
    if (!path)
        return NULL;
    f = fopen(path, "rb");
    if (!f)
        return NULL;
    for (;;) {
        size_t got;

        if (n + 4097 > cap) {
            char *nb;

            cap = cap ? cap * 2 : 16384;
            nb = (char *)realloc(buf, cap);
            if (!nb) {
                free(buf);
                fclose(f);
                return NULL;
            }
            buf = nb;
        }
        got = fread(buf + n, 1, cap - n - 1, f);
        n += got;
        if (got == 0)
            break;
    }
    if (ferror(f)) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    if (!buf) {
        buf = (char *)malloc(1);
        if (!buf)
            return NULL;
    }
    buf[n] = 0;
    r = phrase_document_split_buffer(buf, n, count, max_words, min_words, flags);
    free(buf);
    return r;
}

void phrase_document_free(PhraseChunk *chunks)
{
    size_t i;

    if (!chunks)
        return;
    for (i = 0; chunks[i].text; i++) {
        free(chunks[i].text);
        free(chunks[i].heading);
    }
    free(chunks);
}

Curve *phrase_document_to_polylines(const PhraseChunk *chunks, const char *lang,
                                    int flags, size_t *count)
{
    size_t n = 0, i;
    Curve *v;
    char sample_lang[8];

    if (count)
        *count = 0;
    if (!chunks)
        return NULL;
    while (chunks[n].text)
        n++;
    v = (Curve *)calloc(n ? n : 1, sizeof *v);
    if (!v)
        return NULL;

    if (!lang || (lower(lang[0]) == 'a' && word_equals(lang, strlen(lang), "auto"))) {
        /* one language for the whole document: detect it on its first
         * passages, not passage by passage (short passages are unreliable) */
        PdBuf s = { NULL, 0, 0 };
        const char *d = "en";

        for (i = 0; i < n && s.n < 4096; i++) {
            if (pd_put(&s, chunks[i].text, strlen(chunks[i].text)) ||
                pd_putc(&s, ' '))
                break;
        }
        if (s.p)
            d = phrase_detect_language(s.p);
        strncpy(sample_lang, d, sizeof sample_lang - 1);
        sample_lang[sizeof sample_lang - 1] = 0;
        free(s.p);
        lang = sample_lang;
    }
    for (i = 0; i < n; i++)
        if (phrase_to_polyline(chunks[i].text, &v[i], lang, flags) < 0)
            memset(&v[i], 0, sizeof v[i]);     /* keep the indexes aligned */
    if (count)
        *count = n;
    return v;
}

void phrase_document_curves_free(Curve *list, size_t count)
{
    size_t i;

    if (!list)
        return;
    for (i = 0; i < count; i++)
        curve_free(&list[i]);
    free(list);
}

/* ====================================================================== */
/*  phrase_structurize(): fill a JSON template from free text             */
/* ====================================================================== */

#define ST_MAXW 10                    /* longest window, in tokens          */

typedef struct { size_t off, len; } StTok;

typedef struct { char w[48]; int k; double v; } StFz;

/* The name that starts at a token; len 0 = none, or inside one. */
typedef struct StName { NameHit h; unsigned char len, in, person, reg; unsigned used; } StName;

typedef struct {
    const char    *text;
    size_t         tlen;
    Lang           L;
    char           lang[8];
    StTok         *t;
    size_t         n;
    Curve         *cv;               /* window cache, [n * ST_MAXW]        */
    unsigned char *have;
    unsigned char *claim;            /* token already used by another key  */
    int            fuzzy;            /* numeral words may be misspelled    */
    struct StName *nm;               /* names, [n]                         */
    StFz          *fz;               /* numeral spellings to compare with  */
    size_t         nfz;
} StDoc;

static int st_gap_plain(const StDoc *d, size_t a);
static unsigned st_name_types(const StDoc *d, size_t i);

static size_t st_tokfold(const StDoc *d, size_t i, char *out, size_t cap);
static int st_has_digit(const StDoc *d, size_t i);
static const BasicWord *st_bw(const StDoc *d, size_t i);
static int st_name_lead(const StDoc *d, size_t i);
static void st_regions(StDoc *d);

static int dt_type(const char *s, size_t n);
static int st_mii_ron(const StDoc *d, size_t i);
static int st_word_quality(const StDoc *d, size_t i);
static int st_region_word(const StDoc *d, size_t i);
static int st_name_negated(const StDoc *d, size_t i);
static size_t st_word_is(const StDoc *d, size_t i, const char *w);

typedef struct { char **v; size_t n, cap; } StList;

typedef struct {
    char   *val;                     /* what is returned                   */
    StList  ex;                      /* expressions that select it         */
} StOpt;

enum { ST_STRING, ST_ENUM, ST_NUMBER, ST_BOOL, ST_ARRAY, ST_NAME, ST_DATE };

typedef struct {
    char          *label;
    char          *spoken;           /* key[...]: how to call it, or NULL  */
    int            had;              /* value given by the caller          */
    StList         cue;              /* the ( ) part of the key            */
    int            type;
    unsigned       names;            /* "@judet": kinds of names           */
    int            person;           /* "@nume" 1, surname 2, first names 3 */
    int            dt;               /* "@data", "@ora": DT_*              */
    StOpt         *opt;
    size_t         nopt;
    int            found;            /* 0 = missing                        */
    int            rtype;            /* 0 string, 1 number, 2 bool, 3 array */
    char          *rstr;
    double         rnum;
    int            rbool;
    unsigned char *rsel;             /* array: which options matched       */
    StList         list;             /* rtype 5: strings                   */
} StKey;

typedef struct { double score; size_t start, len; int ok; } StHit;
typedef struct { double v; size_t t0, t1; int text; double mul; } StNum;
typedef struct { StNum *a; size_t n, cap; } StNums;

typedef struct {
    StDoc *raw;                      /* the text as given                  */
    StDoc *cor;                      /* the text after phrase_correct()    */
    SBuf   words;                    /* " word word ": words already used  */
    size_t pers[3];                  /* the person found: tokens from, to   */
} StCtx;

/* ---------- small helpers ---------- */

static char *st_dup(const char *s, size_t n)
{
    char *r = (char *)malloc(n + 1);

    if (!r)
        return NULL;
    memcpy(r, s, n);
    r[n] = 0;
    return r;
}

static void st_trim(const char **s, size_t *n)
{
    while (*n && (**s == ' ' || **s == '\t' || **s == '\r' || **s == '\n')) {
        (*s)++;
        (*n)--;
    }
    while (*n && ((*s)[*n - 1] == ' ' || (*s)[*n - 1] == '\t' ||
                  (*s)[*n - 1] == '\r' || (*s)[*n - 1] == '\n'))
        (*n)--;
}

static int st_list_push(StList *l, char *s)
{
    if (!s)
        return -1;
    if (l->n == l->cap) {
        size_t nc = l->cap ? l->cap * 2 : 4;
        char **nv = (char **)realloc(l->v, nc * sizeof *nv);

        if (!nv) {
            free(s);
            return -1;
        }
        l->v = nv;
        l->cap = nc;
    }
    l->v[l->n++] = s;
    return 0;
}

static void st_list_free(StList *l)
{
    size_t i;

    for (i = 0; i < l->n; i++)
        free(l->v[i]);
    free(l->v);
    memset(l, 0, sizeof *l);
}

static int st_alnum_byte(unsigned char c);

/* Adds an expression; "walking/hiking" inside it means either word, so
 * "do you like walking/hiking" becomes two expressions. */
static int st_push_expr(StList *l, const char *e, int depth)
{
    size_t n = strlen(e), i;

    for (i = 1; i + 1 < n && depth < 4; i++) {
        if (e[i] == '/' && st_alnum_byte((unsigned char)e[i - 1]) &&
            st_alnum_byte((unsigned char)e[i + 1])) {
            size_t a = i, b = i + 1;
            char *x;
            int rc;

            while (a > 0 && st_alnum_byte((unsigned char)e[a - 1]))
                a--;
            while (b < n && st_alnum_byte((unsigned char)e[b]))
                b++;
            x = (char *)malloc(n + 1);
            if (!x)
                return -1;
            memcpy(x, e, a);                               /* prefix + 1st word */
            memcpy(x + a, e + a, i - a);
            memcpy(x + i, e + b, n - b + 1);
            rc = st_push_expr(l, x, depth + 1);
            if (!rc) {                                     /* prefix + 2nd word */
                memcpy(x, e, a);
                memcpy(x + a, e + i + 1, b - (i + 1));
                memcpy(x + a + (b - (i + 1)), e + b, n - b + 1);
                rc = st_push_expr(l, x, depth + 1);
            }
            free(x);
            return rc;
        }
    }
    return st_list_push(l, st_dup(e, n));
}

/* Splits at '|' outside of parentheses; blanks trimmed, empty parts dropped. */
static int st_split_top(const char *s, StList *out)
{
    size_t i, start = 0, n = strlen(s);
    int depth = 0;

    for (i = 0; i <= n; i++) {
        char c = i < n ? s[i] : '|';

        if (i < n && c == '(')
            depth++;
        else if (i < n && c == ')' && depth > 0)
            depth--;
        if (i == n || (c == '|' && depth == 0)) {
            const char *p = s + start;
            size_t l = i - start;

            st_trim(&p, &l);
            if (l && st_list_push(out, st_dup(p, l)))
                return -1;
            start = i + 1;
        }
    }
    return 0;
}

/* "value(expr1|expr2)" -> value + expressions. With dflt, a value without
 * ( ) gets itself as its only expression. */
static int st_parse_item(const char *s, char **val, StList *ex, int dflt)
{
    size_t n = strlen(s), i, op = n;
    const char *v = s;
    size_t vl;

    for (i = 0; i < n; i++)
        if (s[i] == '(') {
            op = i;
            break;
        }
    vl = op;
    st_trim(&v, &vl);
    *val = st_dup(v, vl);
    if (!*val)
        return -1;
    if (op < n) {
        size_t cl = n;
        int depth = 0;
        char *in;
        int rc;

        for (i = op; i < n; i++) {
            if (s[i] == '(')
                depth++;
            else if (s[i] == ')' && --depth == 0) {
                cl = i;
                break;
            }
        }
        in = st_dup(s + op + 1, cl - (op + 1));
        if (!in)
            return -1;
        {
            StList parts;
            size_t pi;

            memset(&parts, 0, sizeof parts);
            rc = st_split_top(in, &parts);
            for (pi = 0; pi < parts.n && !rc; pi++)
                rc = st_push_expr(ex, parts.v[pi], 0);
            st_list_free(&parts);
        }
        free(in);
        if (rc)
            return -1;
    }
    if (dflt && !ex->n && (*val)[0] && st_list_push(ex, st_dup(*val, strlen(*val))))
        return -1;
    return 0;
}

static char *st_unescape(const char *s, size_t n)
{
    char *r = (char *)malloc(n + 1), *o = r;
    size_t i;

    if (!r)
        return NULL;
    for (i = 0; i < n; i++) {
        if (s[i] == '\\' && i + 1 < n) {
            i++;
            switch (s[i]) {
            case 'n': *o++ = '\n'; break;
            case 't': *o++ = '\t'; break;
            case 'r': *o++ = '\r'; break;
            case 'u':
                if (i + 4 < n) {
                    unsigned cp = 0;
                    int k, ok = 1;

                    for (k = 1; k <= 4; k++) {
                        char c = s[i + k];

                        cp <<= 4;
                        if (c >= '0' && c <= '9')
                            cp |= (unsigned)(c - '0');
                        else if (c >= 'a' && c <= 'f')
                            cp |= (unsigned)(c - 'a' + 10);
                        else if (c >= 'A' && c <= 'F')
                            cp |= (unsigned)(c - 'A' + 10);
                        else
                            ok = 0;
                    }
                    if (ok) {
                        o += utf8_encode(cp, o);
                        i += 4;
                        break;
                    }
                }
                *o++ = 'u';
                break;
            default: *o++ = s[i]; break;
            }
        } else {
            *o++ = s[i];
        }
    }
    *o = 0;
    return r;
}

/* p at an opening quote; returns the position after the closing quote. */
static const char *st_scan_str(const char *p, const char *end,
                               const char **s, size_t *n)
{
    p++;
    *s = p;
    while (p < end && *p != '"') {
        if (*p == '\\' && p + 1 < end)
            p++;
        p++;
    }
    *n = (size_t)(p - *s);
    return p < end ? p + 1 : p;
}

/* ---------- template ---------- */

static void st_key_free(StKey *k)
{
    size_t i;

    free(k->label);
    free(k->spoken);
    st_list_free(&k->cue);
    for (i = 0; i < k->nopt; i++) {
        free(k->opt[i].val);
        st_list_free(&k->opt[i].ex);
    }
    free(k->opt);
    free(k->rstr);
    free(k->rsel);
    st_list_free(&k->list);
}

static void st_keys_free(StKey *k, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++)
        st_key_free(&k[i]);
    free(k);
}

static int st_add_options(StKey *k, const char *str)
{
    StList parts;
    size_t i;
    int rc = 0;

    memset(&parts, 0, sizeof parts);
    if (st_split_top(str, &parts))
        return -1;
    for (i = 0; i < parts.n && !rc; i++) {
        StOpt *no = (StOpt *)realloc(k->opt, (k->nopt + 1) * sizeof *no);

        if (!no) {
            rc = -1;
            break;
        }
        k->opt = no;
        memset(&no[k->nopt], 0, sizeof *no);
        k->nopt++;
        rc = st_parse_item(parts.v[i], &no[k->nopt - 1].val,
                           &no[k->nopt - 1].ex, 1);
    }
    st_list_free(&parts);
    return rc;
}

/* "suma[suma dorita](cat doriti)": cuts the [ ] part out of the key text. */
static int st_take_spoken(char *t, char **spoken)
{
    char *o = strchr(t, '['), *par = strchr(t, '('), *c, *a, *b;

    if (!o || o == t || (par && par < o) || !(c = strchr(o, ']')))
        return 0;
    for (a = o + 1; a < c && (*a == ' ' || *a == '\t'); a++)
        ;
    for (b = c; b > a && (b[-1] == ' ' || b[-1] == '\t'); b--)
        ;
    if (a == b)
        return 0;
    *spoken = st_dup(a, (size_t)(b - a));
    if (!*spoken)
        return -1;
    memmove(o, c + 1, strlen(c + 1) + 1);
    return 0;
}

/* Tolerant reader: comments, trailing commas, missing commas, "1/0" values
 * and junk between the entries are accepted. */
static int st_parse_template(const char *json, StKey **keys, size_t *nkeys)
{
    const char *p = json, *end = json + strlen(json);
    StKey *ks = NULL;
    size_t n = 0;

    *keys = NULL;
    *nkeys = 0;
    while (p < end && *p != '{')
        p++;
    if (p >= end)
        return -1;
    p++;
    while (p < end) {
        const char *s, *q;
        size_t sl;
        char *ktxt;
        StKey *k, key;

        if (*p == '}')
            break;
        if (*p != '"') {
            p++;
            continue;
        }
        q = st_scan_str(p, end, &s, &sl);
        {
            const char *r = q;

            while (r < end && (*r == ' ' || *r == '\t' || *r == '\r' || *r == '\n'))
                r++;
            if (r >= end || *r != ':') {       /* a quoted string inside junk */
                p = q;
                continue;
            }
            p = r + 1;
        }
        ktxt = st_unescape(s, sl);
        if (!ktxt)
            goto fail;
        memset(&key, 0, sizeof key);
        if (st_take_spoken(ktxt, &key.spoken) ||
            st_parse_item(ktxt, &key.label, &key.cue, 0) ||
            /* without ( ) both names are what to listen for */
            (key.spoken && !key.cue.n &&
             (st_list_push(&key.cue, st_dup(key.label, strlen(key.label))) ||
              st_list_push(&key.cue, st_dup(key.spoken, strlen(key.spoken)))))) {
            free(ktxt);
            st_key_free(&key);
            goto fail;
        }
        free(ktxt);
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
            p++;
        key.type = ST_STRING;
        if (p < end && *p == '"') {
            char *v;

            p = st_scan_str(p, end, &s, &sl);
            v = st_unescape(s, sl);
            if (!v) {
                st_key_free(&key);
                goto fail;
            }
            if (v[0] == '@' && (key.dt = dt_type(v + 1, strlen(v + 1))) != 0) {
                key.type = ST_DATE;
            } else if (v[0] == '@') {          /* "@judet", "@oras|@judet" */
                const char *q2 = v;

                while (*q2 == '@') {
                    size_t n2 = strcspn(++q2, "|");
                    int person = 0;

                    key.names |= name_type(q2, n2, &person);
                    key.person = person ? person : key.person;
                    q2 += n2 + (q2[n2] == '|');
                }
                if (*q2)
                    key.names = 0;             /* something else in the list */
                if (key.names)
                    key.type = key.person ? ST_STRING : ST_NAME;
                else
                    key.person = 0;
            }
            if (v[0] && !key.names && !key.dt) {
                key.type = ST_ENUM;
                if (st_add_options(&key, v)) {
                    free(v);
                    st_key_free(&key);
                    goto fail;
                }
                if (!key.nopt)
                    key.type = ST_STRING;
            }
            free(v);
        } else if (p < end && *p == '[') {
            p++;
            key.type = ST_ARRAY;
            while (p < end && *p != ']') {
                if (*p == '"') {
                    char *v;
                    int rc;

                    p = st_scan_str(p, end, &s, &sl);
                    v = st_unescape(s, sl);
                    if (!v) {
                        st_key_free(&key);
                        goto fail;
                    }
                    rc = st_add_options(&key, v);
                    free(v);
                    if (rc) {
                        st_key_free(&key);
                        goto fail;
                    }
                } else {
                    p++;
                }
            }
            if (p < end)
                p++;
        } else {
            const char *b = p;

            while (p < end && *p != ' ' && *p != '\t' && *p != '\r' &&
                   *p != '\n' && *p != ',' && *p != '}' && *p != '<' && *p != '(')
                p++;
            sl = (size_t)(p - b);
            if ((sl == 1 && b[0] == '1') || memchr(b, '/', sl) ||
                (sl >= 4 && (word_equals(b, sl, "true") || word_equals(b, sl, "false"))))
                key.type = ST_BOOL;
            else
                key.type = ST_NUMBER;
        }
        k = (StKey *)realloc(ks, (n + 1) * sizeof *ks);
        if (!k) {
            st_key_free(&key);
            goto fail;
        }
        ks = k;
        ks[n++] = key;
    }
    *keys = ks;
    *nkeys = n;
    return 0;
fail:
    st_keys_free(ks, n);
    return -1;
}

/* ---------- values collected before ---------- */

static size_t st_fold_alnum(const char *s, size_t n, char *out, size_t cap);

typedef struct { int kind; char *str; double num; StList list; } StVal;
enum { SV_NONE, SV_STR, SV_NUM, SV_BOOL, SV_LIST };

/* Reads one JSON value at p; objects are skipped (SV_NONE). Returns the
 * position after it, NULL when it is broken or out of memory. */
static const char *st_read_val(const char *p, const char *end, StVal *v)
{
    const char *s;
    size_t n;

    memset(v, 0, sizeof *v);
    if (p >= end)
        return NULL;
    if (*p == '"') {
        p = st_scan_str(p, end, &s, &n);
        if (s + n >= end)
            return NULL;                          /* no closing quote */
        v->str = st_unescape(s, n);
        v->kind = SV_STR;
        return v->str ? p : NULL;
    }
    if (*p == '[' || *p == '{') {
        int depth = 0, list = *p == '[';

        while (p < end) {
            if (*p == '"') {
                p = st_scan_str(p, end, &s, &n);
                if (s + n >= end)
                    return NULL;
                if (list && depth == 1 && st_list_push(&v->list, st_unescape(s, n)))
                    return NULL;
                continue;
            }
            if (*p == '[' || *p == '{')
                depth++;
            else if ((*p == ']' || *p == '}') && --depth == 0) {
                v->kind = list && v->list.n ? SV_LIST : SV_NONE;
                return p + 1;
            }
            p++;
        }
        return NULL;
    }
    s = p;
    while (p < end && !strchr(",}] \t\r\n", *p))
        p++;
    n = (size_t)(p - s);
    if (!n)
        return NULL;
    if (word_equals(s, n, "true") || word_equals(s, n, "false")) {
        v->kind = SV_BOOL;
        v->num = lower(s[0]) == 't';
    } else if (!word_equals(s, n, "null")) {
        size_t i = 0;                             /* not strtod(): locale */
        double x = 0.0, f = 1.0;
        int neg = s[0] == '-', ex = 0, eneg = 0, dig = 0;

        for (i = (size_t)neg; i < n && is_digit_ch(s[i]); i++, dig = 1)
            x = x * 10.0 + (s[i] - '0');
        if (i < n && s[i] == '.')
            for (i++; i < n && is_digit_ch(s[i]); i++, dig = 1)
                x += (s[i] - '0') * (f /= 10.0);
        if (dig && i < n && (s[i] == 'e' || s[i] == 'E')) {
            i++;
            if (i < n && (s[i] == '+' || s[i] == '-'))
                eneg = s[i++] == '-';
            for (; i < n && is_digit_ch(s[i]); i++)
                ex = ex < 400 ? ex * 10 + (s[i] - '0') : ex;
            x *= pow(10.0, eneg ? -ex : ex);
        }
        if (!dig || i != n)
            return NULL;
        v->kind = SV_NUM;
        v->num = neg ? -x : x;
        v->str = st_dup(s, n);                    /* as it was written */
        if (!v->str)
            return NULL;
    }
    return p;
}

static void st_val_free(StVal *v)
{
    free(v->str);
    st_list_free(&v->list);
}

static int st_opt_index(const StKey *k, const char *v)
{
    char a[128], b[128];
    size_t i;

    if (!st_fold_alnum(v, strlen(v), a, sizeof a))
        return -1;
    for (i = 0; i < k->nopt; i++)
        if (strcmp(v, k->opt[i].val) == 0 ||
            (st_fold_alnum(k->opt[i].val, strlen(k->opt[i].val), b, sizeof b) &&
             strcmp(a, b) == 0))
            return (int)i;
    return -1;
}

/* Takes over a value when it is one the key can have. */
static void st_take_known(StKey *k, StVal *v)
{
    int i;
    size_t j;

    if (k->had)
        return;
    if (k->type == ST_BOOL) {
        int one = (v->kind == SV_BOOL || v->kind == SV_NUM) ? v->num == 1.0
                  : v->kind == SV_STR && (!strcmp(v->str, "1") || !strcmp(v->str, "true"));
        int zero = (v->kind == SV_BOOL || v->kind == SV_NUM) ? v->num == 0.0
                   : v->kind == SV_STR && (!strcmp(v->str, "0") || !strcmp(v->str, "false"));

        if (!one && !zero)
            return;
        k->rtype = 2;
        k->rbool = one;
    } else if (k->type == ST_NAME) {
        if (v->kind != SV_STR || !v->str[0])
            return;
        k->rstr = v->str;
        v->str = NULL;
        k->rtype = 0;
    } else if (k->type == ST_ENUM) {
        if ((v->kind != SV_STR && v->kind != SV_NUM) || (i = st_opt_index(k, v->str)) < 0)
            return;
        k->rstr = st_dup(k->opt[i].val, strlen(k->opt[i].val));
        k->rtype = 0;
        if (!k->rstr)
            return;
    } else if (k->type == ST_ARRAY) {
        int any = 0;

        k->rsel = (unsigned char *)calloc(k->nopt + 1, 1);
        if (!k->rsel)
            return;
        for (j = 0; v->kind == SV_LIST && j < v->list.n; j++)
            if ((i = st_opt_index(k, v->list.v[j])) >= 0)
                k->rsel[i] = 1, any = 1;
        if (v->kind == SV_STR && (i = st_opt_index(k, v->str)) >= 0)
            k->rsel[i] = 1, any = 1;
        if (!any) {
            free(k->rsel);
            k->rsel = NULL;
            return;
        }
        k->rtype = 3;
    } else if (k->type == ST_NUMBER && v->kind == SV_LIST) {
        k->list = v->list;                        /* PHRASE_STRUCT_NUM_ARRAY */
        memset(&v->list, 0, sizeof v->list);
        k->rtype = 5;
    } else if ((v->kind == SV_STR && v->str[0]) || v->kind == SV_NUM) {
        /* the number as it was written; a string key gets a string */
        k->rtype = v->kind == SV_NUM && k->type == ST_NUMBER ? 6 : 0;
        k->rstr = v->str;
        v->str = NULL;
    } else {
        return;
    }
    k->had = k->found = 1;
}

/* Fills the keys with the values of `known`, a JSON object: a former result
 * or any other. Keys the template does not have, empty values and what cannot
 * be read are ignored. Returns 1 when it names a key of the template, also
 * with an empty value: then a question has been asked already. */
static int st_read_known(const char *known, StKey *keys, size_t nk)
{
    const char *p, *end;
    int asked = 0;

    if (!known || !(p = strchr(known, '{')))
        return 0;
    end = known + strlen(known);
    p++;
    while (p < end && *p != '}') {
        const char *s;
        size_t n, k;
        char *name;
        StVal v;

        if (*p != '"') {
            p++;
            continue;
        }
        p = st_scan_str(p, end, &s, &n);
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
            p++;
        if (p >= end || *p != ':')
            break;
        for (p++; p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'); p++)
            ;
        name = st_unescape(s, n);
        if (!name)
            break;
        p = st_read_val(p, end, &v);
        for (k = 0; k < nk && p; k++)
            if (strcmp(keys[k].label, name) == 0) {
                asked = 1;
                st_take_known(&keys[k], &v);
                break;
            }
        free(name);
        st_val_free(&v);
        if (!p)
            break;
    }
    return asked;
}

/* ---------- document: tokens, window curves ---------- */

static void st_doc_free(StDoc *d)
{
    size_t i;

    if (!d)
        return;
    if (d->cv && d->have)
        for (i = 0; i < d->n * ST_MAXW; i++)
            if (d->have[i])
                curve_free(&d->cv[i]);
    free(d->cv);
    free(d->have);
    free(d->claim);
    free(d->nm);
    free(d->fz);
    free(d->t);
    free(d);
}

static StDoc *st_doc_new(const char *text, const char *lang)
{
    StDoc *d = (StDoc *)calloc(1, sizeof *d);
    const char *p, *end, *tok;
    size_t tl, n = 0;

    if (!d)
        return NULL;
    d->text = text;
    d->tlen = strlen(text);
    strncpy(d->lang, lang, sizeof d->lang - 1);
    d->L = lang_from_code(d->lang);
    end = text + d->tlen;
    for (p = text; next_token(&p, end, 0, &tok, &tl);)
        n++;
    d->t = (StTok *)calloc(n + 1, sizeof *d->t);
    d->cv = (Curve *)calloc(n * ST_MAXW + 1, sizeof *d->cv);
    d->have = (unsigned char *)calloc(n * ST_MAXW + 1, 1);
    d->claim = (unsigned char *)calloc(n + 1, 1);
    d->nm = (StName *)calloc(n + 1, sizeof *d->nm);
    if (!d->t || !d->cv || !d->have || !d->claim || !d->nm) {
        st_doc_free(d);
        return NULL;
    }
    for (p = text; next_token(&p, end, 0, &tok, &tl);) {
        d->t[d->n].off = (size_t)(tok - text);
        d->t[d->n].len = tl;
        d->n++;
    }
    {   /* proper names */
        NameTrk tr;
        size_t i, k;

        memset(&tr, 0, sizeof tr);
        for (i = 0; i < d->n; i++) {
            StName *m = &d->nm[i];

            tok = text + d->t[i].off;
            m->person = (unsigned char)(tr.person > 0);
            if (!name_here(d->L, &tr, text, tok, d->t[i].len, end, &m->h))
                continue;
            for (k = i; k < d->n && text + d->t[k].off < m->h.end; k++)
                d->nm[k].in = 1;
            m->len = (unsigned char)(k - i);
            i = k - 1;
        }
        st_regions(d);
        for (i = 1; i < d->n; i++)                /* "4 miron": 4000 ron, no name */
            if (st_mii_ron(d, i))
                memset(&d->nm[i], 0, sizeof d->nm[i]);
        for (i = 1; i + 1 < d->n; i++) {          /* "din gal ati" */
            char f[80], j[NAME_KEY];
            size_t o = 0, w;

            if (!st_tokfold(d, i - 1, f, sizeof f) ||
                !(in_list(NAME_PREP[d->L], f) || in_list(NAME_CITY_WORD, f) ||
                  in_list(NAME_REGION_WORD, f)) || (d->nm[i].in && d->nm[i].len > 1))
                continue;
            for (k = i; k < i + 3 && k < d->n; k++) {
                const NameEnt *e;
                size_t cnt;

                if ((k > i && !st_gap_plain(d, k - 1)) ||
                    !(w = lang_normalize(text + d->t[k].off, d->t[k].len, j + o, sizeof j - o, 1)) ||
                    o + w + 1 >= sizeof j)
                    break;
                o += w;
                j[o] = '\0';
                if (k == i || o < 6 || !(e = name_find(d->L, j, &cnt)) ||
                    strcmp(e->key, j) != 0 || !(e->type & (NAME_CITY | NAME_REGION)))
                    continue;
                memset(&d->nm[i], 0, (k - i + 1) * sizeof *d->nm);
                d->nm[i].h.e = e;
                d->nm[i].h.n = cnt;
                for (w = 0; w < cnt; w++)
                    d->nm[i].h.types |= e[w].type;
                d->nm[i].len = (unsigned char)(k - i + 1);
                for (w = i; w <= k; w++)
                    d->nm[w].in = 1;
                break;
            }
        }
        /* "aura olteanu": the surname tells that this Aura is a person */
        for (i = 0; i < d->n; i++) {
            StName *m = &d->nm[i];

            if (m->in || !(st_name_types(d, i) & NAME_FIRST) ||
                !((i + 1 < d->n && st_gap_plain(d, i) &&
                   ((st_name_types(d, i + 1) & NAME_LAST) ||
                    (!d->nm[i + 1].in && d->t[i + 1].len > 3 && !st_has_digit(d, i + 1) &&
                     !st_bw(d, i + 1) && (i == 0 || st_name_lead(d, i - 1))))) ||
                  (i > 0 && st_gap_plain(d, i - 1) && (st_name_types(d, i - 1) & NAME_LAST))))
                continue;
            tok = text + d->t[i].off;
            if (name_at(d->L, tok, end, &m->h) && m->h.words == 1)
                m->len = m->in = 1;
        }
    }
    return d;
}

/* phrase_structurize() judges negation itself (st_negated()): the similarity
 * must find "nu pot veni" for "pot veni", so its own negation is switched off. */
static void st_no_polarity(Curve *c)
{
    size_t i;

    if (c->flag)
        for (i = 0; i < c->n_ctrl; i++)
            c->flag[i] &= (unsigned char)~CURVE_FLAG_POLARITY;
}

/* Curve of the window of `len` tokens starting at token i, or NULL if empty. */
static Curve *st_win(StDoc *d, size_t i, size_t len)
{
    size_t k = i * ST_MAXW + (len - 1);

    if (!d->have[k]) {
        size_t a = d->t[i].off, b = d->t[i + len - 1].off + d->t[i + len - 1].len;
        char *tmp = st_dup(d->text + a, b - a);

        d->have[k] = 1;
        memset(&d->cv[k], 0, sizeof d->cv[k]);
        if (tmp) {
            phrase_to_polyline(tmp, &d->cv[k], d->lang, POLY_SKIP_STOPWORDS);
            st_no_polarity(&d->cv[k]);
            free(tmp);
        }
    }
    return d->cv[k].n_ctrl ? &d->cv[k] : NULL;
}

/* Folded token with everything but letters / digits removed. */
static size_t st_fold_alnum(const char *s, size_t n, char *out, size_t cap)
{
    char tmp[128];
    size_t r, i, o = 0;

    if (!cap)
        return 0;
    r = n < sizeof tmp ? lang_normalize(s, n, tmp, sizeof tmp, 1) : 0;
    if (!r) {
        for (i = 0; i < n && i < sizeof tmp - 1; i++)
            tmp[i] = lower(s[i]);
        r = i;
    }
    for (i = 0; i < r && o + 1 < cap; i++) {
        unsigned char c = (unsigned char)tmp[i];

        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c >= 0x80)
            out[o++] = (char)c;
        else if (c >= 'A' && c <= 'Z')
            out[o++] = (char)(c - 'A' + 'a');
    }
    out[o] = 0;
    return o;
}

static size_t st_tokfold(const StDoc *d, size_t i, char *out, size_t cap)
{
    return st_fold_alnum(d->text + d->t[i].off, d->t[i].len, out, cap);
}

static int st_gap_has(const StDoc *d, size_t a, const char *set)
{
    const char *p = d->text + d->t[a].off + d->t[a].len;
    const char *e = d->text + d->t[a + 1].off;

    for (; p < e; p++)
        if (*p && strchr(set, *p))
            return 1;
    return 0;
}

/* no clause boundary (. , ; : ! ? newline) between tokens a and a + 1 */
static int st_gap_clear(const StDoc *d, size_t a)
{
    return !st_gap_has(d, a, ".,;:!?\n\r");
}

/* no sentence end (. ! ? newline) between tokens a and a + 1 */
static int st_gap_sentence(const StDoc *d, size_t a)
{
    return !st_gap_has(d, a, ".!?\n\r");
}

/* only blanks, hyphens and apostrophes between tokens a and a + 1 */
static int st_gap_plain(const StDoc *d, size_t a)
{
    const char *p = d->text + d->t[a].off + d->t[a].len;
    const char *e = d->text + d->t[a + 1].off;

    for (; p < e; p++)
        if (!(*p == ' ' || *p == '\t' || *p == '-' || *p == '\'' ||
              (unsigned char)*p >= 0x80))
            return 0;
    return 1;
}

static int st_has_digit(const StDoc *d, size_t i)
{
    size_t k;

    for (k = 0; k < d->t[i].len; k++)
        if (d->text[d->t[i].off + k] >= '0' && d->text[d->t[i].off + k] <= '9')
            return 1;
    return 0;
}

static int st_upper_cp(unsigned cp)
{
    if (cp >= 'A' && cp <= 'Z')
        return 1;
    if (cp >= 0xC0 && cp <= 0xDE && cp != 0xD7)
        return 1;
    if ((cp >= 0x100 && cp <= 0x17F && !(cp & 1)) || cp == 0x218 || cp == 0x21A)
        return 1;
    return 0;
}

static int st_cap(const StDoc *d, size_t i)
{
    int l;
    unsigned cp = utf8_decode(d->text + d->t[i].off, d->t[i].len, &l);

    return st_upper_cp(cp);
}

static const BasicWord *st_bw(const StDoc *d, size_t i)
{
    if (st_has_digit(d, i))
        return NULL;
    return find_word_lang(d->L, d->text + d->t[i].off, d->t[i].len, NULL);
}

static int st_known(const StDoc *d, size_t i)
{
    if (st_has_digit(d, i))
        return 1;
    if (d->nm[i].in && (!d->nm[i].len || (d->nm[i].h.types & NAME_FIRST)))
        return 0;                             /* vasile: not a vessel */
    return st_bw(d, i) != NULL ||
           compound_number(d->L, d->text + d->t[i].off, d->t[i].len) > 0;
}

/* ---------- negation ---------- */

static int st_is_neg(const StDoc *d, size_t i)
{
    static const char *const NEG[L_COUNT][24] = {
        /* en */ { "no", "not", "never", "none", "nobody", "nothing", "cannot", "cant",
                   "wont", "dont", "doesnt", "didnt", "isnt", "arent", "wasnt", "werent",
                   "wouldnt", "couldnt", "shouldnt", "havent", "hasnt", NULL },
        /* ro */ { "nu", "nici", "nicio", "niciun", "niciodata", "n", "nam", "nai",
                   "nau", "nar", "fara", NULL },
        /* fr */ { "ne", "n", "pas", "jamais", "non", "aucun", "aucune", "ni", "sans", NULL },
        /* de */ { "nicht", "ohne", "kein", "keine", "keinen", "nie", "niemals", "nein", NULL },
        /* es */ { "no", "nunca", "ni", "ninguno", "ninguna", "nada", "sin", NULL },
        /* hu */ { "nem", "nincs", "ne", "soha", "sosem", NULL },
        /* sv */ { "inte", "aldrig", "ingen", "inget", "nej", "utan", NULL },
        /* tr */ { "degil", "yok", "hayir", "asla", NULL },
        /* nl */ { "niet", "geen", "nooit", "nee", "zonder", NULL },
        /* pt */ { "nao", "nunca", "nem", "nenhum", "nenhuma", "sem", NULL },
        /* ar */ { "\xD9\x84\xD8\xA7", "\xD9\x84\xD9\x8A\xD8\xB3", "\xD9\x84\xD9\x85",
                   "\xD9\x84\xD9\x86", NULL }
    };
    char f[64];
    size_t k;

    if (d->L == L_EN && d->t[i].len == 1 && lower(d->text[d->t[i].off]) == 't' &&
        d->t[i].off > 0 &&
        (d->text[d->t[i].off - 1] == '\'' ||
         (d->t[i].off >= 3 && memcmp(d->text + d->t[i].off - 3, "\xE2\x80\x99", 3) == 0)))
        return 1;                                    /* can't, don't, isn't */
    if (!st_tokfold(d, i, f, sizeof f))
        return 0;
    if (d->L == L_TR && (in_list(NEG_VERB[L_TR], f) ||
                         tr_word_negated(f, d->text + d->t[i].off + d->t[i].len)))
        return 1;                                    /* gelmiyorum */
    for (k = 0; NEG[d->L][k]; k++)
        if (strcmp(f, NEG[d->L][k]) == 0)
            return 1;
    return 0;
}

/* Is the window [start, start + len) negated ("nu pot veni", "I can't come",
 * "I do not like")? Looks at the window and at up to 3 tokens before it, not
 * crossing a comma or other clause boundary. */
static int st_negated(const StDoc *d, size_t start, size_t len)
{
    size_t j = start, k;

    if (d->L == L_TR) {                    /* the negation follows: "gelmek
                                              istemiyorum", "mutlu degilim" */
        size_t after = 5;                  /* as far as the verb, which ends
                                              the clause */
        for (j = start; j < start + len + after && j < d->n; j++) {
            const BasicWord *bw;

            if (j >= start + len && !st_gap_clear(d, j - 1))
                break;
            if (st_is_neg(d, j))
                return 1;
            bw = find_word_lang(L_TR, d->text + d->t[j].off, d->t[j].len, NULL);
            if (bw && (bw->part_of_speach & BASIC_WORD_VERB) &&
                !(bw->part_of_speach & BASIC_WORD_NOUN)) {
                if (j >= start + len)
                    break;
                after = 2;
            }
        }
        return 0;
    }
    for (k = 0; k < 3 && j > 0; k++) {
        if (!st_gap_clear(d, j - 1))
            break;
        j--;
        if (st_is_neg(d, j))
            return 1;
    }
    for (j = start; j < start + len && j < d->n; j++)
        if (st_is_neg(d, j))
            return 1;
    return 0;
}

static int st_expr_has_neg(const StDoc *d, const char *expr)
{
    StDoc *e = st_doc_new(expr, d->lang);
    size_t i;
    int r = 0;

    if (!e)
        return 0;
    for (i = 0; i < e->n && !r; i++)
        r = st_is_neg(e, i);
    st_doc_free(e);
    return r;
}

/* ---------- matching an expression against the text ---------- */

static const char *st_expr_lang(const StDoc *d, const char *e)
{
    const char *dl;

    if (phrase_words_exists(e, d->lang) >= 0.5)
        return d->lang;
    dl = phrase_detect_language(e);
    if (phrase_words_exists(e, dl) >= 0.5)
        return dl;
    return d->lang;
}

static size_t st_count_tokens(const char *s)
{
    const char *p = s, *end = s + strlen(s), *tok;
    size_t tl, n = 0;

    while (next_token(&p, end, 0, &tok, &tl))
        n++;
    return n;
}

/* Best window of the text for the expression: the highest similarity, and
 * among (nearly) equal ones the shortest. */
static StHit st_find(StDoc *d, const char *expr)
{
    StHit best;
    Curve pat;
    size_t et, lo, hi, i, len;

    memset(&best, 0, sizeof best);
    memset(&pat, 0, sizeof pat);
    et = st_count_tokens(expr);
    if (!et || !d->n)
        return best;
    if (phrase_to_polyline(expr, &pat, st_expr_lang(d, expr), POLY_SKIP_STOPWORDS) <= 0) {
        curve_free(&pat);
        return best;
    }
    st_no_polarity(&pat);
    lo = et > 1 ? et - 1 : 1;
    hi = et + 2;
    if (hi > ST_MAXW)
        hi = ST_MAXW;
    if (lo > hi)
        lo = hi;
    for (i = 0; i < d->n; i++) {
        for (len = lo; len <= hi && i + len <= d->n; len++) {
            Curve *w = st_win(d, i, len);
            double sc;

            if (!w)
                continue;
            sc = polyline_similarity(&pat, w);
            if (!best.ok || sc > best.score + 0.01 ||
                (sc >= best.score - 0.01 && len < best.len)) {
                best.ok = 1;
                best.score = sc > best.score ? sc : best.score;
                best.start = i;
                best.len = len;
            }
        }
    }
    curve_free(&pat);
    return best;
}

/* Spelling similarity of the literal value to 1..3 consecutive tokens joined
 * ("bucur esti" ~ "Bucuresti"): speech recognition errors. */
static double st_lev_ratio(const char *a, size_t la, const char *b, size_t lb)
{
    unsigned short row[130];
    size_t i, j;

    if (!la || !lb || la > 64 || lb > 64)
        return 0.0;
    for (j = 0; j <= lb; j++)
        row[j] = (unsigned short)j;
    for (i = 1; i <= la; i++) {
        unsigned short diag = row[0];

        row[0] = (unsigned short)i;
        for (j = 1; j <= lb; j++) {
            unsigned short up = row[j];
            unsigned short c = (unsigned short)(diag + (a[i - 1] != b[j - 1]));

            if ((unsigned short)(row[j] + 1) < c)
                c = (unsigned short)(row[j] + 1);
            if ((unsigned short)(row[j - 1] + 1) < c)
                c = (unsigned short)(row[j - 1] + 1);
            diag = up;
            row[j] = c;
        }
    }
    return 1.0 - (double)row[lb] / (double)(la > lb ? la : lb);
}

static StHit st_find_lit(StDoc *d, const char *val)
{
    StHit best;
    char fv[64], cat[128];
    size_t lv = st_fold_alnum(val, strlen(val), fv, sizeof fv), i, k;

    memset(&best, 0, sizeof best);
    if (lv < 4)
        return best;
    for (i = 0; i < d->n; i++) {
        size_t cl = 0;

        for (k = 1; k <= 3 && i + k <= d->n; k++) {
            char f[64];
            size_t fl = st_tokfold(d, i + k - 1, f, sizeof f);
            double r;

            if (cl + fl >= sizeof cat)
                break;
            memcpy(cat + cl, f, fl);
            cl += fl;
            r = st_lev_ratio(cat, cl, fv, lv);
            if (r > best.score + 1e-9 || (!best.ok && r > 0)) {
                best.ok = 1;
                best.score = r;
                best.start = i;
                best.len = k;
            }
        }
    }
    return best;
}

/* Best hit among the expressions of an option (and its literal spelling). */
static int st_is_ad(char c);

/* ">=4000", ">4000", "<1600", "1600-3999": 1 and the limits, else 0 */
static int st_range(const char *e, double *lo, double *hi)
{
    double v[2] = { 0, 0 };
    int n = 0, op = 0, eq = 0;
    const char *p = e;

    while (*p == ' ')
        p++;
    if (*p == '<' || *p == '>') {
        op = *p++;
        if (*p == '=') {
            eq = 1;
            p++;
        }
    }
    for (; n < 2; n++) {
        double f = 1.0;
        int dig = 0;

        while (*p == ' ')
            p++;
        for (; st_is_ad(*p); p++, dig = 1)
            v[n] = v[n] * 10 + (*p - '0');
        if (*p == '.')
            for (p++; st_is_ad(*p); p++)
                v[n] += (*p - '0') * (f /= 10);
        if (!dig)
            return 0;
        while (*p == ' ')
            p++;
        if (op || *p != '-')
            break;
        p++;
    }
    if (*p || (!op && n != 1))
        return 0;
    if (op) {
        *lo = op == '>' ? v[0] + (eq ? 0.0 : 1e-6) : -1e300;
        *hi = op == '<' ? v[0] - (eq ? 0.0 : 1e-6) : 1e300;
    } else {
        *lo = v[0];
        *hi = v[1];
    }
    return 1;
}

/* An expression of the option is itself negative: "nu am internet" */
static int st_opt_neg(const StDoc *d, const StOpt *o)
{
    size_t i;

    for (i = 0; i < o->ex.n; i++)
        if (st_expr_has_neg(d, o->ex.v[i]))
            return 1;
    return 0;
}

/* "nu merge internetul": what is negated is that it works; the internet is what
 * the caller talks about. Not so in "nu vreau internet". */
static int st_out_of_order(const StDoc *d, const StHit *h)
{
    static const char *const RUN[] = { "operate", "work", "function", "go", "run", "start",
                                       "load", NULL };
    size_t j = h->start < 3 ? 0 : h->start - 3, e = h->start + h->len + 3;
    int neg = 0;

    for (; j < e && j < d->n; j++) {
        const BasicWord *bw = st_bw(d, j);

        if (neg && j > 0 && !st_gap_clear(d, j - 1))
            neg = 0;
        if (st_is_neg(d, j))
            neg = 3;
        else if (neg && bw && in_list(RUN, bw->word))
            return 1;
        else if (neg)
            neg--;
    }
    return 0;
}

static StHit st_find_opt(StDoc *d, const StOpt *o)
{
    StHit best, h;
    size_t i, ranges = 0;

    memset(&best, 0, sizeof best);
    for (i = 0; i < o->ex.n; i++) {
        double lo, hi;

        if (st_range(o->ex.v[i], &lo, &hi)) {
            ranges++;
            continue;
        }
        h = st_find(d, o->ex.v[i]);
        if (h.ok && st_expr_has_neg(d, o->ex.v[i]) && !st_negated(d, h.start, h.len))
            continue;                             /* "nu am venit" / "am venit" */
        if (h.ok && (!best.ok || h.score > best.score))
            best = h;
    }
    if (ranges && ranges == o->ex.n)
        return best;                              /* only a number selects it */
    h = st_find_lit(d, o->val);
    if (h.ok && h.score >= PHRASE_STRUCT_SPELLING &&
        (!best.ok || h.score > best.score))
        best = h;
    if (best.ok && best.score < PHRASE_STRUCT_THRESHOLD)
        best.ok = 0;
    return best;
}

/* Where the key is "asked": best window over the expressions of the key's
 * ( ) part and its name. */
static StHit st_find_cue(StDoc *d, const StKey *k, int with_label)
{
    StHit best, h;
    size_t i;

    memset(&best, 0, sizeof best);
    for (i = 0; i < k->cue.n; i++) {
        h = st_find(d, k->cue.v[i]);
        if (h.ok && (!best.ok || h.score > best.score))
            best = h;
    }
    if (with_label && k->label[0]) {
        h = st_find(d, k->label);
        if (h.ok && (!best.ok || h.score > best.score))
            best = h;
    }
    if (best.ok && best.score < PHRASE_STRUCT_CUE_THRESHOLD)
        best.ok = 0;
    return best;
}

/* ---------- words already used by another key ---------- */

static void st_claim(StCtx *c, StDoc *d, size_t start, size_t len)
{
    size_t i;
    char f[80];

    for (i = start; i < start + len && i < d->n; i++) {
        d->claim[i] = 1;
        if (st_tokfold(d, i, f, sizeof f)) {
            sb_add(&c->words, f);
            sb_add(&c->words, " ");
        }
    }
}

static int st_tok_claimed(const StCtx *c, const StDoc *d, size_t i)
{
    char f[80], k[84];

    if (d->claim[i])
        return 1;
    if (!c->words.p || !st_tokfold(d, i, f, sizeof f))
        return 0;
    snprintf(k, sizeof k, " %s ", f);
    return strstr(c->words.p, k) != NULL;
}

/* ---------- numbers ---------- */

enum { NW_NONE, NW_UNIT, NW_HUNDRED, NW_BIG, NW_ONE, NW_CONN };

static const struct { const char *w; int k; double v; } ST_NW[] = {
    {"suta", NW_HUNDRED, 100}, {"sute", NW_HUNDRED, 100},
    {"hundred", NW_HUNDRED, 100}, {"hundreds", NW_HUNDRED, 100},
    {"hundert", NW_HUNDRED, 100}, {"cien", NW_HUNDRED, 100},
    {"ciento", NW_HUNDRED, 100}, {"cem", NW_HUNDRED, 100},
    {"cento", NW_HUNDRED, 100},
    {"mie", NW_BIG, 1e3}, {"mii", NW_BIG, 1e3}, {"mil", NW_BIG, 1e3},
    {"mille", NW_BIG, 1e3}, {"tausend", NW_BIG, 1e3},
    {"thousand", NW_BIG, 1e3}, {"thousands", NW_BIG, 1e3},
    {"milion", NW_BIG, 1e6}, {"milioane", NW_BIG, 1e6},
    {"million", NW_BIG, 1e6}, {"millions", NW_BIG, 1e6},
    {"millon", NW_BIG, 1e6}, {"millones", NW_BIG, 1e6},
    {"milhao", NW_BIG, 1e6}, {"milhoes", NW_BIG, 1e6},
    {"millionen", NW_BIG, 1e6},
    {"miliard", NW_BIG, 1e9}, {"miliarde", NW_BIG, 1e9},
    {"billion", NW_BIG, 1e9}, {"billions", NW_BIG, 1e9},
    {"milliard", NW_BIG, 1e9}, {"milliarde", NW_BIG, 1e9},
    {"o", NW_ONE, 1}, {"un", NW_ONE, 1}, {"una", NW_ONE, 1}, {"a", NW_ONE, 1},
    {"an", NW_ONE, 1}, {"une", NW_ONE, 1}, {"ein", NW_ONE, 1},
    {"eine", NW_ONE, 1}, {"um", NW_ONE, 1}, {"uma", NW_ONE, 1},
    {"si", NW_CONN, 0}, {"and", NW_CONN, 0}, {"et", NW_CONN, 0},
    {"y", NW_CONN, 0}, {"e", NW_CONN, 0}, {"und", NW_CONN, 0},
    {"de", NW_CONN, 0}
};

static int st_fz_push(StDoc *d, size_t *cap, const char *word, int k, double v)
{
    StFz *z;
    char f[48];

    if (!word || !st_fold_alnum(word, strlen(word), f, sizeof f) || strlen(f) < 4)
        return 0;
    if (d->nfz == *cap) {
        size_t nc = *cap ? *cap * 2 : 128;

        z = (StFz *)realloc(d->fz, nc * sizeof *z);
        if (!z)
            return -1;
        d->fz = z;
        *cap = nc;
    }
    z = &d->fz[d->nfz++];
    strcpy(z->w, f);
    z->k = k;
    z->v = v;
    return 0;
}

/* The numeral spellings (of the text's language) that a misspelled word is
 * compared with: units, tens, hundred, thousand, million, ... */
static void st_fuzzy_init(StDoc *d)
{
    size_t cap = 0, i;

    d->fuzzy = 1;
    for (i = 0; i < sizeof ST_NW / sizeof *ST_NW; i++)
        if (ST_NW[i].k == NW_HUNDRED || ST_NW[i].k == NW_BIG)
            st_fz_push(d, &cap, ST_NW[i].w, ST_NW[i].k, ST_NW[i].v);
    for (i = 0; i < ENGLISH_WORD_COUNT; i++) {
        const BasicWord *bw = &english_words[i];
        int v = numeral_value(bw);

        if (v >= 0)
            st_fz_push(d, &cap, lang_word(bw, d->L), v == 100 ? NW_HUNDRED : NW_UNIT, v);
        else if (strcmp(bw->word, "thousand") == 0)
            st_fz_push(d, &cap, lang_word(bw, d->L), NW_BIG, 1e3);
        else if (strcmp(bw->word, "million") == 0)
            st_fz_push(d, &cap, lang_word(bw, d->L), NW_BIG, 1e6);
        else if (strcmp(bw->word, "billion") == 0)
            st_fz_push(d, &cap, lang_word(bw, d->L), NW_BIG, 1e9);
    }
}

/* "patru mii ron", heard as "patru mironi" */
static int st_mii_ron(const StDoc *d, size_t i)
{
    char f[64];

    return d->L == L_RO && i > 0 && i < d->n && st_tokfold(d, i, f, sizeof f) &&
           strncmp(f, "miron", 5) == 0 && strlen(f) <= 6 &&
           (st_has_digit(d, i - 1) || numeral_value(st_bw(d, i - 1)) > 0);
}

/* Swedish "tjugotva", Dutch "eenentwintig": 21 .. 99 in one word; 0 = no */
static int st_tens_word(Lang L, const char *f)
{
    static const char *const SV[8] = { "tjugo", "trettio", "fyrtio", "femtio", "sextio",
                                       "sjuttio", "attio", "nittio" };
    static const char *const SU[9] = { "ett", "tva", "tre", "fyra", "fem", "sex", "sju",
                                       "atta", "nio" };
    static const char *const NL[8] = { "twintig", "dertig", "veertig", "vijftig", "zestig",
                                       "zeventig", "tachtig", "negentig" };
    static const char *const NU[9] = { "een", "twee", "drie", "vier", "vijf", "zes", "zeven",
                                       "acht", "negen" };
    size_t n = strlen(f), t, u;

    if (L != L_SV && L != L_NL)
        return 0;
    for (t = 0; t < 8; t++)
        for (u = 0; u < 9; u++) {
            char b[32];

            if (L == L_SV)
                snprintf(b, sizeof b, "%s%s", SV[t], SU[u]);
            else
                snprintf(b, sizeof b, "%sen%s", NU[u], NL[t]);
            if (strlen(b) == n && strcmp(b, f) == 0)
                return (int)((t + 2) * 10 + u + 1);
        }
    return 0;
}

static int st_numword(const StDoc *d, size_t i, double *val)
{
    char f[64];
    const BasicWord *bw;
    size_t k;
    int v;

    if (st_has_digit(d, i) || !st_tokfold(d, i, f, sizeof f))
        return NW_NONE;
    if (st_mii_ron(d, i)) {
        *val = 1000;
        return NW_BIG;
    }
    for (k = 0; k < sizeof ST_NW / sizeof *ST_NW; k++)
        if (strcmp(f, ST_NW[k].w) == 0) {
            *val = ST_NW[k].v;
            return ST_NW[k].k;
        }
    if (d->L == L_RO && i > 0 && strcmp(f, "doua") == 0 && st_word_is(d, i - 1, "a"))
        return NW_NONE;                              /* "a doua": second */
    v = st_tens_word(d->L, f);
    if (d->L == L_PT && strcmp(f, "duas") == 0)
        v = 2;
    if (v > 0) {
        *val = v;
        return NW_UNIT;
    }
    bw = st_bw(d, i);
    v = numeral_value(bw);
    if (v >= 0) {
        *val = v;
        return v == 100 ? NW_HUNDRED : NW_UNIT;
    }
    if (bw && (strcmp(bw->word, "thousand") == 0 || strcmp(bw->word, "million") == 0 ||
               strcmp(bw->word, "billion") == 0)) {
        *val = strcmp(bw->word, "thousand") == 0 ? 1e3 :
               strcmp(bw->word, "million") == 0 ? 1e6 : 1e9;
        return NW_BIG;
    }
    v = compound_number(d->L, d->text + d->t[i].off, d->t[i].len);
    if (v > 0) {
        *val = v;
        return NW_UNIT;
    }
    if (d->fuzzy && d->fz && strlen(f) >= 4) {      /* "zeci", "milllione" */
        double best = 0;
        size_t bi = 0;
        int known = bw != NULL;

        for (k = 0; k < d->nfz; k++) {
            double r = st_lev_ratio(f, strlen(f), d->fz[k].w, strlen(d->fz[k].w));

            if (r > best) {
                best = r;
                bi = k;
            }
        }
        if (best >= (known ? 0.80 : 0.66)) {
            *val = d->fz[bi].v;
            return d->fz[bi].k;
        }
    }
    return NW_NONE;
}

static int st_nums_push(StNums *l, double v, size_t t0, size_t t1, int text)
{
    if (l->n == l->cap) {
        size_t nc = l->cap ? l->cap * 2 : 8;
        StNum *na = (StNum *)realloc(l->a, nc * sizeof *na);

        if (!na)
            return -1;
        l->a = na;
        l->cap = nc;
    }
    l->a[l->n].v = v;
    l->a[l->n].t0 = t0;
    l->a[l->n].t1 = t1;
    l->a[l->n].text = text;
    l->a[l->n].mul = 1;
    l->n++;
    return 0;
}

static int st_is_ad(char c)
{
    return c >= '0' && c <= '9';
}

static int st_alnum_byte(unsigned char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
           (c >= 'A' && c <= 'Z') || c >= 0x80;
}

/* index of the first token that ends after the byte offset */
static size_t st_tok_at(const StDoc *d, size_t off)
{
    size_t i;

    for (i = 0; i < d->n; i++)
        if (d->t[i].off + d->t[i].len > off)
            return i;
    return d->n;
}

static size_t st_word_is(const StDoc *d, size_t i, const char *w)
{
    return d->L == L_RO && i < d->n && d->t[i].len == strlen(w) &&
           word_equals(d->text + d->t[i].off, d->t[i].len, w);
}

/* "mii", "milioane"; "mi" too when "de" follows ("o mi de lei") */
static int st_big(const StDoc *d, size_t i, double *mv)
{
    if ((st_word_is(d, i, "mi") && st_word_is(d, i + 1, "de")) || st_mii_ron(d, i)) {
        *mv = 1000;
        return 1;
    }
    if (i < d->n && st_numword(d, i, mv) == NW_BIG)
        return 1;
    if (st_word_is(d, i, "milioni") || st_word_is(d, i, "miloane") || st_word_is(d, i, "milione")) {
        *mv = 1e6;
        return 1;
    }
    *mv = 0;
    return 0;
}

/* 12345, 12 345, 12.345, 1,234.5, 2,5, 10k, 10 mii, 5 milioane */
static void st_scan_digits(const StDoc *d, StNums *out, unsigned char *used,
                           int listmode)
{
    const char *s = d->text;
    size_t n = d->tlen, i = 0;

    while (i < n) {
        size_t j, first;
        double val = 0;
        int txt = 0;
        size_t t0, t1;

        if (!st_is_ad(s[i]) || (i && st_alnum_byte((unsigned char)s[i - 1]))) {
            i++;
            continue;
        }
        j = i;
        while (j < n && st_is_ad(s[j])) {
            val = val * 10 + (s[j] - '0');
            j++;
        }
        first = j - i;
        if (first <= 3 && !(first == 1 && s[i] == '0')) {
            for (;;) {
                size_t sl = 0;

                if (j < n && (s[j] == '.' || s[j] == ',' || s[j] == ' '))
                    sl = 1;
                else if (j + 1 < n && (unsigned char)s[j] == 0xC2 &&
                         (unsigned char)s[j + 1] == 0xA0)
                    sl = 2;
                if (!sl || j + sl + 3 > n || !st_is_ad(s[j + sl]) ||
                    !st_is_ad(s[j + sl + 1]) || !st_is_ad(s[j + sl + 2]) ||
                    (j + sl + 3 < n && st_is_ad(s[j + sl + 3])))
                    break;
                val = val * 1000 + (s[j + sl] - '0') * 100 +
                      (s[j + sl + 1] - '0') * 10 + (s[j + sl + 2] - '0');
                j += sl + 3;
            }
        }
        if (j + 1 < n && (s[j] == '.' || (!listmode && s[j] == ',')) && st_is_ad(s[j + 1]) &&
            !(first > 1 && s[i] == '0')) {           /* "0722.123.456" */
            double f = 0, sc = 0.1;

            j++;
            while (j < n && st_is_ad(s[j])) {
                f += (s[j] - '0') * sc;
                sc /= 10;
                j++;
            }
            val += f;
        }
        if (j < n && (s[j] == 'k' || s[j] == 'K') &&
            (j + 1 == n || !st_alnum_byte((unsigned char)s[j + 1]))) {
            val *= 1000;
            j++;
            txt = 1;
        } else if (j < n && st_alnum_byte((unsigned char)s[j])) {
            i = j;                                   /* 3pm, 21st, 5m ... */
            continue;
        }
        t0 = st_tok_at(d, i);
        t1 = st_tok_at(d, j - 1);
        if (t0 >= d->n) {
            i = j;
            continue;
        }
        if (t1 >= d->n)
            t1 = d->n - 1;
        {   /* "10 mii", "5 milioane", "2 million" */
            size_t m = t1 + 1;
            double mv = 0;

            if (m < d->n && d->t[m].off >= j && d->t[m].off - j <= 2) {
                size_t de = st_word_is(d, m, "de");       /* "35 de mii" */

                if (st_big(d, m + de, &mv)) {
                    val *= mv;
                    t1 = m + de;
                    txt = 1;
                }
            }
            if (val < 1e15) {                        /* else: noise */
                st_nums_push(out, val, t0, t1, txt);
                if (mv > 0 && out->n)
                    out->a[out->n - 1].mul = mv;
                if (mv > 0 && out->n > 1 && val >= 2 * mv) {   /* "3-4 mii" */
                    StNum *b = &out->a[out->n - 2];
                    size_t g = d->t[b->t1].off + d->t[b->t1].len;

                    if (b->mul == 1 && b->v < val / mv && b->t1 + 1 == t0 &&
                        g < n && s[g] == '-') {
                        b->v *= mv;
                        b->text = 1;
                    }
                }
            }
        }
        {
            size_t t;

            for (t = t0; t <= t1; t++)
                used[t] = 1;
        }
        i = j;
    }
}

/* "one", not an article: "twenty one", not "douazeci si un sfert" */
static int st_one_word(const StDoc *d, size_t i)
{
    static const char *const ONE[] = { "one", "unu", "un", "una", "uno", "une", "um", "uma",
                                       "bir", "egy", "ett", "een", NULL };
    static const char *const QUARTER[] = { "sfert", "quart", "cuarto", "quarto", NULL };
    char f[64];

    return st_tokfold(d, i, f, sizeof f) && in_list(ONE, f) &&
           !(i + 1 < d->n && st_tokfold(d, i + 1, f, sizeof f) && in_list(QUARTER, f));
}

/* A run of written-out numeral words starting at token i. Returns the number
 * of tokens it covers, 0 if there is no number. */
static size_t st_numrun(const StDoc *d, size_t i, StNums *out, unsigned char *used,
                        int listmode)
{
    double total = 0, cur = 0, v, v2;
    size_t j, last = i;
    int have = 0, k, k2;

    for (j = i; j < d->n; j++) {
        if (j > i && !st_gap_clear(d, j - 1))
            break;
        if (used[j])
            break;
        k = st_numword(d, j, &v);
        if (have && k != NW_BIG && st_word_is(d, j, "de") && st_big(d, j + 1, &v2) &&
            st_gap_clear(d, j)) {
            j++;                                  /* "douazeci de mii" */
            k = NW_BIG;
            v = v2;
        } else if (k != NW_BIG && st_big(d, j, &v2)) {
            k = NW_BIG;
            v = v2;
        }
        if (k == NW_UNIT) {
            double low = fmod(cur, 100.0);

            if (listmode && v == 0) {             /* "zero sapte doi doi": digits */
                if (!have) {
                    have = 1;
                    last = j;
                }
                break;
            }
            if (!(cur == 0 || low == 0 || (low >= (d->L == L_TR ? 10 : 20) && fmod(low, 10.0) == 0 && v < 10)))
                break;
            cur += v;
            have = 1;
            last = j;
        } else if (k == NW_HUNDRED) {
            if (cur <= 0 || cur >= 100)
                break;
            cur *= 100;
            have = 1;
            last = j;
        } else if (k == NW_BIG) {
            if (cur <= 0)
                break;
            total += cur * v;
            cur = 0;
            have = 1;
            last = j;
        } else if (k == NW_ONE && cur > 0 && st_one_word(d, j) && fmod(cur, 10.0) == 0 &&
                   fmod(cur, 100.0) >= (d->L == L_TR ? 10 : 20)) {
            cur += 1;                             /* "twenty one", "on bir" */
            last = j;
        } else if (k == NW_ONE) {
            if (cur != 0 || j + 1 >= d->n || !st_gap_clear(d, j))
                break;
            k2 = st_numword(d, j + 1, &v2);
            if (k2 != NW_HUNDRED && k2 != NW_BIG && !st_big(d, j + 1, &v2))
                break;
            cur = 1;
        } else if (k == NW_CONN) {
            if (j == i || j + 1 >= d->n || !st_gap_clear(d, j))
                break;
            k2 = st_numword(d, j + 1, &v2);
            if (k2 != NW_UNIT && k2 != NW_HUNDRED && k2 != NW_BIG && k2 != NW_ONE)
                break;
        } else {
            break;
        }
    }
    if (!have)
        return 0;
    st_nums_push(out, total + cur, i, last, 1);
    for (j = i; j <= last; j++)
        used[j] = 1;
    return last - i + 1;
}

static int st_find_numbers(const StDoc *d, StNums *out, int listmode)
{
    unsigned char *used = (unsigned char *)calloc(d->n + 1, 1);
    size_t i, a, b;

    if (!used)
        return -1;
    memset(out, 0, sizeof *out);
    st_scan_digits(d, out, used, listmode);
    for (i = 0; i < d->n;) {
        size_t c = used[i] ? 0 : st_numrun(d, i, out, used, listmode);

        i += c ? c : 1;
    }
    for (a = 1; a < out->n; a++) {                 /* order of appearance */
        StNum x = out->a[a];

        for (b = a; b > 0 && out->a[b - 1].t0 > x.t0; b--)
            out->a[b] = out->a[b - 1];
        out->a[b] = x;
    }
    for (a = 0; d->L == L_RO && a + 1 < out->n; a++) {     /* "intre sapte si opt mii" */
        StNum *x = &out->a[a], *y = &out->a[a + 1];

        if (x->t0 > 0 && (st_word_is(d, x->t0 - 1, "intre") || st_word_is(d, x->t0 - 1, "\xC3\xAEntre")) &&
            y->t0 == x->t1 + 2 && x->v < 1000 && y->v >= 1000 && y->v <= 999000 &&
            fmod(y->v, 1000.0) == 0 && x->v < y->v / 1000) {
            x->v *= 1000;
            x->text = 1;
        }
    }
    free(used);
    return 0;
}

static const char *const ST_MONEY[] = { "lei", "leu", "ron", "roni", "euro", "eur", "dolari",
    "usd", "dollars", "pounds", "gbp", "forint", "ft", "kronor", "kr", "lira", "tl", "francs",
    "pesos", "reais", "\xD8\xAC\xD9\x86\xD9\x8A\xD9\x87", "\xD8\xB1\xD9\x8A\xD8\xA7\xD9\x84", NULL };

/* 2 = an amount of money, 0 = the number of something else ("sector 5",
 * "strada ... numarul 39", "5 ani"), 1 = cannot be told. */
static int st_num_kind(const StDoc *d, const StNum *x)
{
    static const char *const BEFORE[] = { "sector", "sectorul", "sectoru", "numarul", "numar",
        "nr", "strada", "bloc", "blocul", "bl", "scara", "etaj", "etajul", "apartament",
        "apartamentul", "ap", "kilometrul", "clasa", "number", "floor", "street", "room",
        "apartment", "nummer", "numero", "etage", "rue", "piso", "calle", "szam", "nummer",
        "huisnummer", "andar", NULL };
    static const char *const AFTER[] = { "ani", "an", "luni", "luna", "zile", "zi", "saptamani",
        "ore", "minute", "copii", "persoane", "years", "year", "months", "month", "days", "day",
        "weeks", "hours", "minutes", "children", "people", "jahre", "monate", "tage", "ans",
        "mois", "jours", "anos", "meses", "dias", "ev", "honap", "nap", "ar", "manader", "dagar",
        "yil", "ay", "gun", "jaar", "maanden", "dagen", "kinder", "mbps", "ian", "ianuarie",
        "februarie", "martie", "aprilie", "mai", "iunie", "iulie", "august", "septembrie",
        "octombrie", "noiembrie", "decembrie", NULL };
    char f[80];
    size_t a = x->t1 + 1;

    if (x->v >= 1e12)                             /* a personal code, an account */
        return 0;
    a += st_word_is(d, a, "de");
    if (a < d->n && st_tokfold(d, a, f, sizeof f)) {
        if (in_list(ST_MONEY, f))
            return 2;
        if (in_list(AFTER, f) && x->v < 200)      /* "1600 de ani": misheard */
            return 0;
        if (x->v < 20 && x->t1 + 1 == a && !is_function_text(f) && !in_list(FN_LANG[d->L], f)) {
            const BasicWord *bw = st_bw(d, a);    /* "trei credite" */

            if (bw && (bw->part_of_speach & BASIC_WORD_NOUN) && st_word_quality(d, a) == 2 &&
                !(bw->part_of_speach & BASIC_WORD_VERB) && !entry_is_stopword(bw) &&
                numeral_value(bw) < 0 && !d->nm[a].in && !st_region_word(d, a))
                return 0;
        }
    }
    if (x->t0 > 0 && st_tokfold(d, x->t0 - 1, f, sizeof f) && in_list(BEFORE, f))
        return 0;
    return 1;
}

/* 1 when the key asks for money: "suma", "credit(cat doriti)" */
static int st_key_money(const StKey *k)
{
    static const char *const W[] = { "sum", "lei", "credit", "bani", "pret", "plat", "amount",
        "money", "price", "betrag", "importe", "montant", "salari", "venit", "income", "valoare",
        "buget", "factur", "rata", "osszeg", "belopp", "tutar", "bedrag", "valor", "preis", NULL };
    size_t i, w;
    char f[128];

    for (i = 0; i < k->cue.n + 2; i++) {
        const char *t = i == 0 ? k->label : i == 1 ? k->spoken : k->cue.v[i - 2];

        if (!t || strlen(t) >= 100 || !lang_normalize(t, strlen(t), f, sizeof f, 1))
            continue;
        for (w = 0; W[w]; w++)
            if (strstr(f, W[w]))
                return 1;
    }
    return 0;
}

/* The number that answers the key: the nearest one after the cue (then before
 * it); without a usable cue, the only number that no other key used. `alone`:
 * it is the one number that was asked for, so one of several is taken as well.
 * A key that asks for money leaves "sector 5" and "39 de ani" alone. */
static const StNum *st_pick_number(const StCtx *c, const StDoc *d,
                                   const StNums *nums, const StHit *cue,
                                   const StKey *key, int alone)
{
    const StNum *best = NULL, *only = NULL, *money = NULL;
    size_t i, cand = 0, nmoney = 0, bd = (size_t)-1;
    int amount = st_key_money(key), same = 1, pass;

    for (i = 0; i < nums->n; i++) {
        const StNum *x = &nums->a[i];
        int k;

        if (st_tok_claimed(c, d, x->t0) || (!(k = st_num_kind(d, x)) && amount))
            continue;
        cand++;
        if (!only)
            only = x;
        else if (only->v != x->v)
            same = 0;
        if (k == 2 && nmoney++ == 0)
            money = x;
    }
    for (i = nums->n; alone && cand > 1 && i-- > 0;) {     /* "2 000, pardon, 3 000" */
        const StNum *x = &nums->a[i];
        size_t k;

        if (!st_tok_claimed(c, d, x->t0) && (!amount || st_num_kind(d, x)))
            for (k = 1; k <= 3 && k <= x->t0; k++)
                if (st_word_is(d, x->t0 - k, "pardon") || st_word_is(d, x->t0 - k, "scuze"))
                    return x;
    }
    for (pass = 0; pass < 2 && cue->ok && !best &&
                   (!alone || cue->score >= PHRASE_STRUCT_FLAG_THRESHOLD); pass++)
        for (i = 0; i < nums->n; i++) {
            const StNum *x = &nums->a[i];
            size_t ce = cue->start + cue->len, dist;

            if (st_tok_claimed(c, d, x->t0) || (amount && !st_num_kind(d, x)))
                continue;
            if (pass == 0) {
                if (x->t0 < cue->start)
                    continue;
                dist = x->t0 >= ce ? x->t0 - ce : 0;
            } else {                               /* the number before the cue */
                if (x->t1 >= cue->start)
                    continue;
                dist = cue->start - x->t1 - 1;
            }
            if (dist <= PHRASE_STRUCT_NEAR && dist < bd) {
                bd = dist;
                best = x;
            }
        }
    if (best && amount && nmoney == 1 && st_num_kind(d, best) != 2)
        return money;                             /* "factura 1234 de 500 de lei" */
    if (best)
        return best;
    if (cand == 1 || (cand && same))
        return only;
    if (alone && amount && cand > 1) {
        const StNum *big = NULL;

        for (i = nums->n; i-- > 0;) {
            const StNum *x = &nums->a[i];

            if (!st_tok_claimed(c, d, x->t0) && st_num_kind(d, x) && x->v >= 100)
                big = x;
        }
        if (big && (!only || only->v < 100) && !money)
            return big;                           /* not the "5" of "vreo 5-6 sume" */
    }
    return alone || (amount && money) ? (money ? money : only) : NULL;
}

/* ---------- free strings (names, ...) ---------- */

/* The value that follows the cue: capitalised or unknown words ("Vasile Ion"),
 * after a few filler words ("is", "este", ...). */
static int st_pick_string(const StCtx *c, const StDoc *d, const StHit *cue,
                          size_t *vs, size_t *vl)
{
    size_t j = cue->start + cue->len, n = d->n;
    int pass;

    if (!cue->ok)
        return 0;
    for (pass = 0; pass < 2; pass++) {
        size_t s = j, skipped = 0, e, cnt = 0;

        while (s < n && skipped < 3) {
            const BasicWord *bw;

            if (s > 0 && !st_gap_sentence(d, s - 1)) {
                s = n;
                break;
            }
            if (st_tok_claimed(c, d, s)) {
                s = n;
                break;
            }
            if (pass == 0) {
                if (st_cap(d, s) || !st_known(d, s))
                    break;
            } else {
                bw = st_bw(d, s);
                if (!bw || (bw->part_of_speach & BASIC_WORD_NOUN) || st_cap(d, s))
                    break;
            }
            s++;
            skipped++;
        }
        if (s >= n)
            continue;
        for (e = s; e < n && cnt < 5; e++) {
            if (e > s && !st_gap_plain(d, e - 1))
                break;
            if (st_tok_claimed(c, d, e) || st_has_digit(d, e))
                break;
            if ((e > s || pass == 0) && !(st_cap(d, e) || !st_known(d, e)))
                break;
            cnt++;
        }
        if (cnt) {
            *vs = s;
            *vl = cnt;
            return 1;
        }
    }
    return 0;
}

/* A known noun that may belong to a name; not a verb form such as "cheama",
 * which is linked to "call" (a noun as well, in English). */
static int st_name_noun(const StDoc *d, size_t i)
{
    const BasicWord *bw = st_bw(d, i);
    char f[80];

    if (!bw || !(bw->part_of_speach & BASIC_WORD_NOUN))
        return 0;
    return !((bw->part_of_speach & BASIC_WORD_VERB) && st_tokfold(d, i, f, sizeof f) &&
             alias_find(d->L, f, strlen(f)) == bw);
}

/* Speculation (PHRASE_STRUCT_SPECULATE): the first run of words that nothing
 * else explains -- words that are not in the dictionary, or capitalised words
 * inside a sentence -- and that no other key used. "vasile ion si vreau un
 * credit": a name, as "constanta" is already taken by the list of counties. */
static int st_place(const StDoc *d, size_t i)
{
    while (i > 0 && d->nm[i].in && !d->nm[i].len)
        i--;
    return d->nm[i].len && !(d->nm[i].h.types & NAME_FIRST);
}

static int st_pick_unknown_(const StCtx *c, const StDoc *d, int places,
                            size_t *vs, size_t *vl)
{
    size_t i = 0;

    while (i < d->n) {
        size_t e = i + 1;
        int ok = (places || !st_place(d, i)) && d->t[i].len >= 2 && !st_has_digit(d, i) && !st_tok_claimed(c, d, i) &&
                 (!st_known(d, i) ||
                  (st_cap(d, i) && i > 0 && st_gap_sentence(d, i - 1)));

        if (!ok) {
            i++;
            continue;
        }
        while (e < d->n && e - i < 5 && st_gap_plain(d, e - 1) &&
               d->t[e].len >= 2 && !st_has_digit(d, e) && !st_tok_claimed(c, d, e) &&
               (places || !st_place(d, e)) &&
               (!st_known(d, e) || (st_cap(d, e) && st_gap_sentence(d, e - 1))))
            e++;
        {   /* a known noun right next to unknown words is part of the name:
             * "vasile" (= vessels) in "vasile ion" */
            size_t s0 = i;

            if (s0 > 0 && st_gap_plain(d, s0 - 1) && !st_tok_claimed(c, d, s0 - 1) &&
                d->t[s0 - 1].len >= 2 && st_name_noun(d, s0 - 1) && !st_has_digit(d, s0 - 1))
                s0--;
            if (e < d->n && st_gap_plain(d, e - 1) && !st_tok_claimed(c, d, e) &&
                d->t[e].len >= 2 && st_name_noun(d, e) && !st_has_digit(d, e))
                e++;
            *vs = s0;
            *vl = e - s0;
        }
        return 1;
    }
    return 0;
}

/* "maria popescu iasi": the town is no part of the name */
static int st_pick_unknown(const StCtx *c, const StDoc *d, size_t *vs, size_t *vl)
{
    return st_pick_unknown_(c, d, 0, vs, vl) || st_pick_unknown_(c, d, 1, vs, vl);
}

/* ---------- output ---------- */

static void st_sb_put(SBuf *sb, const char *s, size_t n)
{
    char *t;

    if (sb->err)
        return;
    t = st_dup(s, n);
    if (!t) {
        sb->err = 1;
        return;
    }
    sb_add(sb, t);
    free(t);
}

static void st_out_str(SBuf *sb, const char *s)
{
    const char *p;

    sb_add(sb, "\"");
    for (p = s; *p; p++) {
        unsigned char ch = (unsigned char)*p;

        if (ch == '"')
            sb_add(sb, "\\\"");
        else if (ch == '\\')
            sb_add(sb, "\\\\");
        else if (ch == '\n')
            sb_add(sb, "\\n");
        else if (ch == '\r')
            sb_add(sb, "\\r");
        else if (ch == '\t')
            sb_add(sb, "\\t");
        else if (ch < 0x20) {
            char b[8];

            snprintf(b, sizeof b, "\\u%04x", ch);
            sb_add(sb, b);
        } else {
            st_sb_put(sb, p, 1);
        }
    }
    sb_add(sb, "\"");
}

static void st_out_num(SBuf *sb, double v)
{
    char b[48], *q;

    if (v == floor(v) && fabs(v) < 1e15)
        snprintf(b, sizeof b, "%.0f", v);
    else
        snprintf(b, sizeof b, "%.10g", v);
    for (q = b; *q; q++)                           /* '.' whatever the locale */
        if (*q == ',')
            *q = '.';
    sb_add(sb, b);
}

/* ---------- the function ---------- */

static int st_is_other(const char *val)
{
    static const char *const O[] = {
        "other", "others", "altul", "alta", "altele", "altceva", "alte", "autre",
        "andere", "anderes", "otro", "otra", "outro", "outra", "annat", "diger",
        "egyeb", "overig", "anders", NULL };
    char f[64];
    size_t i;

    if (!st_fold_alnum(val, strlen(val), f, sizeof f))
        return 0;
    for (i = 0; O[i]; i++)
        if (strcmp(f, O[i]) == 0)
            return 1;
    return 0;
}

/* distance in tokens between two windows (0 = overlapping / touching) */
static size_t st_dist(const StHit *a, const StHit *b)
{
    size_t ae = a->start + a->len, be = b->start + b->len;

    if (a->start >= be)
        return a->start - be;
    if (b->start >= ae)
        return b->start - ae;
    return 0;
}

/* "please_clarify": asks for the missing fields in language L. Each sentence:
 * before one field, after one field, before several, after several, "and". */
static void st_clarify(SBuf *sb, Lang L, const StKey *keys, size_t nk)
{
    static const char *const ASK[L_COUNT][5] = {
        { "Please specify ", "!", "Please specify ", "!", " and " },
        { "V\xC4\x83 rug\xC4\x83m s\xC4\x83 specifica\xC8\x9Bi ", "!",
          "V\xC4\x83 rug\xC4\x83m s\xC4\x83 specifica\xC8\x9Bi ", "!", " \xC8\x99i " },
        { "Veuillez pr\xC3\xA9" "ciser ", " !", "Veuillez pr\xC3\xA9" "ciser ", " !", " et " },
        { "Bitte geben Sie ", " an!", "Bitte geben Sie ", " an!", " und " },
        { "\xC2\xA1Por favor, especifique ", "!", "\xC2\xA1Por favor, especifique ", "!", " y " },
        { "K\xC3\xA9rj\xC3\xBCk, adja meg a k\xC3\xB6vetkez\xC5\x91t: ", "!",
          "K\xC3\xA9rj\xC3\xBCk, adja meg a k\xC3\xB6vetkez\xC5\x91ket: ", "!", " \xC3\xA9s " },
        { "V\xC3\xA4nligen ange ", "!", "V\xC3\xA4nligen ange ", "!", " och " },
        { "L\xC3\xBCtfen ", " bilgisini belirtin!", "L\xC3\xBCtfen ", " bilgilerini belirtin!", " ve " },
        { "Gelieve ", " op te geven!", "Gelieve ", " op te geven!", " en " },
        { "Por favor, especifique ", "!", "Por favor, especifique ", "!", " e " },
        { "\xD9\x8A\xD8\xB1\xD8\xAC\xD9\x89 \xD8\xAA\xD8\xAD\xD8\xAF\xD9\x8A\xD8\xAF ", "!",
          "\xD9\x8A\xD8\xB1\xD8\xAC\xD9\x89 \xD8\xAA\xD8\xAD\xD8\xAF\xD9\x8A\xD8\xAF ", "!", " \xD9\x88" }
    };
    SBuf t;
    size_t k, n = 0, i = 0;
    int many;

    memset(&t, 0, sizeof t);
    for (k = 0; k < nk; k++)
        n += !keys[k].found && (keys[k].spoken || keys[k].label[0]);
    if (!n)
        return;
    many = n > 1;
    sb_add(&t, ASK[L][many ? 2 : 0]);
    for (k = 0; k < nk; k++) {
        const char *w = keys[k].spoken ? keys[k].spoken : keys[k].label;
        int us = !keys[k].spoken;

        if (keys[k].found || !w[0])
            continue;
        if (i) {
            const char *h = w + (w[0] == 'h' || w[0] == 'H');

            if (i + 1 < n)
                sb_add(&t, L == L_AR ? "\xD8\x8C " : ", ");
            else if (L == L_ES && (h[0] == 'i' || h[0] == 'I') &&     /* e internet, */
                     !(h[1] && strchr("aeo", h[1])))                  /* y hielo     */
                sb_add(&t, " e ");
            else
                sb_add(&t, ASK[L][4]);
        }
        for (; *w; w++) {                              /* adresa_strada */
            char one[2];

            one[0] = us && *w == '_' ? ' ' : *w;
            one[1] = 0;
            sb_add(&t, one);
        }
        i++;
    }
    sb_add(&t, ASK[L][many ? 3 : 1]);
    if (t.err) {
        sb->err = 1;
    } else {
        sb_add(sb, ",\n\t\"please_clarify\": ");
        st_out_str(sb, t.p);
    }
    free(t.p);
}

/* ---------- proper names ---------- */

static size_t st_put_cp(unsigned cp, char *o)
{
    return (size_t)utf8_encode(cp, o);
}

/* A word of a person's name, with a capital: "popescu" -> "Popescu". */
static void st_add_cap(SBuf *sb, Lang L, const char *w, size_t len)
{
    int l;
    unsigned cp = utf8_decode(w, len, &l);
    char b[8];
    size_t n;

    if ((cp >= 'a' && cp <= 'z') || (cp >= 0xE0 && cp <= 0xFE && cp != 0xF7))
        cp = L == L_TR && cp == 'i' ? 0x130 : cp - 32;
    else if (cp == 0x131)
        cp = 'I';
    else if ((cp > 0x100 && cp < 0x138 && (cp & 1)) || (cp > 0x14A && cp < 0x178 && (cp & 1)) ||
             (cp > 0x218 && cp < 0x21C && (cp & 1)) ||
             (cp > 0x139 && cp < 0x149 && !(cp & 1)) || (cp > 0x179 && cp < 0x17F && !(cp & 1)))
        cp--;
    n = st_put_cp(cp, b);
    st_sb_put(sb, b, n);
    st_sb_put(sb, w + l, len - (size_t)l);
}

/* 1 for what stands in front of a name: "buna ziua sunt ..." */
static int st_name_lead(const StDoc *d, size_t i)
{
    static const char *const LEAD[] = { "hello", "hi", "good", "daytime", "day", "evening",
                                        "morning", "be", "am", "is", "are", "yes", "here", NULL };
    const BasicWord *bw = st_bw(d, i);
    char f[80];

    return (bw && in_list(LEAD, bw->word)) ||
           (st_tokfold(d, i, f, sizeof f) && (in_list(NAME_PERSON_WORD, f) ||
                                              strcmp(f, "ziua") == 0 || strcmp(f, "alo") == 0));
}

static unsigned st_name_types(const StDoc *d, size_t i)
{
    char k[NAME_KEY];
    size_t n = 0, j;
    unsigned t = 0;
    const NameEnt *e = NULL;

    if (name_key(d->text + d->t[i].off, d->t[i].len, k, sizeof k)) {
        j = name_lower(d->L, k);
        for (; j < name_n && name_cmp(d->L, k, &name_v[j]) == 0; j++, n++)
            t |= name_v[j].type;
        e = n ? &name_v[j - 1] : NULL;
    }
    return e ? t : 0;
}

static int st_word_quality(const StDoc *d, size_t i)
{
    int q = 0;

    find_word_lang(d->L, d->text + d->t[i].off, d->t[i].len, &q);
    return q;
}

/* "din", "si": what may follow a name */
static int st_ends_name(const StDoc *d, size_t i)
{
    char f[80];

    return st_tokfold(d, i, f, sizeof f) &&
           (in_list(NAME_PREP[d->L], f) || is_function_text(f) || in_list(FN_LANG[d->L], f));
}

/* 1 when token i may be the surname next to a first name. `known`: a common
 * word is allowed ("ion rusu", "ana soare"), after "ma numesc". */
static int st_surname(const StCtx *c, const StDoc *d, size_t i, int known)
{
    char f[80];
    const BasicWord *bw;

    if (d->t[i].len > 2 && !st_tok_claimed(c, d, i) && d->nm[i].len &&
        (d->nm[i].h.types & NAME_FIRST))
        return 1;
    if (d->t[i].len < 2 || st_has_digit(d, i) || st_tok_claimed(c, d, i) ||
        (st_place(d, i) && !(st_name_types(d, i) & NAME_LAST)) ||
        !st_tokfold(d, i, f, sizeof f) ||
        is_function_text(f) || in_list(FN_LANG[d->L], f) || in_list(NAME_PERSON_WORD, f) ||
        in_list(NAME_PREP[d->L], f) || in_list(NAME_REGION_WORD, f) || in_list(NAME_CITY_WORD, f) ||
        st_is_neg(d, i))
        return 0;
    if (d->nm[i].in || (st_name_types(d, i) & NAME_LAST))
        return 1;
    bw = st_bw(d, i);
    if (!bw)
        return 1;
    if (entry_is_stopword(bw))
        return 0;
    return d->L != L_DE && st_cap(d, i) ? i > 0 && st_gap_sentence(d, i - 1)
           : (known || (st_word_quality(d, i) < 2 && i > 0 && d->nm[i - 1].in &&
                        (i + 1 >= d->n || !st_gap_plain(d, i) || st_ends_name(d, i + 1)))) &&
             (bw->part_of_speach & BASIC_WORD_NOUN) &&
             alias_find(d->L, f, strlen(f)) != bw;
}

/* "jan de vries", "ludwig van der berg": how many words come between */
static size_t st_particles(const StDoc *d, size_t e)
{
    static const char *const P[] = { "de", "van", "der", "den", "von", "zu", "ter", "ten",
        "da", "do", "dos", "das", "del", "la", "le", "du", "el", "al", "bin", NULL };
    char f[80];
    size_t n = 0;

    if (d->L == L_RO || d->L == L_HU || d->L == L_TR || d->L == L_EN)
        return 0;
    while (n < 2 && e + n + 1 < d->n && st_gap_plain(d, e + n) &&
           st_tokfold(d, e + n, f, sizeof f) && in_list(P, f))
        n++;
    return n;
}

/* "judetul", also as it is misheard: judecul, iudetul, radetul, vedetul */
static int st_region_word(const StDoc *d, size_t i)
{
    static const char *const W[] = { "judetul", "judetului", "judet" };
    char f[80];
    FixKey a, b;
    size_t k, n = st_tokfold(d, i, f, sizeof f);

    if (!n)
        return 0;
    if (in_list(NAME_REGION_WORD, f))
        return 1;
    if (d->L != L_RO || n < 5 || d->nm[i].len)
        return 0;
    fix_key(f, n, &a);
    for (k = 0; k < 3; k++) {
        double m;

        fix_key(W[k], strlen(W[k]), &b);
        m = a.n > b.n ? a.n : b.n;
        if (fix_dist(&a, &b, 0.30 * m) <= (st_bw(d, i) ? 0.20 : 0.30) * m)
            return 1;
    }
    return 0;
}

static void st_set_name(StDoc *d, size_t i, size_t len, const char *canon)
{
    char k[NAME_KEY];
    NameHit h;
    size_t j;

    memset(&h, 0, sizeof h);
    if (!name_key(canon, strlen(canon), k, sizeof k) || !(h.e = name_find(d->L, k, &h.n)))
        return;
    for (j = 0; j < h.n; j++)
        h.types |= h.e[j].type;
    for (j = i; j < i + len; j++) {
        memset(&d->nm[j], 0, sizeof *d->nm);
        d->nm[j].in = 1;
    }
    d->nm[i].h = h;
    d->nm[i].len = (unsigned char)len;
}

/* After "judetul" only a county can follow, so its sound may be far off:
 * "judetul tellormann" = Teleorman, "judecul ilfa" = Ilfov. */
static void st_regions(StDoc *d)
{
    size_t r, i, k, e;

    for (r = 0; r + 1 < d->n; r++) {
        double best = 1e9, second = 1e9;
        const char *got = NULL;
        size_t len = 0, j = r + 1;
        int known;
        char f[80];

        if (!st_region_word(d, r))
            continue;
        d->nm[r].reg = 1;
        while (j < d->n && j < r + 3 && st_gap_plain(d, j - 1) && st_tokfold(d, j, f, sizeof f) &&
               (in_list(NAME_PREP[d->L], f) || strcmp(f, "este") == 0 || strcmp(f, "e") == 0 ||
                strcmp(f, "lui") == 0 || strcmp(f, "de") == 0))
            j++;
        for (i = j; i < d->n && i < r + 8 && st_gap_clear(d, i - 1) &&
                    !st_word_is(d, i, "suma") && st_word_is(d, r + 2, "care"); i++)
            if (st_tokfold(d, i, f, sizeof f) && !d->nm[i].in &&
                (strcmp(f, "este") == 0 || strcmp(f, "e") == 0) && i + 1 < d->n) {
                j = i + 1;
                break;
            }
        if (j >= d->n || !st_gap_plain(d, j - 1) || st_region_word(d, j) ||
            st_has_digit(d, j))
            continue;
        for (k = 1; k <= 3 && j + k <= d->n; k++) {
            char w[NAME_KEY];
            FixKey a, b;

            if ((k > 1 && !st_gap_plain(d, j + k - 2)) || st_has_digit(d, j + k - 1) ||
                !name_key(d->text + d->t[j].off,
                          d->t[j + k - 1].off + d->t[j + k - 1].len - d->t[j].off, w, sizeof w))
                break;
            fix_key(w, strlen(w), &a);
            if (a.n < 3)
                continue;
            known = k == 1 && st_bw(d, j) != NULL;
            if (known && entry_is_stopword(st_bw(d, j)))
                continue;
            for (e = name_lower(d->L, ""); e < name_n && name_v[e].L == d->L; e++) {
                double m, x;

                if (!(name_v[e].type & NAME_REGION))
                    continue;
                fix_key(name_v[e].key, strlen(name_v[e].key), &b);
                m = a.n > b.n ? a.n : b.n;
                x = fix_dist(&a, &b, 0.36 * m) / m;
                if (x > (known ? 0.20 : 0.34))
                    continue;
                if (got && strcmp(got, name_v[e].canon) == 0) {
                    if (x <= best) {
                        best = x;
                        len = k;
                    }
                } else if (x < best || (x == best && k > len)) {
                    second = best;
                    best = x;
                    got = name_v[e].canon;
                    len = k;
                } else if (x < second) {
                    second = x;
                }
            }
        }
        /* a name that is right as it is stays, unless more words fit better
         * ("cara severin" is no Severin) */
        for (i = j; i < j + (len ? len : 1) && !d->nm[i].len; i++)
            ;
        if (got && (best <= 0.10 || best + 0.04 <= second) &&
            !(i == j && len <= d->nm[i].len && (d->nm[i].h.types & (NAME_REGION | NAME_CITY)) &&
              best > 0.0))
            st_set_name(d, j, len, got);
        r = j;
    }
}

/* What people say before their name: "buna ziua", "sotul", "domnul". */
static int st_not_surname(const StDoc *d, size_t i)
{
    static const char *const W[] = { "hello", "hi", "good", "daytime", "day", "evening", "morning",
        "bye", "goodbye", "yes", "sir", "mister", "gentleman", "lady", "madam", "mrs", "husband",
        "wife", "mother", "father", "son", "daughter", "brother", "sister", "name", "miss",
        "captain", "doctor", "thank", "sorry", "please", "talk", "wait", "write", "income",
        "pension", "stop", "again", "surname", NULL };
    const BasicWord *bw = st_bw(d, i);

    return st_name_lead(d, i) || !bw || in_list(W, bw->word);
}

/* A surname without a first name: a known one ("popescu") or one that ends like
 * one ("cotelnicescu"), as the short answer to the question or after "sunt". */
static int st_lone_surname(const StCtx *c, const StDoc *d, size_t i, int asked)
{
    static const char *const END[] = { "escu", "eanu", "oiu", "aru", NULL };
    char f[80];
    size_t n, k, l;
    int listed = (st_name_types(d, i) & NAME_LAST) != 0, end = 0;

    if (d->L != L_RO || st_tok_claimed(c, d, i) || st_has_digit(d, i) || st_place(d, i) ||
        !(n = st_tokfold(d, i, f, sizeof f)) || st_name_negated(d, i))
        return 0;
    for (k = 0; END[k]; k++) {
        l = strlen(END[k]);
        end |= n >= l + 3 && strcmp(f + n - l, END[k]) == 0;
    }
    if (st_word_quality(d, i) >= 2)               /* "lupu", "munteanu": also words */
        return listed && asked && d->n == 1;
    if (!listed && !(end && !st_bw(d, i)))
        return 0;
    if (asked && d->n <= 4)
        return i == 0 || !st_region_word(d, i - 1);
    return i > 0 && st_gap_plain(d, i - 1) && st_name_lead(d, i - 1) &&
           (i + 1 == d->n || !st_gap_plain(d, i) || st_ends_name(d, i + 1));
}

/* "@nume": the first names in the text and the surname next to them. mode: 1 =
 * all of it, 2 = the surname, 3 = the first names. */
static char *st_person_part(const StDoc *d, size_t s, size_t e, size_t part, int mode);

static char *st_find_person(StCtx *c, StDoc *d, int asked, int mode)
{
    size_t i, s, e, k, part = 0;

    if (c->pers[1]) {                             /* found for another key */
        if (c->pers[1] > d->n)
            return NULL;
        return st_person_part(d, c->pers[0], c->pers[1], c->pers[2], mode);
    }

    for (i = 0; i < d->n; i++)
        if (d->nm[i].len && (d->nm[i].h.types & NAME_FIRST) && !st_tok_claimed(c, d, i) &&
            (!(d->nm[i].h.types & (NAME_REGION | NAME_CITY)) || d->nm[i].person ||
             (i + d->nm[i].len < d->n && st_gap_plain(d, i + d->nm[i].len - 1) &&
              st_surname(c, d, i + d->nm[i].len, 0)) ||
             (i > 0 && st_gap_plain(d, i - 1) && (st_name_types(d, i - 1) & NAME_LAST))))
            break;
    if (i >= d->n)                                /* "ma numesc alessia cotelnicu" */
        for (i = 1; i < d->n; i++)
            if (d->nm[i].person && !d->nm[i].in && !st_has_digit(d, i) &&
                st_name_lead(d, i - 1) && st_surname(c, d, i, 0))
                break;
    if (i >= d->n)                                /* "popescu", "sunt popescu" */
        for (i = 0; i < d->n; i++)
            if (st_lone_surname(c, d, i, asked))
                break;
    if (i >= d->n)
        return NULL;
    s = i;
    e = i + (d->nm[i].len ? d->nm[i].len : 1);
    if (asked && d->n <= 3 && !(st_name_types(d, i) & NAME_FIRST) && e < d->n &&
        st_gap_plain(d, e - 1) && d->t[e].len > 2 && !st_ends_name(d, e) &&
        !st_has_digit(d, e) && st_word_quality(d, e) < 2 && !st_tok_claimed(c, d, e))
        e++;
    while (e < d->n && e - s < 5 && st_gap_plain(d, e - 1)) {
        size_t w = st_particles(d, e);

        if (!st_surname(c, d, e + w, w || ((d->nm[i].person || asked) && e - s < 3)))
            break;
        e += w;
        part = w ? e : part;
        e += d->nm[e].len ? d->nm[e].len : 1;
        if (w)
            break;
    }
    if (e > d->n)
        e = d->n;
    for (k = 0; k < 2 && s > 0 && e - s <= 3 && st_gap_plain(d, s - 1) &&
                !(d->nm[s - 1].in && !d->nm[s - 1].len); k++) {      /* "popescu ion" */
        /* asked for the name, a common noun in front is the surname too:
         * "soldat gabriel", "busuioc laura" */
        if (!st_surname(c, d, s - 1, d->L == L_HU) &&
            !(asked && s <= 2 && st_surname(c, d, s - 1, 1) && !st_not_surname(d, s - 1)))
            break;
        s--;
    }
    c->pers[0] = s;
    c->pers[1] = e;
    c->pers[2] = part;
    st_claim(c, d, s, e - s);
    return st_person_part(d, s, e, part, mode);
}

static char *st_person_part(const StDoc *d, size_t s, size_t e, size_t part, int mode)
{
    SBuf sb;
    size_t k, j, sur = 0, other = 0, last = (size_t)-1;

    if (mode != 1) {
        /* the surname: what is no first name; when all are ("ion andrei",
         * "pavel ana"), the one that is known as a surname, the first before
         * the last */
        for (k = s; k < e; k++) {
            if (!d->nm[k].in)
                other++;
            else if (d->nm[k].len && !(d->nm[k].h.types & NAME_FIRST))
                other++;
        }
        if (other == e - s && e - s > 1) {        /* no known first name */
            if (st_name_types(d, s) & NAME_LAST)
                last = s;
        } else if (!other && e - s > 1) {
            if (st_name_types(d, s) & NAME_LAST)
                last = s;
            else if (st_name_types(d, e - 1) & NAME_LAST)
                last = e - 1;
        }
    }
    memset(&sb, 0, sizeof sb);
    for (k = s; k < e; k++) {
        int isur = last != (size_t)-1 ? k == last
                   : !d->nm[k].in || (d->nm[k].len && !(d->nm[k].h.types & NAME_FIRST));

        if (d->nm[k].in && !d->nm[k].len && k > s)
            isur = (int)sur;
        sur = (size_t)isur;
        if (mode != 1 && isur != (mode == 2))
            continue;
        if (sb.len) {
            const char *g = d->text + d->t[k - 1].off + d->t[k - 1].len;

            if (d->nm[k].in && !d->nm[k].len)
                continue;                         /* Ana-Maria */
            sb_add(&sb, *g == '-' ? "-" : " ");
        }
        if (part && k < part && k >= s && st_particles(d, k) && !d->nm[k].in)
            st_sb_put(&sb, d->text + d->t[k].off, d->t[k].len);       /* de */
        else if (d->nm[k].len && (d->nm[k].h.types & NAME_FIRST) && !d->nm[k].h.infl)
            for (j = d->nm[k].h.pick; ; j = (j + 1) % d->nm[k].h.n) {
                if (d->nm[k].h.e[j].type & NAME_FIRST) {   /* Severin, not Drobeta- */
                    sb_add(&sb, d->nm[k].h.e[j].canon);
                    break;
                }
            }
        else
            st_add_cap(&sb, d->L, d->text + d->t[k].off, d->t[k].len);
    }
    if (sb.err || !sb.len) {
        free(sb.p);
        return NULL;
    }
    return sb.p;
}

/* Entry of kind `types` that sounds like the unknown words at s, len. */
static const NameEnt *st_name_sound(const StDoc *d, size_t s, size_t len, unsigned types,
                                    double ratio, double *cost)
{
    char f[NAME_KEY], *o;
    const NameEnt *best = NULL;
    FixKey a, b;
    size_t i, lo;

    *cost = 1e9;
    if (!name_key(d->text + d->t[s].off,
                  d->t[s + len - 1].off + d->t[s + len - 1].len - d->t[s].off, f, sizeof f))
        return NULL;
    for (o = f; *o; o++)
        ;
    fix_key(f, (size_t)(o - f), &a);
    if (a.n < 5)
        return NULL;
    lo = name_lower(d->L, "");
    for (i = lo; i < name_n && name_v[i].L == d->L; i++) {
        double x, lim;

        if (!(name_v[i].type & types))
            continue;
        fix_key(name_v[i].key, strlen(name_v[i].key), &b);
        if (b.n < 4 || b.n > a.n + 2 || a.n > b.n + 2)
            continue;
        lim = (name_v[i].type & NAME_REGION ? ratio : 0.20) * (a.n > b.n ? a.n : b.n);
        x = fix_dist(&a, &b, lim);
        if (x <= lim && x < *cost) {
            *cost = x;
            best = &name_v[i];
        }
    }
    return best;
}

/* "@judet", "@localitate" ...: value of a key whose values are names. */
/* "nu din Iasi", "nu sunt din judetul X"; not "nici judetul Prahova" */
static int st_name_negated(const StDoc *d, size_t i)
{
    size_t k;
    char f[80];

    for (k = 1; k <= 4 && k <= i; k++) {
        if (!st_gap_clear(d, i - k))
            return 0;
        if (st_is_neg(d, i - k))
            return !(st_tokfold(d, i - k, f, sizeof f) && strcmp(f, "nici") == 0);
        if (d->nm[i - k].in)
            return 0;
    }
    return 0;
}

static char *st_find_name_(StCtx *c, StDoc *d, StKey *key, int asked, int amends, int nstr,
                           int again)
{
    StHit cue = st_find_cue(d, key, 1);
    const char *got = NULL;
    size_t i, k, at = 0, len = 0;
    double bs = 0.0;

    for (i = 0; i < d->n; i++) {
        StName *m = &d->nm[i];
        const NameEnt *e = NULL;
        const char *val;
        char f[80] = "";
        double sc = 1.0;
        int reg = 0, city = 0;

        if (!m->len || (d->claim[i] && !m->used) || (m->used & key->names))
            continue;
        if (i > 0) {
            st_tokfold(d, i - 1, f, sizeof f);
            reg = in_list(NAME_REGION_WORD, f) || d->nm[i - 1].reg ||
                  (i > 1 && d->nm[i - 2].reg);
            city = in_list(NAME_CITY_WORD, f);
        }
        for (k = 0; (reg || city) && k < m->h.n && !e; k++)
            if (m->h.e[k].type & key->names & (reg ? NAME_REGION : NAME_CITY))
                e = &m->h.e[k];                   /* "judetul Iasi": the county */
        for (k = 0; k < m->h.n && !e; k++)
            if (m->h.e[k].type & key->names)
                e = &m->h.e[k];
        if (e && reg && !(e->type & NAME_REGION) && (m->h.types & NAME_REGION))
            continue;                             /* "judetul Iasi" is no town */
        if (e && city && !(e->type & NAME_CITY))
            e = NULL;                             /* "orasul Iasi" is no county */
        val = e ? e->canon : NULL;
        if (!e && (key->names & NAME_REGION)) {   /* the county of the town */
            for (k = 0; k < m->h.n && !val; k++)
                if (m->h.e[k].type & NAME_CITY)
                    val = m->h.e[k].region;
            sc = 0.4;
        }
        if (!val || st_name_negated(d, i))
            continue;
        if ((m->h.types & NAME_FIRST) && !(key->names & NAME_FIRST) &&
            (m->person || (i > 0 && st_gap_plain(d, i - 1) &&
                           (st_name_types(d, i - 1) & NAME_LAST))))
            continue;                             /* "ma numesc Constanta" */
        if (reg || city)
            sc += 0.5;
        if (cue.ok) {
            StHit h;

            memset(&h, 0, sizeof h);
            h.start = i;
            h.len = m->len;
            if (cue.score >= PHRASE_STRUCT_THRESHOLD && i >= cue.start + cue.len &&
                st_dist(&cue, &h) <= PHRASE_STRUCT_NEAR)
                sc += 1.0 / (1.0 + (double)st_dist(&cue, &h));
        }
        if (key->had && !(amends || nstr == 0 || sc > 1.4))
            continue;
        if (sc > bs) {
            bs = sc;
            got = val;
            at = i;
            len = m->len;
        }
    }
    if (!got && !key->had && !again && asked && d->n) {
        /* "roman" (also: a novel), when the town is what was asked for */
        size_t n = 0;

        i = d->n - 1;
        while (i > 0 && !(st_name_types(d, i) & key->names))
            i--;
        if (d->n && !d->nm[i].in && !d->claim[i] && (st_name_types(d, i) & key->names) &&
            name_at(d->L, d->text + d->t[i].off, d->text + d->tlen, &d->nm[i].h)) {
            for (n = i; n < d->n && d->text + d->t[n].off < d->nm[i].h.end; n++)
                d->nm[n].in = 1;
            d->nm[i].len = (unsigned char)(n - i);
            return st_find_name_(c, d, key, asked, amends, nstr, 1);
        }
    }
    if (!got && !key->had && !again)              /* "bucur esti" */
        for (i = 0; i < d->n; i++) {
            double best = 1e9;
            size_t known = 0;
            char f[80] = "";

            if (d->nm[i].in || d->claim[i] || st_has_digit(d, i))
                continue;
            if (i > 0)
                st_tokfold(d, i - 1, f, sizeof f);
            if (!in_list(NAME_PREP[d->L], f) && !in_list(NAME_REGION_WORD, f) &&
                !in_list(NAME_CITY_WORD, f) && !d->nm[i].person &&
                !(asked && (d->n <= 3 || i == 0 || i + 1 == d->n)))
                continue;
            for (k = 1; k <= 3 && i + k <= d->n; k++) {
                double x;
                const NameEnt *e;

                if (d->nm[i + k - 1].in || d->claim[i + k - 1] ||
                    (k > 1 && !st_gap_plain(d, i + k - 2)))
                    break;
                if (st_bw(d, i + k - 1))
                    known++;
                if (known == k && !in_list(NAME_CITY_WORD, f) && !in_list(NAME_REGION_WORD, f))
                    continue;                     /* words of the language */
                e = st_name_sound(d, i, k, key->names & (NAME_REGION | NAME_CITY)
                                  ? key->names | NAME_REGION | NAME_CITY : key->names,
                                  asked && (key->names & NAME_REGION) ? 0.26 : 0.20, &x);
                if (e && x < best) {
                    char kb[NAME_KEY];
                    NameHit *h = &d->nm[i].h;

                    best = x;
                    len = k;
                    if (name_key(e->canon, strlen(e->canon), kb, sizeof kb) &&
                        (h->e = name_find(d->L, kb, &h->n)) != NULL)
                        for (h->types = 0, at = 0; at < h->n; at++)
                            h->types |= h->e[at].type;
                    else
                        len = 0;
                }
            }
            if (len) {                            /* now it is a name: look again */
                for (k = i; k < i + len; k++)
                    d->nm[k].in = 1;
                d->nm[i].len = (unsigned char)len;
                return st_find_name_(c, d, key, asked, amends, nstr, 1);
            }
        }
    if (!got || (key->had && key->rstr && strcmp(got, key->rstr) == 0))
        return NULL;
    st_claim(c, d, at, len);
    d->nm[at].used |= key->names;
    return st_dup(got, strlen(got));
}

static char *st_find_name(StCtx *c, StDoc *d, StKey *key, int asked, int amends, int nstr)
{
    return st_find_name_(c, d, key, asked, amends, nstr, 0);
}

/* Answer to a question that was asked: 1 = yes, 0 = no, -1 = neither. "nu
 * stiu" (I do not know) is not a no. */
static int st_yes_no(const StDoc *d)
{
    static const char *const YES[L_COUNT][8] = {
        { "yes", "yeah", "yep", "sure", "ok", "okay", NULL },
        { "da", "sigur", "desigur", "bineinteles", "ok", "okay", NULL },
        { "oui", "ouais", "ok", "bien-sur", NULL }, { "ja", "jawohl", "klar", "ok", NULL },
        { "si", "claro", "vale", "ok", NULL }, { "igen", "persze", "ok", NULL },
        { "ja", "jo", "javisst", "ok", NULL }, { "evet", "tamam", "olur", "ok", NULL },
        { "ja", "jazeker", "ok", NULL }, { "sim", "claro", "ok", NULL },
        { "\xD9\x86\xD8\xB9\xD9\x85", "\xD8\xA7\xD8\xAC\xD9\x84", NULL }
    };
    static const char *const NO[L_COUNT][4] = {
        { "no", "nope", NULL }, { "nu", "ba", NULL }, { "non", NULL }, { "nein", "nee", NULL },
        { "no", NULL }, { "nem", NULL }, { "nej", NULL }, { "hayir", "yok", NULL },
        { "nee", "neen", NULL }, { "nao", NULL }, { "\xD9\x84\xD8\xA7", "\xD9\x83\xD9\x84\xD8\xA7", NULL }
    };
    static const char *const AFTER_NO[] = { "thank", "thanks", "please", "want", "wish",
                                            "no", "not", "sir", "mister", "madam", NULL };
    char f[80];
    const BasicWord *bw;

    if (!d->n || !st_tokfold(d, 0, f, sizeof f))
        return -1;
    if (in_list(YES[d->L], f))
        return 1;
    if (!in_list(NO[d->L], f))
        return -1;
    if (d->n == 1 || !st_gap_clear(d, 0))
        return 0;                                 /* "nu", "nu, 500 de lei" */
    bw = find_word_lang(d->L, d->text + d->t[1].off, d->t[1].len, NULL);
    return (bw && in_list(AFTER_NO, bw->word)) ||
           (st_tokfold(d, 1, f, sizeof f) && in_list(NO[d->L], f)) ? 0 : -1;
}

/* 1 when the text takes something back: "nu, din Cluj", "de fapt ..." */
static int st_corrects(const StDoc *d)
{
    static const char *const HEAD[] = { "wrong", "change", "correct", "mistake", "error",
        "actually", "sorry", "modify", "replace", "instead", "no", "not", NULL };
    size_t i;

    for (i = 0; i < d->n; i++) {
        const BasicWord *bw = find_word_lang(d->L, d->text + d->t[i].off, d->t[i].len, NULL);

        if (st_is_neg(d, i) || (bw && in_list(HEAD, bw->word)))
            return 1;
        if (d->L == L_RO && i + 1 < d->n && d->t[i].len == 2 && d->t[i + 1].len == 4 &&
            word_equals(d->text + d->t[i].off, 2, "de") &&
            word_equals(d->text + d->t[i + 1].off, 4, "fapt"))
            return 1;
    }
    return 0;
}

/* "Pardon?": not an answer. */
static int st_is_noise(const char *f)
{
    static const char *const NOISE[] = { "poftim", "alo", "pardon", "hm", "hmm", "aha",
        "huh", "eh", "ee", "uh", "um", "bitte", "wie", "hein", "efendim", "tessek",
        "ursakta", "diga", "como", "hallo", "allo", "hej", NULL };

    return in_list(NOISE, f);
}

static int st_noise(const StDoc *d)
{
    char f[80];
    size_t i;

    for (i = 0; i < d->n; i++)
        if (!st_tokfold(d, i, f, sizeof f) || !st_is_noise(f))
            return 0;
    return 1;
}

/* The whole text as the answer for the one string that was asked for ("strada
 * Florilor 5"); 0 for questions, refusals and long talk. */
static int st_bare_answer(const StDoc *d)
{
    static const char *const NOT[] = { "what", "who", "how", "why", "when", "where", "which",
        "not", "no", "know", "understand", "repeat", "hello", "help", "wait", "want",
        "sorry", "please", "thank", "again", "yes", "good", NULL };
    size_t i;
    int content = 0;
    char f[80];

    if (!d->n || d->n > 8 || strchr(d->text, '?') || st_yes_no(d) >= 0)
        return 0;
    for (i = 0; i < d->n; i++) {
        const BasicWord *bw = find_word_lang(d->L, d->text + d->t[i].off, d->t[i].len, NULL);

        if (d->claim[i] || st_is_neg(d, i) || (bw && in_list(NOT, bw->word)) ||
            (st_tokfold(d, i, f, sizeof f) && st_is_noise(f)))
            return 0;
        if (i == 0 && st_tokfold(d, 0, f, sizeof f) &&
            (is_function_text(f) || in_list(FN_LANG[d->L], f) ||
             (bw && entry_is_stopword(bw))))
            return 0;                             /* a sentence: "ma cheama Dan" */
        if (!bw || !entry_is_stopword(bw))
            content = 1;
    }
    return content;
}

/* "100 de milioane vechi", "50 000 lei vechi"; with PHRASE_STRUCT_OLD_LEI every
 * amount said in millions that is not called new or a foreign currency. */
static int st_old_lei(const StDoc *d, const StNum *x, int flags)
{
    static const char *const NEW[] = { "noi", "ron", "roni", "euro", "eur", "dolari", NULL };
    size_t i;
    char f[80];

    if (d->L != L_RO || x->v < 1e5)
        return 0;
    for (i = x->t1 + 1; i < d->n && i <= x->t1 + 3 && st_gap_clear(d, i - 1); i++) {
        if (st_word_is(d, i, "vechi"))
            return 1;
        if (st_tokfold(d, i, f, sizeof f) && in_list(NEW, f))
            return 0;
    }
    return (flags & PHRASE_STRUCT_OLD_LEI) && x->v >= 1e6;
}

/* The option whose range holds the number in the text, -1 = none. */
static int st_in_range(StCtx *c, const StDoc *d, const StKey *key, int flags, StHit *hit)
{
    static const char *const BELOW[] = { "sub", "pana", "putin", "under", "below", "less", "unter",
        "weniger", "moins", "menos", "alatt", "minder", "onder", "abaixo", "mindre", NULL };
    StNums nums;
    const StNum *x;
    StHit no;
    size_t i, j, k;
    double lo, hi, v, min;
    int any = 0, r = -1;
    char f[80];

    for (i = 0; i < key->nopt; i++)
        for (j = 0; j < key->opt[i].ex.n; j++)
            any |= st_range(key->opt[i].ex.v[j], &lo, &hi);
    if (!any || st_find_numbers(d, &nums, 0))
        return -1;
    memset(&no, 0, sizeof no);
    x = st_pick_number(c, d, &nums, &no, key, 1);
    for (i = 0, lo = 0; i < key->nopt; i++)       /* the smallest limit */
        for (j = 0; j < key->opt[i].ex.n; j++) {
            double a, b;

            if (st_range(key->opt[i].ex.v[j], &a, &b)) {
                a = a > 0 ? a : b < 1e299 ? b : 0;
                lo = !lo || (a && a < lo) ? a : lo;
            }
        }
    min = st_key_money(key) ? lo / 50 : 0;        /* "peste patru": ask again */
    if (x && x->v >= min) {
        v = st_old_lei(d, x, st_key_money(key) ? flags : 0) ? x->v / 10000 : x->v;
        for (k = 1; k <= 3 && k <= x->t0; k++)
            if (st_tokfold(d, x->t0 - k, f, sizeof f) && in_list(BELOW, f)) {
                v -= 0.01;                        /* "sub 1600" */
                break;
            }
        for (i = 0; i < key->nopt && r < 0; i++)
            for (j = 0; j < key->opt[i].ex.n; j++)
                if (st_range(key->opt[i].ex.v[j], &lo, &hi) && v >= lo && v <= hi) {
                    r = (int)i;
                    break;
                }
        if (r >= 0) {
            memset(hit, 0, sizeof *hit);
            hit->ok = 1;
            hit->score = 2.0;                     /* a place in the raw text */
            hit->start = x->t0;
            hit->len = x->t1 - x->t0 + 1;
        }
    }
    free(nums.a);
    return r;
}

/* ---------- dates and times of day ("@data", "@ora") ---------- */

enum { DT_DATE = 1, DT_TIME = 2, DT_FUTURE = 4, DT_PAST = 8 };
enum { DU_MIN = 1, DU_HOUR, DU_DAY, DU_WEEK, DU_MONTH, DU_YEAR };

typedef struct { int y, m, d, h, mi, wd; } DtNow;          /* wd: 1 = Monday */

typedef struct {
    int    y, m, d, h, mi;
    size_t t0, t1;                   /* tokens */
    int    tier;                     /* 3 explicit, 2 relative, 1 in the past */
    int    neg;                      /* "nu maine" */
    int    open;                     /* day of the month without the month */
} DtHit;

typedef struct {
    const StDoc     *d;
    const DateWords *w;
    DtNow            now;
    unsigned char   *used;           /* bit 1: part of a date, 2: of a time */
    int             *num;            /* number that starts at a token, or -1 */
    unsigned char   *nlen;
    unsigned char   *hour;           /* the number can only be an hour */
    DtHit            a[16];
    size_t           n;
} DtCtx;

/* The type words of a template: "@data", "@date", "@ora" ...; 0 = another type. */
static int dt_type(const char *s, size_t n)
{
    static const struct { const char *w; int t; } W[] = {
        {"data", DT_DATE}, {"date", DT_DATE}, {"datum", DT_DATE}, {"fecha", DT_DATE},
        {"tarih", DT_DATE}, {"\xD8\xAA\xD8\xA7\xD8\xB1\xD9\x8A\xD8\xAE", DT_DATE},
        {"\xD8\xA7\xD9\x84\xD8\xAA\xD8\xA7\xD8\xB1\xD9\x8A\xD8\xAE", DT_DATE},
        {"data_viitoare", DT_DATE | DT_FUTURE}, {"future_date", DT_DATE | DT_FUTURE},
        {"data_trecuta", DT_DATE | DT_PAST}, {"past_date", DT_DATE | DT_PAST},
        {"ora", DT_TIME}, {"time", DT_TIME}, {"hour", DT_TIME}, {"heure", DT_TIME},
        {"uhrzeit", DT_TIME}, {"hora", DT_TIME}, {"ido", DT_TIME}, {"idopont", DT_TIME},
        {"tid", DT_TIME}, {"saat", DT_TIME}, {"tijd", DT_TIME},
        {"\xD9\x88\xD9\x82\xD8\xAA", DT_TIME}, {"\xD8\xA7\xD9\x84\xD9\x88\xD9\x82\xD8\xAA", DT_TIME},
        {"\xD8\xA7\xD9\x84\xD8\xB3\xD8\xA7\xD8\xB9\xD9\x87", DT_TIME}
    };
    char f[64];
    size_t i;

    if (!lang_normalize(s, n, f, sizeof f, 1))
        return 0;
    for (i = 0; i < sizeof W / sizeof *W; i++)
        if (strcmp(f, W[i].w) == 0)
            return W[i].t;
    return 0;
}

/* Days since 1970-01-01 and back (proleptic Gregorian calendar). */
static long dt_days(int y, int m, int d)
{
    long era, yoe, doy, doe;

    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = y - era * 400;
    doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static void dt_civil(long z, int *y, int *m, int *d)
{
    long era, doe, yoe, doy, mp;

    z += 719468;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = z - era * 146097;
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)(yoe + era * 400 + (*m <= 2));
}

static int dt_mdays(int y, int m)
{
    static const char N[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

    return m == 2 && ((y % 4 == 0 && y % 100) || y % 400 == 0) ? 29 : N[m - 1];
}

static int dt_wday(long z)
{
    return (int)(((z + 3) % 7 + 7) % 7) + 1;
}

/* "2026-12-31T09:20", "2026-12-31 09:20:05", "2026-12-31" */
static int dt_read_now(const char *s, DtNow *t)
{
    int v[5] = { 0, 0, 0, 0, 0 }, i, any;

    for (i = 0; i < 5; i++) {
        for (any = 0; st_is_ad(*s) && v[i] < 10000; s++, any = 1)
            v[i] = v[i] * 10 + (*s - '0');
        if (!any)
            break;
        if (!*s || !strchr(i < 2 ? "-" : i == 2 ? "T " : ":", *s)) {
            i++;
            break;
        }
        s++;
    }
    if (i < 3 || v[0] < 1900 || v[0] > 9999 || v[1] < 1 || v[1] > 12 || v[2] < 1 ||
        v[2] > dt_mdays(v[0], v[1]) || v[3] > 23 || v[4] > 59)
        return 0;
    t->y = v[0];
    t->m = v[1];
    t->d = v[2];
    t->h = v[3];
    t->mi = v[4];
    t->wd = dt_wday(dt_days(t->y, t->m, t->d));
    return 1;
}

/* "$now" of the known values, else the clock of the machine (local time). */
static void dt_now(const char *known, DtNow *t)
{
    const char *p = known ? strstr(known, "\"$now\"") : NULL;
    time_t s;
    struct tm tm;

    if (p) {
        p += 6;
        while (*p && strchr(" \t\r\n:\"", *p))
            p++;
        if (dt_read_now(p, t))
            return;
    }
    s = time(NULL);
#if defined(_WIN32)
    localtime_s(&tm, &s);
#else
    localtime_r(&s, &tm);
#endif
    t->y = tm.tm_year + 1900;
    t->m = tm.tm_mon + 1;
    t->d = tm.tm_mday;
    t->h = tm.tm_hour;
    t->mi = tm.tm_min;
    t->wd = dt_wday(dt_days(t->y, t->m, t->d));
}

static size_t dt_edit(const char *a, size_t n, const char *b, size_t m, size_t max)
{
    size_t row[32], i, j;

    if (n >= 32 || m >= 32 || (n > m ? n - m : m - n) > max)
        return max + 1;
    for (j = 0; j <= m; j++)
        row[j] = j;
    for (i = 1; i <= n; i++) {
        size_t diag = row[0];

        row[0] = i;
        for (j = 1; j <= m; j++) {
            size_t up = row[j], v = diag + (a[i - 1] != b[j - 1]);

            v = row[j - 1] + 1 < v ? row[j - 1] + 1 : v;
            row[j] = up + 1 < v ? up + 1 : v;
            diag = up;
        }
    }
    return row[m];
}

/* token i is the (folded) word w */
static int dt_is(const DtCtx *c, size_t i, const char *w)
{
    char f[80];

    return i < c->d->n && st_tokfold(c->d, i, f, sizeof f) && strcmp(f, w) == 0;
}

/* Tokens of the longest entry of `list` that starts at token i, 0 = none. *val:
 * its "=n". `loose`: long words may carry an ending (Turkish, Hungarian) or be
 * misheard by a letter or two ("noimbrie"). */
static size_t dt_match(const DtCtx *c, const char *list, size_t i, int *val, int loose)
{
    const char *p = list;
    size_t best = 0, bd = 99;
    int suffix = loose && (c->d->L == L_TR || c->d->L == L_HU);
    char f[80];

    while (*p) {
        const char *e = p + strcspn(p, "|"), *q = p, *ve = e;
        size_t k = 0, dist = 0;
        int neg = 0, v = 0;

        for (; q < e; q++)
            if (*q == '=')
                ve = q;
        if (ve < e) {
            q = ve + 1;
            if (*q == '-') {
                neg = 1;
                q++;
            }
            for (; q < e; q++)
                v = v * 10 + (*q - '0');
        }
        for (q = p; q < ve; k++) {
            size_t wl = 0, fl;

            while (q + wl < ve && q[wl] != ' ')
                wl++;
            if (i + k >= c->d->n || (k && !st_gap_clear(c->d, i + k - 1)) ||
                !st_tokfold(c->d, i + k, f, sizeof f))
                break;
            fl = strlen(f);
            if (fl != wl || memcmp(f, q, wl)) {
                size_t max = c->d->L == L_AR ? 0 : wl >= 8 ? 2 : wl >= 6 ? 1 : 0, x = 99;

                if (suffix && wl >= 4 && fl > wl && fl <= wl + 5 && !memcmp(f, q, wl))
                    x = 1;
                else if (loose && max && fl >= 5 && f[0] == *q && st_word_quality(c->d, i + k) < 2)
                    x = dt_edit(f, fl, q, wl, max);
                if (x > max && !(x == 1 && suffix))
                    break;
                dist += x;
            }
            q += wl + (q[wl] == ' ' && q + wl < ve);
        }
        if (q >= ve && ve > p && k && (k > best || (k == best && dist < bd))) {
            best = k;
            bd = dist;
            if (val)
                *val = neg ? -v : v;
        }
        p = e + (*e == '|');
    }
    return best;
}

/* An entry that ends right before token i: number of its tokens. */
static size_t dt_before(const DtCtx *c, const char *list, size_t i)
{
    size_t k, r = 0;

    for (k = 1; k <= 4 && k <= i; k++)
        if (st_gap_clear(c->d, i - 1) && dt_match(c, list, i - k, NULL, 0) == k)
            r = k;
    return r;
}

/* Digits of token i; -1 = none. *rest: what follows them in the token. */
static int dt_digits(const DtCtx *c, size_t i, size_t *nd, const char **rest)
{
    const char *s;
    size_t k = 0;
    int v = 0;

    if (i >= c->d->n)
        return -1;
    s = c->d->text + c->d->t[i].off;
    while (k < c->d->t[i].len && k < 8 && st_is_ad(s[k])) {
        v = v * 10 + (s[k] - '0');
        k++;
    }
    if (nd)
        *nd = k;
    if (rest)
        *rest = s + k;
    return k ? v : -1;
}

/* The text between token a and a + 1 is exactly the character ch. */
static int dt_sep(const DtCtx *c, size_t a, char ch)
{
    const StTok *t = c->d->t;

    return a + 1 < c->d->n && t[a + 1].off == t[a].off + t[a].len + 1 &&
           c->d->text[t[a + 1].off - 1] == ch;
}

/* Numbers written in words, ordinals and digits, one per token run. */
static int dt_numbers(DtCtx *c)
{
    const StDoc *d = c->d;
    static const char *const ONE[] = { "one", "unu", "una", "une", "uma", "ein", "eins",
                                       "bir", "ett", "een", NULL };
    StNums nums;
    size_t i, k;
    char f[80];

    if (st_find_numbers(d, &nums, 0))
        return 1;
    for (i = 0; i < d->n; i++)
        c->num[i] = -1;
    for (k = 0; k < nums.n; k++) {
        const StNum *x = &nums.a[k];

        if (x->text && !st_has_digit(d, x->t0) && x->v >= 0 && x->v < 10000 && x->v == floor(x->v)) {
            c->num[x->t0] = (int)x->v;
            c->nlen[x->t0] = (unsigned char)(x->t1 - x->t0 + 1);
        }
    }
    for (i = 0; i < d->n; i++) {
        const char *rest = NULL;
        size_t nd = 0;
        int v = dt_digits(c, i, &nd, &rest), o = 0;

        if (v >= 0) {
            size_t rl = d->t[i].len - nd;

            if (nd <= 4 && (rl == 0 || (rl <= 3 && !memchr(rest, '0', rl) &&
                                        strspn(rest, "0123456789") == 0))) {
                c->num[i] = v;
                c->nlen[i] = 1;
            }
        } else if (c->num[i] < 0 && st_tokfold(d, i, f, sizeof f) && in_list(ONE, f) &&
                   dt_before(c, c->w->at, i)) {
            c->num[i] = 1;
            c->nlen[i] = 1;
            c->hour[i] = 1;
        } else if (c->w->num[0] && (k = dt_match(c, c->w->num, i, &o, 0)) != 0 &&
                   (c->num[i] < 0 || k >= c->nlen[i])) {
            c->num[i] = o > 100 ? o - 100 : o;    /* 100 + n: an hour ("tizkor") */
            c->nlen[i] = (unsigned char)k;
            c->hour[i] = o > 100;
        }
    }
    for (k = 0; k < nums.n; k++)                  /* "10 000" */
        if (nums.a[k].v >= 1000 && nums.a[k].t1 > nums.a[k].t0 && st_has_digit(d, nums.a[k].t0))
            for (i = nums.a[k].t0; i <= nums.a[k].t1; i++)
                c->num[i] = -1;
    free(nums.a);
    return 0;
}

/* "2026", "twenty twenty-six" at token i */
static int dt_year(const DtCtx *c, size_t i, size_t *len)
{
    if (i >= c->d->n || (i > 0 && !st_gap_clear(c->d, i - 1)) || c->num[i] < 0)
        return 0;
    *len = c->nlen[i];
    if (c->num[i] >= 1900 && c->num[i] <= 2100)
        return c->num[i];
    if ((c->num[i] == 19 || c->num[i] == 20) && !st_has_digit(c->d, i) &&
        i + *len < c->d->n && c->num[i + *len] >= 0 && c->num[i + *len] < 100 &&
        !st_has_digit(c->d, i + *len)) {
        int v = c->num[i] * 100 + c->num[i + *len];

        *len += c->nlen[i + *len];
        return v;
    }
    return 0;
}

/* "nu maine", "nu pe 10" */
static int dt_negated(const DtCtx *c, size_t i)
{
    size_t k;
    char f[80];

    for (k = 1; k <= 3 && k <= i && st_gap_clear(c->d, i - k); k++) {
        if (st_is_neg(c->d, i - k))
            return !(c->d->L == L_RO && i > k && dt_is(c, i - k - 1, "ba"));
        if (!st_tokfold(c->d, i - k, f, sizeof f) ||
            !(is_function_text(f) || in_list(FN_LANG[c->d->L], f)) || (c->used[i - k] & 3))
            return 0;
    }
    return 0;
}

static DtHit *dt_add(DtCtx *c, size_t t0, size_t len, int bit, int tier)
{
    DtHit *h;
    size_t i;

    for (i = t0; i < t0 + len && i < c->d->n; i++)
        c->used[i] |= (unsigned char)bit;
    if (c->n >= sizeof c->a / sizeof *c->a)
        return NULL;
    h = &c->a[c->n++];
    memset(h, 0, sizeof *h);
    h->t0 = t0;
    h->t1 = t0 + len - 1;
    h->tier = tier;
    h->neg = dt_negated(c, t0);
    return h;
}

static void dt_put_day(DtHit *h, long z)
{
    if (h)
        dt_civil(z, &h->y, &h->m, &h->d);
}

/* Year of an explicit date without one. */
static int dt_pick_year(const DtCtx *c, int m, int d, int flags)
{
    long today = dt_days(c->now.y, c->now.m, c->now.d);

    if ((flags & DT_FUTURE) && dt_days(c->now.y, m, d) < today)
        return c->now.y + 1;
    if ((flags & DT_PAST) && dt_days(c->now.y, m, d) > today)
        return c->now.y - 1;
    return c->now.y;
}

static int dt_explicit(DtCtx *c, size_t i, size_t len, int y, int m, int d, int flags)
{
    DtHit *h;

    if (m < 1 || m > 12 || d < 1 || d > dt_mdays(y ? y : 2024, m))
        return 0;
    if (!y) {
        y = dt_pick_year(c, m, d, flags);
        if (d > dt_mdays(y, m))
            return 0;
    }
    h = dt_add(c, i, len, 1, 3);
    if (h) {
        h->y = y;
        h->m = m;
        h->d = d;
    }
    return 1;
}

/* "10.12.2026", "10/12", "2026-12-10", "10 12 2026" at token i: tokens, 0 = no */
static size_t dt_numeric(DtCtx *c, size_t i, int flags)
{
    const StDoc *d = c->d;
    size_t la, lb = 0, lc = 0;
    int a = dt_digits(c, i, &la, NULL), b, y = 0, money = 0;
    char f[80], sep;

    if (a < 0 || la != d->t[i].len || i + 1 >= d->n)
        return 0;
    b = dt_digits(c, i + 1, &lb, NULL);
    if (b < 0 || lb != d->t[i + 1].len || lb > 2)
        return 0;
    sep = dt_sep(c, i, '.') ? '.' : dt_sep(c, i, '/') ? '/' : dt_sep(c, i, '-') ? '-' :
          dt_sep(c, i, ' ') ? ' ' : 0;
    if (!sep)
        return 0;
    if (dt_sep(c, i + 1, sep))
        y = dt_digits(c, i + 2, &lc, NULL);
    if (la == 4 && lc && lc <= 2 && lc == d->t[i + 2].len)
        return dt_explicit(c, i, 3, a, b, y, flags) ? 3 : 0;
    if (la > 2)
        return 0;
    if (d->L == L_EN && sep == '/' && b > 12 && a <= 12) {
        int t = a;                                /* 12/25 */

        a = b;
        b = t;
    } else if (d->L == L_EN && sep == '/' && a <= 12) {
        int t = a;                                /* month first */

        a = b;
        b = t;
    }
    if (lc == 4 && lc == d->t[i + 2].len && y >= 1900 && y <= 2100)
        return dt_explicit(c, i, 3, y, b, a, flags) ? 3 : 0;
    if (lc == 2 && lc == d->t[i + 2].len && sep != ' ' && sep != '-')
        return dt_explicit(c, i, 3, 2000 + y, b, a, flags) ? 3 : 0;
    if (lc || (sep != '.' && sep != '/') || lb != 2 || dt_before(c, c->w->at, i))
        return 0;
    if (i + 2 < d->n && st_tokfold(d, i + 2, f, sizeof f))
        money = in_list(ST_MONEY, f) || (dt_match(c, c->w->unit, i + 2, NULL, 0) &&
                                         !dt_match(c, c->w->at, i + 2, NULL, 0));
    return !money && dt_explicit(c, i, 2, 0, b, a, flags) ? 2 : 0;
}

/* Little words between the parts of a date: "10th of may", "5 ale lunii mai" */
static size_t dt_glue(const DtCtx *c, size_t i)
{
    static const char *const W[] = { "de", "of", "the", "a", "ale", "al", "lunii", "luna", "e",
                                     "den", "en", "an", "th", "st", "nd", "rd", "er",
                                     "\xD9\x85\xD9\x86", "\xD8\xB4\xD9\x87\xD8\xB1", NULL };
    char f[80];
    size_t k = 0;

    while (k < 3 && i + k < c->d->n && st_gap_clear(c->d, i + k - 1) &&
           st_tokfold(c->d, i + k, f, sizeof f) && in_list(W, f))
        k++;
    return k;
}

/* "next year", "la anul", "anul viitor", "this year": years to add, or -9 */
static int dt_next_year(const DtCtx *c, size_t i, size_t *len)
{
    size_t k, u = 0;
    int v = 0;

    for (k = 0; k < 3 && i + k < c->d->n; k++) {
        if (i + k > 0 && !st_gap_clear(c->d, i + k - 1))
            break;
        if (c->d->L == L_RO && dt_is(c, i + k, "la") && dt_is(c, i + k + 1, "anul")) {
            *len = k + 2;
            return 1;
        }
        if (dt_is(c, i + k, "anul") ||
            (dt_match(c, c->w->unit, i + k, &v, 1) == 1 && v == DU_YEAR))
            u = i + k + 1;
        if (!u)
            continue;
        *len = u - i;
        for (v = 0; v < 2; v++) {                 /* the word after, before */
            size_t at = v ? u - 2 : u, l;

            if (v && u < 2)
                break;
            if ((l = dt_match(c, c->w->next, at, NULL, 0)) != 0 ||
                (l = dt_match(c, c->w->this_, at, NULL, 0)) != 0) {
                if (!v)
                    *len += l;
                return dt_match(c, c->w->next, at, NULL, 0) ? 1 : 0;
            }
        }
        break;
    }
    return -9;
}

/* "10. Dezember": the point of an ordinal */
static int dt_dot(const DtCtx *c, size_t a)
{
    const StTok *t = &c->d->t[a];

    return a + 1 < c->d->n && st_has_digit(c->d, a) && c->d->text[t->off + t->len] == '.' &&
           t[1].off <= t->off + t->len + 2 && !strchr("\r\n", c->d->text[t[1].off - 1]);
}

/* A day with the name of its month, in either order. */
static size_t dt_named(DtCtx *c, size_t i, int flags)
{
    size_t j, k, yl = 0;
    int day, m = 0, y = 0, a;

    if (dt_match(c, c->w->day, i, NULL, 0) ||     /* "marti" is not "martie" */
        (c->num[i] >= 0 && dt_match(c, c->w->day, i + c->nlen[i], NULL, 0)))
        return 0;
    if (c->num[i] >= 1 && c->num[i] <= 31 && !c->hour[i]) {
        day = c->num[i];
        j = i + c->nlen[i];
        if (j >= c->d->n || (!st_gap_sentence(c->d, j - 1) && !dt_dot(c, j - 1)))
            return 0;
        k = dt_match(c, c->w->mon, j, &m, 1);
        if (!k) {
            j += dt_glue(c, j);
            k = j < c->d->n ? dt_match(c, c->w->mon, j, &m, 1) : 0;
        }
        if (!k)
            return 0;
        j += k;
    } else {
        k = dt_match(c, c->w->mon, i, &m, 1);
        if (!k)
            return 0;
        j = i + k;
        j += dt_glue(c, j);
        if (j >= c->d->n || !st_gap_clear(c->d, j - 1) || c->num[j] < 1 || c->num[j] > 31 ||
            dt_sep(c, j, ':') || c->hour[j])
            return 0;
        day = c->num[j];
        j += c->nlen[j];
    }
    if (j < c->d->n) {
        k = dt_is(c, j, "anul") || dt_is(c, j, "din") ||
            dt_is(c, j, "del") || dt_is(c, j, "de");
        y = dt_year(c, j + k, &yl);
        if (y) {
            j += k + yl;
        } else if ((a = dt_next_year(c, j, &yl)) != -9) {
            y = c->now.y + a;
            j += yl;
        }
    }
    for (k = 4; !y && k >= 2; k--)                /* "la anul pe 5 ianuarie" */
        if (i >= k && !(c->used[i - k] & 1) && (a = dt_next_year(c, i - k, &yl)) != -9 &&
            (yl == k || (yl == k - 1 && dt_match(c, c->w->on, i - 1, NULL, 0))))
            y = c->now.y + a;
    if (!y && i > 0 && dt_year(c, i - 1, &yl) && yl == 1) {        /* "2027 marcius 5" */
        y = dt_year(c, i - 1, &yl);
        i--;
        return dt_explicit(c, i, j - i, y, m, day, flags) ? j - i - 1 : 0;
    }
    return dt_explicit(c, i, j - i, y, m, day, flags) ? j - i : 0;
}

/* Adds n units to now. */
static DtHit *dt_shift(DtCtx *c, size_t t0, size_t len, double n, int unit, int bits)
{
    DtHit *h;
    long z = dt_days(c->now.y, c->now.m, c->now.d);
    int y, m, d;

    if (fabs(n) > 5000)
        return NULL;
    if (unit <= DU_HOUR) {
        long mins = c->now.h * 60L + c->now.mi + (long)floor(n * (unit == DU_HOUR ? 60 : 1) + 0.5);
        long dd = mins >= 0 ? mins / 1440 : -((1439 - mins) / 1440);

        h = dt_add(c, t0, len, 3, n < 0 ? 1 : 2);
        if (!h)
            return NULL;
        dt_put_day(h, z + dd);
        mins -= dd * 1440;
        h->h = (int)(mins / 60);
        h->mi = (int)(mins % 60);
        h->open = bits;                           /* both a date and a time */
        return h;
    }
    if (unit <= DU_WEEK) {
        z += (long)(n * (unit == DU_WEEK ? 7 : 1));
    } else {
        long mm = c->now.y * 12L + c->now.m - 1 + (long)floor(n * (unit == DU_YEAR ? 12 : 1));

        y = (int)(mm / 12);
        m = (int)(mm % 12) + 1;
        if (y < 1 || y > 9998)
            return NULL;
        d = c->now.d > dt_mdays(y, m) ? dt_mdays(y, m) : c->now.d;
        z = dt_days(y, m, d);
    }
    h = dt_add(c, t0, len, 1, n < 0 ? 1 : 2);
    dt_put_day(h, z);
    return h;
}

/* "peste 3 zile", "in two weeks", "3 nap mulva", "acum doua zile" at token i.
 * *weeks: for "luni peste doua saptamani". */
static size_t dt_span(const DtCtx *c, size_t i, double *n, int *unit)
{
    const DateWords *w = c->w;
    size_t j = i, k, in, ago;
    double half = 0;

    in = dt_match(c, w->in, i, NULL, 0);
    ago = dt_match(c, w->ago_pre, i, NULL, 0);
    if (ago && ago >= in)
        in = 0;
    else
        ago = 0;
    j += in + ago;
    if (j >= c->d->n || (j > i && !st_gap_clear(c->d, j - 1)))
        return 0;
    if (c->d->L == L_RO && in && dt_is(c, j, "vreo"))
        j++;
    if (j < c->d->n && c->num[j] >= 0 && c->num[j] <= 1000) {
        *n = c->num[j];
        j += c->nlen[j];
        if (c->d->L == L_RO && dt_is(c, j, "de"))
            j++;
    } else if ((k = dt_match(c, w->one, j, NULL, 0)) != 0) {
        *n = 1;
        j += k;
        if ((k = dt_match(c, w->half, j, NULL, 0)) != 0 || (k = dt_match(c, w->quarter, j, NULL, 0)) != 0) {
            *n = dt_match(c, w->half, j, NULL, 0) ? 0.5 : 0.25;
            j += k;
            j += dt_is(c, j, "de");
        }
    } else if ((k = dt_match(c, w->half, j, NULL, 0)) != 0 && in) {
        *n = 0.5;
        j += k;
        j += dt_is(c, j, "de");
        k = dt_match(c, w->one, j, NULL, 0);
        j += k;
    } else if ((k = dt_match(c, w->quarter, j, NULL, 0)) != 0 && in) {
        *n = 0.25;
        j += k;
        j += dt_is(c, j, "de");
    } else if ((in || ago) && c->d->L == L_AR) {
        *n = 1;                                   /* "in a day", duals */
    } else {
        return 0;
    }
    if (j >= c->d->n || !st_gap_clear(c->d, j - 1))
        return 0;
    k = dt_match(c, w->unit, j, unit, 0);
    if (!k && c->d->L == L_AR) {                  /* two days, two weeks ... */
        static const char *const TWO[] = { "\xD8\xAF\xD9\x82\xD9\x8A\xD9\x82\xD8\xAA\xD9\x8A\xD9\x86",
            "\xD8\xB3\xD8\xA7\xD8\xB9\xD8\xAA\xD9\x8A\xD9\x86", "\xD9\x8A\xD9\x88\xD9\x85\xD9\x8A\xD9\x86",
            "\xD8\xA7\xD8\xB3\xD8\xA8\xD9\x88\xD8\xB9\xD9\x8A\xD9\x86", "\xD8\xB4\xD9\x87\xD8\xB1\xD9\x8A\xD9\x86",
            "\xD8\xB3\xD9\x86\xD8\xAA\xD9\x8A\xD9\x86" };
        size_t q;
        char f[80];

        if (st_tokfold(c->d, j, f, sizeof f))
            for (q = 0; q < 6; q++)
                if (strcmp(f, TWO[q]) == 0) {
                    *unit = (int)q + 1;
                    *n = 2;
                    k = 1;
                }
    } else if (!k && (c->d->L == L_TR || c->d->L == L_HU)) {
        k = dt_match(c, w->unit, j, unit, 1);
    }
    if (!k)
        return 0;
    if (*n < 1 && *unit > DU_HOUR)
        return 0;
    j += k;
    /* "o ora si jumatate", "an hour and a half" */
    if (in && j + 1 < c->d->n && st_gap_clear(c->d, j - 1) && *n >= 1 && *unit != DU_DAY) {
        size_t a = dt_match(c, w->past, j, NULL, 0), b;

        if (!a && c->d->L == L_EN && dt_is(c, j, "and"))
            a = 1;
        b = a ? j + a : j;
        b += a ? dt_match(c, w->one, b, NULL, 0) : 0;
        if (a && b < c->d->n && (k = dt_match(c, w->half, b, NULL, 0)) != 0) {
            half = 0.5;
            j = b + k;
        }
    }
    *n += half;
    if (half && *unit == DU_WEEK) {
        *n = *n * 7;
        *unit = DU_DAY;
    }
    if (!in && !ago) {
        if (j >= c->d->n || !st_gap_clear(c->d, j - 1))
            return 0;
        if ((k = dt_match(c, w->post, j, NULL, 0)) != 0) {
            j += k;
        } else if ((k = dt_match(c, w->ago_post, j, NULL, 0)) != 0) {
            j += k;
            *n = -*n;
        } else {
            return 0;
        }
    } else if (ago || (j < c->d->n && (k = dt_match(c, w->ago_post, j, NULL, 0)) != 0 && !in)) {
        *n = -*n;
        j += j < c->d->n ? dt_match(c, w->ago_post, j, NULL, 0) : 0;
    }
    return j - i;
}

/* "saptamana viitoare", "next week", "la prochaine semaine": +1 / 0 / -1 */
static size_t dt_week(const DtCtx *c, size_t i, int *off)
{
    const DateWords *w = c->w;
    size_t k, l, j;
    int v = 0, pre;

    if (i >= c->d->n)
        return 0;
    for (j = i; j < i + 2 && j < c->d->n; j++) {  /* "in", "la", "de" before it */
        for (pre = 0; pre < 3; pre++) {
            const char *q = pre == 0 ? w->next : pre == 1 ? w->last : w->this_;

            if ((k = dt_match(c, q, j, NULL, 0)) != 0 && j + k < c->d->n &&
                st_gap_clear(c->d, j + k - 1) &&
                (l = dt_match(c, w->unit, j + k, &v, 1)) != 0 && v == DU_WEEK) {
                *off = pre == 0 ? 1 : pre == 1 ? -1 : 0;
                return j + k + l - i;
            }
        }
        if ((k = dt_match(c, w->unit, j, &v, 1)) != 0 && v == DU_WEEK && j + k < c->d->n &&
            st_gap_clear(c->d, j + k - 1))
            for (pre = 0; pre < 3; pre++)
                if ((l = dt_match(c, pre == 0 ? w->next : pre == 1 ? w->last : w->this_,
                                  j + k, NULL, 0)) != 0) {
                    *off = pre == 0 ? 1 : pre == 1 ? -1 : 0;
                    return j + k + l - i;
                }
        if (!st_gap_clear(c->d, j))
            break;
    }
    return 0;
}

/* A weekday with "viitoare", "next", "de saptamana viitoare" ... around it. */
static size_t dt_weekday(DtCtx *c, size_t i, int flags)
{
    const DateWords *w = c->w;
    size_t len, j, k, t0 = i;
    long z = dt_days(c->now.y, c->now.m, c->now.d);
    int wd = 0, off = -9, next = 0, last = 0, this_ = 0, u = 0, wrel;
    double n = 0;
    DtHit *h;

    len = dt_match(c, w->day, i, &wd, 0);
    if (!len && !(len = dt_match(c, w->day, i, &wd, 1)))
        return 0;
    if (c->d->L == L_RO && wd == 1 && i > 0 && dt_is(c, i, "luni")) {   /* "3 luni": months */
        size_t p = dt_is(c, i - 1, "de") && i > 1 ? i - 2 : i - 1;

        if (dt_is(c, p, "cateva") || (st_has_digit(c->d, p) && c->num[p] < 0))
            return 0;
        for (j = p > 3 ? p - 3 : 0; j <= p; j++)
            if (c->num[j] >= 0 && j + c->nlen[j] == p + 1 && !(c->used[j] & 3) &&
                st_gap_clear(c->d, p) &&
                /* but "la ora trei luni" */
                (!dt_before(c, w->at, j) || c->num[j] > 24 || dt_is(c, i + 1, "dupa") || dt_is(c, i + 1, "de")))
                return 0;
    }
    if (c->d->L == L_PT && len == 1 && !dt_before(c, "na|em|a|ate|nesta|esta|proxima|para|de", i) &&
        c->d->n > 3 && wd < 6)
        return 0;                                 /* "segunda" = second */
    j = i + len;
    if (j < c->d->n && st_gap_clear(c->d, j - 1)) {
        if ((k = dt_week(c, j, &off)) != 0) {
            j += k;
        } else if ((k = dt_span(c, j, &n, &u)) != 0 && u == DU_WEEK && n == floor(n)) {
            off = (int)n;
            j += k;
        } else if ((k = dt_match(c, w->next, j, NULL, 0)) != 0) {
            next = 1;
            j += k;
        } else if ((k = dt_match(c, w->last, j, NULL, 0)) != 0) {
            last = 1;
            j += k;
        } else if ((k = dt_match(c, w->this_, j, NULL, 0)) != 0) {
            this_ = 1;
            j += k;
        }
    }
    if (off == -9 && !next && !last && !this_) {
        if ((k = dt_before(c, w->next, i)) != 0)
            next = 1;
        else if ((k = dt_before(c, w->last, i)) != 0)
            last = 1;
        else
            for (k = 4; k >= 2; k--) {            /* "saptamana viitoare luni" */
                size_t l;

                wrel = -9;
                if (i < k || (c->used[i - k] & 1) || !st_gap_clear(c->d, i - 1) ||
                    !(l = dt_week(c, i - k, &wrel)))
                    continue;
                if (l == k || (l == k - 1 && dt_match(c, w->on, i - 1, NULL, 0))) {
                    off = wrel;
                    break;
                }
            }
        if (next || last || off != -9)
            t0 = i - k;
    }
    h = dt_add(c, t0, j - t0, 1, 2);
    if (off != -9) {
        z += off * 7L + wd - c->now.wd;
    } else if (last) {
        z -= (c->now.wd - wd + 6) % 7 + 1;
    } else if (next && (c->d->L == L_RO || c->d->L == L_EN) &&
               !(c->d->L == L_RO && dt_is(c, j - 1, "urmatoare"))) {
        z += 7 + wd - c->now.wd;                  /* the one of next week */
    } else if ((flags & DT_PAST) && !next && !this_) {
        z -= (c->now.wd - wd + 7) % 7;
    } else {
        int add = (wd - c->now.wd + 7) % 7;

        z += add ? add : this_ ? 0 : 7;
    }
    dt_put_day(h, z);
    if (h && z < dt_days(c->now.y, c->now.m, c->now.d))
        h->tier = 1;
    return j - i;
}

/* "pe 5", "le 10", "the 10th", "10-en": a day of this month or the next one. */
static size_t dt_day_only(DtCtx *c, size_t i, int flags, int bare)
{
    const StDoc *d = c->d;
    size_t j, pre, l, glue;
    int day = c->num[i], y = c->now.y, m = c->now.m, off = -9, ord = 0, u = 0, v = 0;
    const char *rest = "";
    size_t nd = 0;
    char f[80];
    DtHit *h;

    if (day < 1 || day > 31 || (c->used[i] & 3) || c->hour[i])
        return 0;
    if (i > 0 && (c->num[i - 1] >= 0) && c->nlen[i - 1] == 1 && st_has_digit(d, i))
        return 0;                                 /* "5 000", "10 30" */
    pre = dt_before(c, c->w->on, i);
    if (dt_digits(c, i, &nd, &rest) >= 0) {
        ord = d->t[i].len > nd;                   /* 10th, 1er */
        if (ord && !(st_tokfold(d, i, f, sizeof f) && (d->L == L_EN || d->L == L_FR || d->L == L_NL)))
            return 0;
        if (ord && (strstr(f, "am") || strstr(f, "pm") || strchr(f, 'h') == f + nd))
            return 0;
    } else {
        ord = dt_match(c, c->w->num, i, &v, 0) != 0 && v == day;
        if (ord && !pre && d->L != L_HU)
            return 0;
    }
    j = i + c->nlen[i];
    if (d->L == L_HU && j < d->n && dt_sep(c, j - 1, '-') && st_tokfold(d, j, f, sizeof f) &&
        (strcmp(f, "en") == 0 || strcmp(f, "an") == 0 || strcmp(f, "e") == 0 ||
         strcmp(f, "ere") == 0 || strcmp(f, "ara") == 0)) {
        ord = 1;
        j++;
    }
    if (d->L == L_TR && pre && j < d->n && !st_gap_plain(d, j - 1))
        j += d->t[j].len <= 4 && d->text[d->t[j].off - 1] == '\'';
    if (!pre && !bare && !(d->L == L_HU && ord))
        return 0;
    if (d->L == L_EN && !ord && !bare)
        return 0;
    /* "10 luna viitoare", "5 ale lunii", "10 next month" */
    glue = j < d->n ? dt_glue(c, j) : 0;
    for (l = j; l < d->n && l <= j + glue && l < j + 4; l++) {
        size_t a, b;

        if (!st_gap_clear(d, l - 1))
            break;
        a = dt_match(c, c->w->unit, l, &u, 1);
        if (!a && dt_is(c, l, "luna")) {
            a = 1;
            u = DU_MONTH;
        }
        if (a && u == DU_MONTH && l + a < d->n) {
            if ((b = dt_match(c, c->w->next, l + a, NULL, 0)) != 0)
                off = 1;
            else if ((b = dt_match(c, c->w->last, l + a, NULL, 0)) != 0)
                off = -1;
            else if ((b = dt_match(c, c->w->this_, l + a, NULL, 0)) != 0)
                off = 0;
            if (off != -9) {
                j = l + a + b;
                break;
            }
        }
        if ((b = dt_match(c, c->w->next, l, NULL, 0)) != 0 && l + b < d->n &&
            dt_match(c, c->w->unit, l + b, &u, 1) && u == DU_MONTH) {
            off = 1;
            j = l + b + 1;
            break;
        }
    }
    if (off == -9 && glue && (dt_is(c, j + glue - 1, "lunii")))
        j += glue;
    else if (off == -9 && j < d->n && st_gap_clear(d, j - 1)) {     /* what is counted? */
        const BasicWord *bw = find_word_lang(d->L, d->text + d->t[j].off, d->t[j].len, NULL);

        if (!st_tokfold(d, j, f, sizeof f) || in_list(ST_MONEY, f) || c->num[j] >= 0 ||
            dt_match(c, c->w->unit, j, NULL, 1))
            return 0;
        if (bw && (bw->part_of_speach & BASIC_WORD_NOUN) && !is_function_text(f) &&
            !in_list(FN_LANG[d->L], f) && !dt_match(c, c->w->at, j, NULL, 0) &&
            !dt_match(c, c->w->am, j, NULL, 0) && !dt_match(c, c->w->eve, j, NULL, 0) &&
            !dt_match(c, c->w->day, j, NULL, 0) && !entry_is_stopword(bw) &&
            !(bw->part_of_speach & BASIC_WORD_VERB))
            return 0;
    }
    if (off != -9) {
        m += off;
    } else if ((flags & DT_PAST) ? day > c->now.d : day < c->now.d) {
        m += (flags & DT_PAST) ? -1 : 1;
    }
    y += m > 12 ? 1 : m < 1 ? -1 : 0;
    m = m > 12 ? m - 12 : m < 1 ? m + 12 : m;
    if (day > dt_mdays(y, m)) {
        if (off != -9 || (flags & DT_PAST))
            return 0;
        m = m == 12 ? 1 : m + 1;                  /* "pe 31": the month that has it */
    }
    h = dt_add(c, i, j - i, 1, 3);
    if (h) {
        h->y = y;
        h->m = m;
        h->d = day;
        h->open = off == -9;
    }
    return j - i;
}

static int dt_scan_dates(DtCtx *c, int flags, int bare)
{
    const StDoc *d = c->d;
    size_t i, k, l;
    int v = 0, u = 0, off = 0;
    double n;

    for (i = 0; i < d->n; i++)                    /* explicit dates first */
        if (!c->used[i] && ((k = dt_numeric(c, i, flags)) != 0 || (k = dt_named(c, i, flags)) != 0))
            i += k - 1;
    for (i = 0; i < d->n; i++) {
        if (c->used[i])
            continue;
        if (d->L == L_RO && dt_is(c, i, "sfarsitul") && dt_is(c, i + 1, "lunii")) {
            DtHit *h = dt_add(c, i, 2, 1, 3);

            dt_put_day(h, dt_days(c->now.y, c->now.m, dt_mdays(c->now.y, c->now.m)));
            i++;
            continue;
        }
        l = dt_match(c, c->w->rel, i, &v, 0);
        if (!l)
            l = dt_match(c, c->w->rel, i, &v, 1);
        if (l && d->L == L_DE && v == 1 && l == 1 &&     /* "am Morgen", "heute morgen" */
            (dt_before(c, "am|jeden|guten|heute|diesen", i)))
            l = 0;
        if (l && d->L == L_ES && v == 1 && l == 1 && dt_before(c, "la|esta|cada", i))
            l = 0;
        if (l && d->L == L_NL && v == 1 && l == 1 && dt_before(c, "goede", i))
            l = 0;
        if (l) {
            dt_put_day(dt_add(c, i, l, 1, v < 0 ? 1 : 2),
                       dt_days(c->now.y, c->now.m, c->now.d) + v);
            i += l - 1;
            continue;
        }
        l = dt_span(c, i, &n, &u);
        if (l && dt_shift(c, i, l, n, u, 1)) {
            i += l - 1;
            continue;
        }
        l = dt_weekday(c, i, flags);
        if (l) {
            i += l - 1;
            continue;
        }
        l = dt_week(c, i, &off);                  /* a week is no date */
        if (l && i + l < d->n && dt_match(c, c->w->day, i + l, NULL, 0) == 0)
            i += l - 1;
    }
    for (i = 0; i < d->n; i++)
        if (!c->used[i] && c->num[i] >= 0 && (l = dt_day_only(c, i, flags, bare)) != 0)
            i += l - 1;
    /* "de pe 5 pana pe 10 ianuarie": the month of the second one */
    for (k = 0; k < c->n; k++)
        if (c->a[k].open == 1 && c->a[k].tier == 3)
            for (l = 0; l < c->n; l++)
                if (!c->a[l].open && c->a[l].tier == 3 && c->a[l].t0 > c->a[k].t1 &&
                    c->a[l].t0 - c->a[k].t1 <= 4 && c->a[k].d <= c->a[l].d) {
                    c->a[k].y = c->a[l].y;
                    c->a[k].m = c->a[l].m;
                    c->a[k].open = 0;
                }
    return 0;
}

/* The part of the day around tokens [a, b]: 1 morning, 2 afternoon, 3 evening,
 * 4 night, 0 none. *end: last token when it follows the hour. */
static int dt_daypart(const DtCtx *c, size_t a, size_t b, size_t *end)
{
    const char *const W[4] = { c->w->am, c->w->pm, c->w->eve, c->w->night };
    size_t i, l, bl = 0;
    int p, r = 0;

    for (i = b + 1; i <= b + 2 && i < c->d->n && st_gap_plain(c->d, i - 1) && !r; i++)
        for (p = 0; p < 4; p++)
            if ((l = dt_match(c, W[p], i, NULL, 0)) > bl) {
                bl = l;
                r = p + 1;
                *end = i + l - 1;
            }
    if (r)
        return r;
    for (i = a > 5 ? a - 5 : 0; i < a; i++)
        for (p = 0; p < 4; p++)
            if ((l = dt_match(c, W[p], i, NULL, 0)) > bl && i + l <= a) {
                bl = l;
                r = p + 1;
            }
    return r;
}

static void dt_put_time(DtCtx *c, size_t t0, size_t t1, int h, int mi, int exact, int said)
{
    size_t e = t1;
    int p;
    DtHit *x;

    if (h > 24 || mi < 0 || mi > 59 || h < 0)
        return;
    p = dt_daypart(c, t0, t1, &e);
    if (p == 1)
        h = h == 12 ? 0 : h;
    else if (p == 2)
        h = h < 12 ? h + 12 : h;
    else if (p == 3)
        h = h == 12 ? 0 : h >= 4 && h < 12 ? h + 12 : h;
    else if (p == 4)
        h = h == 12 ? 0 : h >= 8 && h < 12 ? h + 12 : h;
    else if (!exact && said >= 1 && said <= 6)
        h += 12;                                  /* "la 3": in the afternoon */
    x = dt_add(c, t0, e - t0 + 1, 2, 2);
    if (x) {
        x->h = h % 24;
        x->mi = mi;
    }
}

/* Minutes that follow the hour: "si jumatate", "fara un sfert", "30", "past" */
static size_t dt_minutes(const DtCtx *c, size_t j, int range, int *mi)
{
    const DateWords *w = c->w;
    size_t k, l, i = j;
    int to = 0, link = 0, v = 0;
    char f[80];

    if (j >= c->d->n || !st_gap_clear(c->d, j - 1))
        return 0;
    if (c->d->L != L_EN && c->d->L != L_DE && c->d->L != L_NL && c->d->L != L_SV) {
        if ((k = dt_match(c, w->to, i, NULL, 0)) != 0) {
            to = 1;
            i += k;
        } else if ((k = dt_match(c, w->past, i, NULL, 0)) != 0) {
            link = 1;
            i += k;
        }
    }
    if (i >= c->d->n)
        return 0;
    if (c->d->L == L_AR && to) {
        if (st_tokfold(c->d, i, f, sizeof f) && strstr(f, "\xD8\xB1\xD8\xA8\xD8\xB9")) {
            *mi = -15;
            return i + 1 - j;
        }
        return 0;
    }
    if ((k = dt_match(c, w->half, i, NULL, 0)) != 0 && !to && c->d->L != L_DE &&
        c->d->L != L_NL && c->d->L != L_SV && c->d->L != L_HU) {
        *mi = 30;
        return i + k - j;
    }
    l = i;
    if ((k = dt_match(c, w->quarter, i, NULL, 0)) != 0 && c->d->L != L_EN) {
        *mi = to ? -15 : 15;
        return i + k - j;
    }
    if (c->num[l] >= 1 && c->num[l] <= 59 && !range && !(c->used[l] & 1)) {
        v = c->num[l];
        i = l + c->nlen[l];
        if (dt_is(c, i, "de"))
            i++;
        if (i < c->d->n && st_gap_clear(c->d, i - 1) && !(c->used[i] & 1)) {
            int u = 0;

            k = dt_match(c, w->unit, i, &u, 0);
            if (k && u == DU_MIN) {
                i += k;
            } else if (k || (st_tokfold(c->d, i, f, sizeof f) && in_list(ST_MONEY, f)) || c->num[i] >= 0) {
                return 0;
            } else if (dt_is(c, i - 1, "de")) {
                i--;
            }
        }
        if (!to && !link && v < 10 && !(dt_digits(c, l, &k, NULL) >= 0 && k == 2))
            return 0;                             /* "la 10 5" */
        *mi = to ? -v : v;
        return i - j;
    }
    return 0;
}

static int dt_scan_times(DtCtx *c, int bare)
{
    static const char *const RANGE[] = { "intre", "between", "entre", "zwischen", "tussen",
                                         "mellan", NULL };
    const StDoc *d = c->d;
    const DateWords *w = c->w;
    size_t i, j, k, l;
    char f[80];

    for (i = 0; i < d->n; i++) {
        const char *rest = NULL;
        size_t nd = 0, nd2 = 0, t0 = i;
        int h = 0, mi = 0, v, cue = 0, strong = 0, range = 0;

        if (c->used[i] & 3)
            continue;
        if ((k = dt_match(c, w->pm, i, NULL, 0)) != 0) {     /* "dupa pranz" is no noon */
            i += k - 1;
            continue;
        }
        if ((k = dt_match(c, w->midnight, i, NULL, 0)) != 0) {
            dt_put_time(c, i, i + k - 1, 0, 0, 1, h);
            i += k - 1;
            continue;
        }
        if ((k = dt_match(c, w->noon, i, NULL, 0)) != 0) {
            DtHit *x = dt_add(c, i, k, 2, 2);

            if (x)
                x->h = 12;
            i += k - 1;
            continue;
        }
        h = dt_digits(c, i, &nd, &rest);
        if (h >= 0 && nd <= 2 && d->t[i].len == nd && (dt_sep(c, i, ':') || dt_sep(c, i, '.'))) {
            v = dt_digits(c, i + 1, &nd2, NULL);
            if (nd2 == 2 && v < 60 && h <= 24 &&
                (dt_sep(c, i, ':') || dt_before(c, w->at, i) || dt_match(c, w->oclock, i + 2, NULL, 0))) {
                j = i + 1;
                if (nd2 < d->t[i + 1].len) {      /* 10:30pm */
                    const char *s = d->text + d->t[i + 1].off + nd2;

                    h += (*s == 'p' || *s == 'P') && h < 12 ? 12 : 0;
                    nd = 2;
                }
                if (dt_sep(c, j, ':') && dt_digits(c, j + 1, &nd2, NULL) >= 0 && nd2 == 2)
                    j++;
                l = j + 1 < d->n ? dt_match(c, w->oclock, j + 1, NULL, 0) : 0;
                j += l;
                dt_put_time(c, i, j, h, v, nd == 2, h);
                i = j;
                continue;
            }
        }
        if (h >= 0 && nd <= 2 && d->t[i].len > nd) {         /* 3pm, 10h30, 18h */
            size_t rl = d->t[i].len - nd;

            if (rl == 2 && (rest[1] == 'm' || rest[1] == 'M') && strchr("aApP", *rest) && h <= 12) {
                h = h % 12 + (*rest == 'p' || *rest == 'P' ? 12 : 0);
                dt_put_time(c, i, i, h, 0, 1, h);
                continue;
            }
            if ((*rest == 'h' || *rest == 'H') && (rl == 1 || (rl == 3 && st_is_ad(rest[1])))) {
                mi = rl == 3 ? (rest[1] - '0') * 10 + (rest[2] - '0') : 0;
                dt_put_time(c, i, i, h, mi, 1, h);
                continue;
            }
        }
        /* "halb elf", "half past ten", "quarter to ten", "tien over drie" */
        if ((k = dt_match(c, w->half, i, NULL, 0)) != 0 || (l = dt_match(c, w->quarter, i, NULL, 0)) != 0 ||
            c->num[i] >= 1 || dt_match(c, w->to, i, NULL, 0)) {
            int half = k != 0, q = 0, dir = 0;

            j = i + k;
            if (!half && (l = dt_match(c, w->to, i, NULL, 0)) != 0 && d->L == L_HU) {
                q = 15;                           /* haromnegyed */
                dir = -1;
                j = i + l;
            } else if (!half && (l = dt_match(c, w->quarter, i, NULL, 0)) != 0) {
                q = 15;
                j = i + l;
            } else if (!half && c->num[i] >= 1 && c->num[i] < 60) {
                q = c->num[i];
                j = i + c->nlen[i];
                if (j < d->n && dt_match(c, w->unit, j, &v, 0) && v == DU_MIN)
                    j++;
            }
            if (j < d->n && (half || q) && st_gap_clear(d, j - 1) &&
                (d->L == L_EN || d->L == L_DE || d->L == L_NL || d->L == L_SV || d->L == L_HU ||
                 (d->L == L_PT && q))) {
                if (d->L == L_HU) {
                    dir = dir ? dir : half ? -2 : q == 15 && dt_match(c, w->quarter, i, NULL, 0) ? -3 : 0;
                } else if (d->L == L_PT) {
                    if (dt_is(c, j, "para") && dt_is(c, j + 1, "as")) {
                        dir = -1;
                        j += 2;
                    }
                } else if (half && d->L != L_EN) {
                    dir = -2;                     /* half of the hour before */
                } else if ((l = dt_match(c, w->to, j, NULL, 0)) != 0 && !half) {
                    dir = -1;
                    j += l;
                } else if ((l = dt_match(c, w->past, j, NULL, 0)) != 0) {
                    dir = half ? 2 : 1;
                    j += l;
                } else if (half) {
                    dir = 2;                      /* "half ten" */
                }
                if (dir && j < d->n && c->num[j] >= 1 && c->num[j] <= 24 &&
                    !dt_match(c, w->unit, j + c->nlen[j], &v, 0)) {
                    size_t j0 = j;

                    h = c->num[j];
                    mi = dir == 2 ? 30 : dir == 1 ? q : 0;
                    if (dir < 0) {
                        mi = dir == -1 ? 60 - q : dir == -2 ? 30 : 15;
                        h = h == 1 ? 12 : h - 1;
                    }
                    j += c->nlen[j] - 1;
                    if (j + 1 < d->n && (l = dt_match(c, w->oclock, j + 1, NULL, 0)) != 0)
                        j += l;
                    dt_put_time(c, i, j, h, mi, 0, c->num[j0]);
                    i = j;
                    continue;
                }
            }
        }
        h = c->num[i];
        if (h < 0 || h > 24)
            continue;
        k = dt_before(c, w->at, i);
        strong = c->hour[i];                      /* "onda", "tizkor" */
        cue = k != 0;
        if (k) {
            t0 = i - k;
            strong |= !(d->L == L_RO && k == 1 && (dt_is(c, i - 1, "la") || dt_is(c, i - 1, "spre") ||
                                                   dt_is(c, i - 1, "dupa")));
        }
        for (l = 1; l <= 3 && l <= i; l++)
            if (st_tokfold(d, i - l, f, sizeof f) && in_list(RANGE, f)) {
                range = 1;
                t0 = i - l;
            }
        j = i + c->nlen[i];
        if (d->L == L_TR && j < d->n && d->text[d->t[j].off - 1] == '\'' && d->t[j].len <= 4)
            j++;                                  /* 10'da */
        if (d->L == L_EN && dt_is(c, i, "one") && !k)
            continue;
        if (j < d->n && st_gap_clear(d, j - 1) && (l = dt_match(c, w->oclock, j, NULL, 0)) != 0) {
            int u = 0;

            /* "ora 10 ore"; "3 ore" alone is a length of time */
            if (dt_match(c, w->unit, j, &u, 0) == 0 || cue || d->L == L_FR || d->L == L_HU || d->L == L_NL ||
                (d->L == L_DE && !u)) {
                strong = 1;
                j += l;
            }
        }
        l = dt_minutes(c, j, range, &mi);
        if (l && (cue || strong || mi == 30 || mi == 15 || mi == -15 || range)) {
            size_t e = 0;

            j += l;
            strong = 1;
            if (j < d->n && (e = dt_match(c, w->oclock, j, NULL, 0)) != 0 && d->L != L_RO)
                j += e;
        } else {
            mi = 0;
        }
        if (!strong) {
            size_t e = 0;

            if (dt_daypart(c, i, j - 1, &e) && e)
                strong = 1;
            else if (c->n && dt_daypart(c, i, j - 1, &e) && cue)
                strong = 1;
        }
        if (!strong && !cue && !range && !bare)
            continue;
        if (!strong && j < d->n && st_gap_clear(d, j - 1) && !(c->used[j] & 1) &&
            !dt_week(c, j, &v)) {                 /* "la 10 zile" */
            const BasicWord *bw = find_word_lang(d->L, d->text + d->t[j].off, d->t[j].len, NULL);

            if (!st_tokfold(d, j, f, sizeof f) || in_list(ST_MONEY, f) ||
                dt_match(c, w->unit, j, NULL, 0) || st_has_digit(d, j) ||
                (bw && (bw->part_of_speach & BASIC_WORD_NOUN) && !is_function_text(f) &&
                 !in_list(FN_LANG[d->L], f) && !entry_is_stopword(bw) &&
                 !(bw->part_of_speach & BASIC_WORD_VERB)))
                continue;
            if (d->L == L_RO && dt_is(c, j, "la") && dt_is(c, j + 1, "suta"))
                continue;
        }
        if (mi < 0) {
            mi += 60;
            h = h <= 1 ? h + 11 : h - 1;
        }
        dt_put_time(c, t0, j - 1, h, mi, dt_digits(c, i, &nd, NULL) >= 0 && nd == 2 && h < 10, c->num[i]);
        i = j - 1;
    }
    return 0;
}

/* Value of a "@data" / "@ora" key: malloc'd ISO text, NULL = not in the text.
 * bare: it is all that was asked for, so "10" alone is an answer. */
static char *dt_find(StCtx *x, const StKey *key, const DtNow *now, const StHit *cue, int bare,
                     int fix)
{
    StDoc *d = x->raw;
    DtCtx c;
    const DtHit *best = NULL;
    long today = dt_days(now->y, now->m, now->d);
    double bs = 0;
    size_t i;
    char b[32];
    char *r = NULL;
    int want = key->dt & (DT_DATE | DT_TIME);

    memset(&c, 0, sizeof c);
    c.d = d;
    c.w = &DATE_WORDS[d->L];
    c.now = *now;
    if (!d->n)
        return NULL;
    c.used = (unsigned char *)calloc(d->n + 4, 1);
    c.nlen = (unsigned char *)calloc(d->n + 4, 1);
    c.hour = (unsigned char *)calloc(d->n + 4, 1);
    c.num = (int *)malloc((d->n + 4) * sizeof *c.num);
    if (!c.used || !c.nlen || !c.hour || !c.num || dt_numbers(&c))
        goto done;
    dt_scan_dates(&c, key->dt, bare && want == DT_DATE);
    if (want == DT_TIME) {
        size_t w = 0;

        for (i = 0; i < c.n; i++)                 /* "peste doua ore" */
            if (c.used[c.a[i].t0] == 3)
                c.a[w++] = c.a[i];
        c.n = w;
        dt_scan_times(&c, bare);
    }
    for (i = 0; i < c.n; i++) {
        const DtHit *h = &c.a[i];
        double s = h->tier;
        size_t e = cue->start + cue->len;

        if (st_tok_claimed(x, d, h->t0) && d->claim[h->t0] != 2)
            continue;
        if (want == DT_DATE) {
            long z = dt_days(h->y, h->m, h->d);

            if (((key->dt & DT_FUTURE) && z < today) || ((key->dt & DT_PAST) && z > today))
                continue;
            if (key->dt & DT_PAST)
                s = h->tier == 3 ? 3 : 2;
        }
        if (h->neg)
            s -= 10;
        if (cue->ok && h->t0 >= cue->start && h->t0 <= e + PHRASE_STRUCT_NEAR)
            s += 5 - 0.1 * (double)(h->t0 > e ? h->t0 - e : 0);
        if (fix && !h->neg)
            s += 0.5 * (double)i + 3;             /* "marti, ba nu, joi" */
        if (!best || s > bs) {
            best = h;
            bs = s;
        }
    }
    if (best && best->neg)
        best = NULL;
    if (best) {
        if (want == DT_DATE)
            snprintf(b, sizeof b, "%04d-%02d-%02d", (unsigned)best->y % 10000u, (unsigned)best->m % 100u,
                     (unsigned)best->d % 100u);
        else
            snprintf(b, sizeof b, "%02u:%02u", (unsigned)best->h % 100u, (unsigned)best->mi % 100u);
        r = st_dup(b, strlen(b));
        for (i = best->t0; i <= best->t1 && i < d->n; i++)
            d->claim[i] |= c.used[best->t0] == 3 ? 2 : 1;
    }
done:
    free(c.used);
    free(c.nlen);
    free(c.hour);
    free(c.num);
    return r;
}

char *phrase_structurize_known(const char *json, const char *text, const char *lang,
                               int flags, const char *known)
{
    StKey *keys = NULL;
    size_t nk = 0, k, i, nctx = 0;
    char lc[8];
    StCtx c;
    StDoc *raw = NULL, *cor = NULL;
    char *fixed = NULL, *out = NULL;
    const char **ctx = NULL;
    StNums nums;
    int nums_ok = 0, nums_list = 0, any_missing = 0;
    int asked, amends;
    size_t kk, nmiss = 0, nstr = 0, nnum = 0, npers = 0, ndt = 0, only = 0;
    int now_ok = 0;
    DtNow now;
    Lang ask;                      /* language of "please_clarify" */
    SBuf sb;

    memset(&c, 0, sizeof c);
    memset(&nums, 0, sizeof nums);
    memset(&sb, 0, sizeof sb);
    pc_init();
    if (!json)
        return NULL;
    if (!text)
        text = "";
    if (st_parse_template(json, &keys, &nk))
        return NULL;
    asked = st_read_known(known, keys, nk);
    for (k = 0; k < nk; k++)
        if (!keys[k].had) {
            nmiss++;
            nstr += keys[k].type == ST_STRING && !keys[k].person;    /* "strada Cluj 5" */
            nnum += keys[k].type == ST_NUMBER;
            npers += keys[k].person != 0;
            ndt += keys[k].type == ST_DATE;
            only = k;
        }

    if (!lang || !lang[0] || (lower(lang[0]) == 'a' && word_equals(lang, strlen(lang), "auto")))
        lang = NULL;
    strncpy(lc, lang ? lang : phrase_detect_language(text), sizeof lc - 1);
    lc[sizeof lc - 1] = 0;
    ask = lang_from_code(lc);
    {
        static const char *const CODE[L_COUNT] = { "en", "ro", "fr", "de", "es", "hu",
                                                   "sv", "tr", "nl", "pt", "ar" };
        strncpy(lc, CODE[lang_from_code(lc)], sizeof lc - 1);
    }

    raw = st_doc_new(text, lc);
    if (!raw)
        goto done;
    if (flags & (PHRASE_STRUCT_NUM_TRANSLATE | PHRASE_STRUCT_NUM_CONCAT |
                 PHRASE_STRUCT_NUM_ARRAY))
        st_fuzzy_init(raw);
    sb_add(&c.words, " ");

    /* what the speech recogniser may have misheard is corrected against the
     * values that can be expected */
    for (k = 0; k < nk; k++) {
        nctx += keys[k].cue.n + 1;
        for (i = 0; i < keys[k].nopt; i++)
            nctx += keys[k].opt[i].ex.n + 1;
    }
    ctx = (const char **)calloc(nctx + 1, sizeof *ctx);
    if (ctx) {
        size_t m = 0, o;

        for (k = 0; k < nk; k++) {
            for (o = 0; o < keys[k].cue.n; o++)
                ctx[m++] = keys[k].cue.v[o];
            for (i = 0; i < keys[k].nopt; i++) {
                ctx[m++] = keys[k].opt[i].val;
                for (o = 0; o < keys[k].opt[i].ex.n; o++)
                    ctx[m++] = keys[k].opt[i].ex.v[o];
            }
        }
        ctx[m] = NULL;
        if (!lang && raw->n < 3) {   /* "500", "da": the template tells more */
            SBuf all;

            memset(&all, 0, sizeof all);
            for (k = 0; k < m; k++)
                if (ctx[k]) {
                    sb_add(&all, ctx[k]);
                    sb_add(&all, ". ");
                }
            if (all.p && !all.err)
                ask = lang_from_code(phrase_detect_language(all.p));
            free(all.p);
        }
        fixed = phrase_correct(text, lc, ctx, 0);
    }
    if (fixed && strcmp(fixed, text) != 0) {
        cor = st_doc_new(fixed, lc);
        if (!cor)
            goto done;
    }
    c.raw = raw;
    c.cor = cor ? cor : raw;

    /* a template of nothing but the name, or one place, day or hour, is a question
     * already asked: "Popescu", "10" are answers on the first call too */
    if (!asked && raw->n <= 4 && nk && nmiss == nk &&
        (npers == nk || (nk == 1 && (keys[0].type == ST_NAME || keys[0].type == ST_DATE))))
        asked = 1;
    amends = asked && st_corrects(raw);

    /* dates and times first: their numbers belong to nothing else */
    for (kk = 0; kk < 2 * nk; kk++) {
        StKey *key = &keys[k = kk % nk];
        size_t open = 0;
        StHit cue;
        char *v;

        if (key->type != ST_DATE || key->had != (kk >= nk))
            continue;
        if (!now_ok) {
            dt_now(known, &now);
            now_ok = 1;
        }
        for (i = 0; i < nk; i++)
            open += keys[i].type == ST_DATE && !keys[i].had && keys[i].dt == key->dt;
        if (key->had && open)
            continue;
        cue = st_find_cue(raw, key, 1);
        v = dt_find(&c, key, &now, &cue,
                    asked && !key->had && (nmiss == 1 || (raw->n <= 3 && open == 1 && ndt == 1)),
                    st_corrects(raw));
        if (v) {
            free(key->rstr);
            key->rstr = v;
            key->rtype = 0;
            key->found = 1;
        }
    }

    /* pass 1: values chosen by their meaning (enumerations, lists, flags).
     * The missing keys choose first; a value that is known changes only when
     * the text says so. */
    for (kk = 0; kk < 2 * nk; kk++) {
        StKey *key = &keys[k = kk % nk];
        StDoc *d = c.cor;

        if (key->had != (kk >= nk))
            continue;

        if (key->person && key->had) {
            /* a known name changes when the text says so: "nu, ma numesc ...",
             * "prenumele este Vasile" */
            char *v = st_find_person(&c, raw, amends && raw->n <= 4, key->person);
            size_t at = c.pers[0];

            if (v && (amends || (at > 0 && st_gap_clear(raw, at - 1) && st_name_lead(raw, at - 1)))) {
                free(key->rstr);
                key->rstr = v;
                key->rtype = 0;
            } else {
                free(v);
            }
        } else if (key->person) {
            char *v = st_find_person(&c, raw, asked && (npers == nmiss || raw->n <= 3), key->person);

            if (v) {
                key->rstr = v;
                key->rtype = 0;
                key->found = 1;
            }
        } else if (key->type == ST_NAME) {
            char *v = st_find_name(&c, raw, key, asked, amends, nstr);

            if (v) {
                free(key->rstr);
                key->rstr = v;
                key->rtype = 0;
                key->found = 1;
            }
        } else if (key->type == ST_ENUM) {
            StHit cue = st_find_cue(d, key, 1), bh;
            double bs = 0;
            int bi = -1;

            memset(&bh, 0, sizeof bh);
            bi = st_in_range(&c, raw, key, flags, &bh);
            for (i = bi < 0 ? 0 : key->nopt; i < key->nopt; i++) {
                StHit h = st_find_opt(d, &key->opt[i]);
                double sc;

                if (!h.ok)
                    continue;
                if (key->had && (st_tok_claimed(&c, d, h.start) ||
                                 !(amends || nstr == 0 ||
                                   (cue.ok && cue.score >= PHRASE_STRUCT_THRESHOLD &&
                                    st_dist(&cue, &h) <= PHRASE_STRUCT_NEAR))))
                    continue;
                if (key->had && st_negated(d, h.start, h.len) &&
                    strcmp(key->opt[i].val, key->rstr) == 0)
                    continue;                     /* "nu Constanta, Cluj" */
                sc = h.score;
                if (cue.ok && st_dist(&cue, &h) <= PHRASE_STRUCT_NEAR)
                    sc += 0.10;
                if (bi < 0 || sc > bs) {
                    bi = (int)i;
                    bs = sc;
                    bh = h;
                }
            }
            if (bi < 0 && !key->had && cue.ok && cue.score >= PHRASE_STRUCT_THRESHOLD) {
                for (i = 0; i < key->nopt; i++)        /* "other" */
                    if (st_is_other(key->opt[i].val)) {
                        bi = (int)i;
                        break;
                    }
            }
            if (bi >= 0) {
                key->found = 1;
                key->rtype = 0;
                free(key->rstr);
                key->rstr = st_dup(key->opt[bi].val, strlen(key->opt[bi].val));
                if (bh.ok)
                    st_claim(&c, bh.score > 1.0 ? raw : d, bh.start, bh.len);
            }
        } else if (key->type == ST_ARRAY) {
            if (!key->rsel)
                key->rsel = (unsigned char *)calloc(key->nopt + 1, 1);
            for (i = 0; i < key->nopt && key->rsel; i++) {
                StHit h = st_find_opt(d, &key->opt[i]);
                int no = h.ok && st_negated(d, h.start, h.len) && !st_out_of_order(d, &h) &&
                         !st_opt_neg(d, &key->opt[i]);

                if (h.ok && key->had && no) {
                    key->rsel[i] = 0;             /* no longer wanted */
                    key->found = memchr(key->rsel, 1, key->nopt) != NULL;
                } else if (h.ok && !no) {
                    key->rsel[i] = 1;
                    key->found = 1;
                    key->rtype = 3;
                    st_claim(&c, d, h.start, h.len);
                }
            }
        } else if (key->type == ST_BOOL) {
            StHit best;
            const char *bexpr = NULL;
            size_t ne = key->cue.n ? key->cue.n : 1;

            memset(&best, 0, sizeof best);
            for (i = 0; i < ne; i++) {
                const char *e = key->cue.n ? key->cue.v[i] : key->label;
                StHit h = st_find(d, e);

                if (h.ok && (!best.ok || h.score > best.score)) {
                    best = h;
                    bexpr = e;
                }
            }
            if (best.ok && best.score >= PHRASE_STRUCT_FLAG_THRESHOLD) {
                key->found = 1;
                key->rtype = 2;
                key->rbool = (st_expr_has_neg(d, bexpr) || !st_negated(d, best.start, best.len)) ? 1 : 0;
                st_claim(&c, d, best.start, best.len);
            }
        }
    }

    /* pass 2: values read from the words around the key (numbers, names). Known
     * keys go first here: they only take what the text gives them by name
     * ("suma este 600"), which must not go to the age that is still open. */
    for (kk = 0; kk < 3 * nk; kk++) {
        StKey *key = &keys[k = kk % nk];
        /* an amount of money is one number, never all of them joined ("5000 de lei
         * pe 5 ani"); it is taken before the rest is */
        int amount = key->type == ST_NUMBER && (flags & PHRASE_STRUCT_NUM_CONCAT) &&
                     !(flags & PHRASE_STRUCT_NUM_ARRAY) && st_key_money(key);

        if (key->had != (kk < nk) || (!key->had && amount != (kk < 2 * nk)))
            continue;

        if (key->type == ST_NUMBER) {
            StHit cue;
            const StNum *nm;
            int old;
            int listmode = (flags & (PHRASE_STRUCT_NUM_CONCAT | PHRASE_STRUCT_NUM_ARRAY)) != 0 &&
                           !amount;

            if (nums_ok && nums_list != listmode) {
                free(nums.a);
                memset(&nums, 0, sizeof nums);
                nums_ok = 0;
            }
            nums_list = listmode;
            if (!nums_ok) {
                if (st_find_numbers(c.raw, &nums, listmode))
                    goto done;
                nums_ok = 1;
            }
            if (listmode && key->had)
                continue;
            if (listmode) {                       /* every number of the text */
                SBuf cat;
                size_t q;

                memset(&cat, 0, sizeof cat);
                for (q = 0; q < nums.n; q++)      /* before "doi" claims the next "doi" */
                    nums.a[q].mul = st_tok_claimed(&c, c.raw, nums.a[q].t0) ? -1.0 : 1.0;
                for (q = 0; q < nums.n; q++) {
                    const StTok *t0 = &c.raw->t[nums.a[q].t0], *t1 = &c.raw->t[nums.a[q].t1];
                    char b[48], *z;

                    if (nums.a[q].mul < 0)
                        continue;
                    if (!nums.a[q].text && text[t0->off] == '0' && nums.a[q].v >= 1 &&
                        nums.a[q].v == floor(nums.a[q].v)) {        /* "0722 123 456" */
                        size_t x = t0->off, o = 0;

                        for (; x < t1->off + t1->len && o + 1 < sizeof b; x++)
                            if (st_is_ad(text[x]))
                                b[o++] = text[x];
                        b[o] = 0;
                    } else if (nums.a[q].v == floor(nums.a[q].v) && fabs(nums.a[q].v) < 1e15)
                        snprintf(b, sizeof b, "%.0f", nums.a[q].v);
                    else
                        snprintf(b, sizeof b, "%.10g", nums.a[q].v);
                    for (z = b; *z; z++)
                        if (*z == ',')
                            *z = '.';
                    if (flags & PHRASE_STRUCT_NUM_ARRAY)
                        st_list_push(&key->list, st_dup(b, strlen(b)));
                    else
                        sb_add(&cat, b);
                    st_claim(&c, c.raw, nums.a[q].t0, nums.a[q].t1 - nums.a[q].t0 + 1);
                }
                if (flags & PHRASE_STRUCT_NUM_ARRAY) {
                    if (key->list.n) {
                        key->found = 1;
                        key->rtype = 5;
                    }
                } else if (cat.p && cat.len) {
                    key->found = 1;
                    key->rtype = 4;
                    key->rstr = cat.p;
                    cat.p = NULL;
                }
                free(cat.p);
                continue;
            }
            cue = st_find_cue(c.raw, key, 1);
            if (key->had && (!cue.ok || cue.score < PHRASE_STRUCT_FLAG_THRESHOLD))
                continue;
            nm = st_pick_number(&c, c.raw, &nums, &cue, key,
                                asked && nnum == 1 && !key->had);
            if (nm && key->had) {                 /* right next to its name */
                size_t e = cue.start + cue.len;

                if (nm->t0 >= e ? nm->t0 - e > 2 : nm->t1 + 1 != cue.start)
                    nm = NULL;
            }
            old = nm && st_old_lei(c.raw, nm, st_key_money(key) ? flags : 0);
            if (nm) {
                free(key->rstr);
                key->rstr = NULL;
                key->found = 1;
                if (nm->text && !(flags & (PHRASE_STRUCT_NUM_TRANSLATE | PHRASE_STRUCT_NUM_CONCAT))) {
                    size_t a2 = c.raw->t[nm->t0].off,
                           b2 = c.raw->t[nm->t1].off + c.raw->t[nm->t1].len;

                    key->rtype = 0;                /* "zece mii" stays text */
                    key->rstr = st_dup(text + a2, b2 - a2);
                } else {
                    key->rtype = 1;
                    key->rnum = old ? nm->v / 10000 : nm->v;
                }
                st_claim(&c, c.raw, nm->t0, nm->t1 - nm->t0 + 1);
            }
        } else if (key->type == ST_STRING) {
            StHit cue = st_find_cue(c.raw, key, 1);
            size_t vs, vl;

            if (key->person)
                continue;
            if (key->had && (!cue.ok || cue.score < PHRASE_STRUCT_FLAG_THRESHOLD))
                continue;
            if (st_pick_string(&c, c.raw, &cue, &vs, &vl)) {
                size_t a = c.raw->t[vs].off,
                       b = c.raw->t[vs + vl - 1].off + c.raw->t[vs + vl - 1].len;

                free(key->rstr);
                key->rstr = st_dup(text + a, b - a);
                if (key->rstr) {
                    key->found = 1;
                    key->rtype = 0;
                    st_claim(&c, c.raw, vs, vl);
                }
            }
        }
    }

    /* a bare "da" / "nu" answers the one flag that is still open */
    if (asked) {
        StKey *b = NULL;
        size_t nb = 0;
        int yn = st_yes_no(raw);

        for (k = 0; k < nk; k++)
            if (keys[k].type == ST_BOOL && !keys[k].found) {
                b = &keys[k];
                nb++;
            }
        if (nb == 1 && yn >= 0) {
            b->found = 1;
            b->rtype = 2;
            b->rbool = yn;
        }
    }

    /* pass 3 (optional): strings that nothing else explains */
    if ((flags & PHRASE_STRUCT_SPECULATE) && !(asked && st_noise(raw))) {
        /* the only thing that was asked for: the answer is the value */
        if (asked && nmiss == 1 && keys[only].type == ST_STRING && !keys[only].found &&
            (!keys[only].person || (raw->n <= 3 && !st_bw(raw, 0) && raw->t[0].len > 2)) &&
            st_bare_answer(raw)) {
            size_t a2 = raw->t[0].off, b2 = raw->t[raw->n - 1].off + raw->t[raw->n - 1].len;

            keys[only].rstr = st_dup(text + a2, b2 - a2);
            keys[only].rtype = 0;
            keys[only].found = keys[only].rstr != NULL;
        }
        for (k = 0; k < nk; k++) {
            StKey *key = &keys[k];
            size_t vs, vl;

            if (key->type != ST_STRING || key->found ||
                key->person ||
                !st_pick_unknown(&c, c.raw, &vs, &vl))
                continue;
            {
                size_t a2 = c.raw->t[vs].off,
                       b2 = c.raw->t[vs + vl - 1].off + c.raw->t[vs + vl - 1].len;

                key->rstr = st_dup(text + a2, b2 - a2);
                if (key->rstr) {
                    key->found = 1;
                    key->rtype = 0;
                    st_claim(&c, c.raw, vs, vl);
                }
            }
        }
    }

    /* the result */
    sb_add(&sb, "{");
    for (k = 0; k < nk; k++) {
        StKey *key = &keys[k];

        sb_add(&sb, k ? ",\n\t" : "\n\t");
        st_out_str(&sb, key->label);
        sb_add(&sb, ": ");
        if (!key->found) {
            sb_add(&sb, "\"\"");
            any_missing = 1;
        } else if (key->rtype == 1) {
            st_out_num(&sb, key->rnum);
        } else if (key->rtype == 2) {
            sb_add(&sb, key->rbool ? "1" : "0");
        } else if (key->rtype == 6) {                /* a known number */
            sb_add(&sb, key->rstr);
        } else if (key->rtype == 4) {                /* digits of all numbers */
            if (key->rstr[0] != '0' && strlen(key->rstr) <= 15)
                sb_add(&sb, key->rstr);
            else
                st_out_str(&sb, key->rstr);
        } else if (key->rtype == 5) {
            sb_add(&sb, "[");
            for (i = 0; i < key->list.n; i++) {
                sb_add(&sb, i ? ", " : "");
                st_out_str(&sb, key->list.v[i]);
            }
            sb_add(&sb, "]");
        } else if (key->rtype == 3) {
            int first = 1;

            sb_add(&sb, "[");
            for (i = 0; i < key->nopt; i++)
                if (key->rsel && key->rsel[i]) {
                    sb_add(&sb, first ? "" : ", ");
                    st_out_str(&sb, key->opt[i].val);
                    first = 0;
                }
            sb_add(&sb, "]");
        } else {
            st_out_str(&sb, key->rstr ? key->rstr : "");
        }
    }
    if (any_missing) {
        int first = 1;

        sb_add(&sb, nk ? ",\n\t\"$missing\": [" : "\n\t\"$missing\": [");
        for (k = 0; k < nk; k++)
            if (!keys[k].found) {
                sb_add(&sb, first ? "" : ", ");
                st_out_str(&sb, keys[k].label);
                first = 0;
            }
        sb_add(&sb, "]");
        st_clarify(&sb, ask, keys, nk);
    }
    sb_add(&sb, "\n}");
    if (!sb.err)
        out = sb.p;
    else
        free(sb.p);
    sb.p = NULL;
done:
    free(nums.a);
    free(ctx);
    free(fixed);
    free(c.words.p);
    if (cor)
        st_doc_free(cor);
    st_doc_free(raw);
    st_keys_free(keys, nk);
    return out;
}

char *phrase_structurize_ex(const char *json, const char *text, const char *lang,
                            int flags)
{
    return phrase_structurize_known(json, text, lang, flags, NULL);
}

char *phrase_structurize(const char *json, const char *text, const char *lang)
{
    return phrase_structurize_ex(json, text, lang, 0);
}

/* ====================================================================== */
/*  Label matching: several expressions per label, sentence vectors       */
/* ====================================================================== */

/* Headwords that say little about the subject of a sentence, whatever the
 * language: they hardly move the sentence vector. */
static const char *const GENERIC_HEAD[] = {
    "want", "wish", "please", "thank", "hello", "hi", "good", "daytime",
    "which", "what", "how", "when", "where", "who", "much", "must", "need",
    "rather", "know", "say", "make", "would", "like", NULL
};

static double sentence_weight(const Curve *c, size_t k)
{
    unsigned id = c->eid[k];

    if (c->flag && (c->flag[k] & (CURVE_FLAG_FUNCTION | CURVE_FLAG_AUX)))
        return 0.1;
    if (id && id <= ENGLISH_WORD_COUNT &&
        (entry_is_stopword(&english_words[id - 1]) ||
         in_list(GENERIC_HEAD, english_words[id - 1].word)))
        return 0.1;
    return 1.0;
}

/* Vector id of word k of c in the sense closest to a content word of o. */
static unsigned best_sense(const Curve *c, size_t k, const Curve *o)
{
    unsigned best = c->eid[k];
    double bs = -2.0;
    size_t s, j;

    if (!c->alt || !c->alt[k * CURVE_ALT_MAX])
        return best;
    for (s = 0; s <= CURVE_ALT_MAX; s++) {
        unsigned id = s ? c->alt[k * CURVE_ALT_MAX + s - 1] : c->eid[k];
        VecRef a, b;

        if (!vec_ref(id, &a))
            continue;
        for (j = 0; j < o->n_ctrl; j++) {
            double d;

            if (sentence_weight(o, j) < 1.0 || !vec_ref(o->eid[j], &b))
                continue;
            d = vec_dot(&a, &b);
            if (d > bs) {
                bs = d;
                best = id;
            }
        }
    }
    return best;
}

/* Adds the weighted word vectors of c to v[0..vec_dim); returns the norm. */
static double sentence_vec(const Curve *c, const Curve *other, float *v)
{
    double n = 0.0;
    size_t k, i;

    for (i = 0; i < vec_dim; i++)
        v[i] = 0.0f;
    for (k = 0; k < c->n_ctrl; k++) {
        VecRef r;
        float w;

        if (!vec_ref(best_sense(c, k, other), &r))
            continue;
        w = (float)sentence_weight(c, k) * r.scale;
        for (i = 0; i < vec_dim; i++)
            v[i] += w * (r.f ? r.f[i] : (float)r.q[i]);
    }
    for (i = 0; i < vec_dim; i++)
        n += (double)v[i] * v[i];
    return sqrt(n);
}

double phrase_sentence_similarity(const Curve *a, const Curve *b)
{
    float stack[2 * 512], *va = stack, *vb, *heap = NULL;
    double na, nb, d = 0.0;
    size_t i;

    if (!a || !b || !a->n_ctrl || !b->n_ctrl || !a->eid || !b->eid)
        return 0.0;
    pc_init();
    if (!vec_data)
        return 0.0;
    if (vec_dim > 512) {
        va = heap = malloc(2 * vec_dim * sizeof *heap);
        if (!heap)
            return 0.0;
    }
    vb = va + vec_dim;
    na = sentence_vec(a, b, va);
    nb = sentence_vec(b, a, vb);
    if (na > 1e-9 && nb > 1e-9) {
        for (i = 0; i < vec_dim; i++)
            d += (double)va[i] * vb[i];
        d = vec_cos_to_sim(d / (na * nb));
    }
    free(heap);
    return d;
}

/* Score of the query against one expression of a label. */
static double match_score(const Curve *q, const Curve *e)
{
    double div, s, v;

    s = polyline_similarity_ex(q, e, PHRASE_MATCH_SEGMENT, NULL, NULL);
    if (!vec_data)
        return s;
    (void)polyline_score(q, e, &div);
    v = phrase_sentence_similarity(q, e) / div;
    return (1.0 - PHRASE_MATCH_SENTENCE) * s + PHRASE_MATCH_SENTENCE * v;
}

char *phrase_label_name(const char *label)
{
    StList ex;
    char *val = NULL;

    if (!label)
        return NULL;
    memset(&ex, 0, sizeof ex);
    if (st_parse_item(label, &val, &ex, 0)) {
        free(val);
        val = NULL;
    }
    st_list_free(&ex);
    return val;
}

char *phrase_heard_as(const char *text, const char *const *list, size_t count,
                      const char *lang)
{
    const char **ctx;
    char *fixed;
    size_t i, n = 0;
    SBuf all;

    if (!text || !list || !count || count > PHRASE_HEARD_MAX_LIST)
        return NULL;
    ctx = malloc((count + 1) * sizeof *ctx);
    if (!ctx)
        return NULL;
    for (i = 0; i < count; i++)
        if (list[i] && list[i][0])
            ctx[n++] = list[i];
    ctx[n] = NULL;
    memset(&all, 0, sizeof all);
    if (!lang || !lang[0] || word_equals(lang, strlen(lang), "auto")) {
        /* a few broken words do not tell the language, the list does */
        for (i = 0; i < n; i++) {
            sb_add(&all, ctx[i]);
            sb_add(&all, ". ");
        }
        lang = all.p && !all.err ? phrase_detect_language(all.p) : NULL;
    }
    fixed = n ? phrase_correct(text, lang, ctx, 0) : NULL;
    free(all.p);
    free((void *)ctx);
    if (fixed && strcmp(fixed, text) == 0) {
        free(fixed);
        fixed = NULL;
    }
    return fixed;
}

static int lang_is_auto(const char *lang)
{
    return !lang || !lang[0] || word_equals(lang, strlen(lang), "auto");
}

/* Labels are short and few; passages of a document are read as they are: what
 * follows costs more than comparing them. */
#define LABEL_MAX_BYTES 160
#define LABEL_MAX_LIST  200

static int is_label(const char *s, size_t count)
{
    return count <= LABEL_MAX_LIST && memchr(s, 0, LABEL_MAX_BYTES + 1) != NULL;
}

/* The language of a list of labels: `lang`, unless it is not given or the
 * labels are plainly written in another one (a Romanian caller, English
 * department names). "" = every phrase has its own (no list of labels). */
static void list_lang(const char *const *list, size_t count, const char *lang, char out[8])
{
    SBuf all;
    size_t i;
    double e = 0.0;
    const char *d = lang_is_auto(lang) ? "" : lang;

    memset(&all, 0, sizeof all);
    for (i = 0; i < count && count <= LABEL_MAX_LIST; i++)
        if (list[i] && list[i][0] && is_label(list[i], count)) {
            sb_add(&all, list[i]);
            sb_add(&all, ". ");
        }
    if (all.p && !all.err &&
        (lang_is_auto(lang) || (e = phrase_words_exists(all.p, lang)) < 0.8)) {
        const char *x = phrase_detect_language(all.p);

        if (lang_is_auto(lang) || phrase_words_exists(all.p, x) >= e + 0.2)
            d = x;
    }
    strncpy(out, d, 7);
    out[7] = 0;
    free(all.p);
}

/* The language of one text next to a list in `llang`: that one, unless more
 * of its words (by more than `more`) exist in the language it looks like.
 * Returns the share of its words that exist there. */
static double item_lang(const char *text, const char *llang, double more, char out[8])
{
    const char *d = llang;
    double e = llang[0] ? phrase_words_exists(text, llang) : 0.0, x;

    if (e < 1.0 - more) {
        d = phrase_detect_language(text);
        x = strcmp(d, llang) != 0 ? phrase_words_exists(text, d) : e;
        if (llang[0] && x <= e + more)
            d = llang;
        else
            e = x;
    }
    strncpy(out, d, 7);
    out[7] = 0;
    return e;
}

/* The ways to read a label: 0 as it is, 1 with its typing errors corrected (""
 * = it has none), then each of its alternatives, "secretariat/post office".
 * malloc'd, NULL = no more. */
static char *label_reading(const char *label, size_t which, const char *lang, double exists)
{
    const char *p = label, *e;
    char *r;
    size_t n;
    int fix = which > 0 && exists < 1.0;

    if (which == 1 && !fix)
        return st_dup("", 0);
    if (which > 1) {
        size_t k = 0;

        which--;

        for (e = p; ; e++) {
            if (*e && !((*e == '/' || *e == '|') &&
                        !(e > label && st_is_ad(e[-1]) && st_is_ad(e[1]))))
                continue;
            k++;
            if (k == which) {
                if (!*e && which == 1)
                    return NULL;                  /* no alternatives */
                break;
            }
            if (!*e)
                return NULL;
            p = e + 1;
        }
        n = (size_t)(e - p);
    } else {
        n = strlen(label);
    }
    r = st_dup(p, n);
    if (r && fix && phrase_words_exists(r, lang) < 1.0) {
        char *f = phrase_correct(r, lang, NULL, 0);

        if (f && phrase_words_exists(f, lang) > phrase_words_exists(r, lang)) {
            free(r);
            r = f;
            f = NULL;
            which = 0;
        }
        free(f);
    }
    if (r && fix && which == 1 && n == strlen(label))
        *r = 0;                                   /* nothing to correct */
    return r;
}

/* 1 when the text as it was written settles the matter: no second reading. */
static int heard_clear(double best, double second)
{
    return best >= PHRASE_HEARD_CLEAR && best - second >= PHRASE_HEARD_MARGIN;
}

int phrase_bestmatch(const char *text, const char *const *list, size_t count,
                     const PhraseBestOpt *opt, double *scores, double *score,
                     char **heard_as)
{
    static const PhraseBestOpt DEF = { NULL, 0, 0, 0.0, 1.0 };
    double bests = 0.0, second = 0.0;
    int best = -1, pass;
    char *fixed = NULL, llang[8], qlang[8], ilang[8];
    DetectMemo *memo;
    size_t i, k;

    if (!opt)
        opt = &DEF;
    if (score)
        *score = 0.0;
    if (heard_as)
        *heard_as = NULL;
    for (i = 0; scores && i < count; i++)
        scores[i] = -1.0;
    if (!text || !list || count > INT_MAX)
        return -1;
    pc_init();
    memo = detect_begin(count);
    list_lang(list, count, opt->lang, llang);
    if (lang_is_auto(opt->lang)) {
        item_lang(text, llang, 0.2, qlang);
    } else {
        strncpy(qlang, opt->lang, sizeof qlang - 1);
        qlang[sizeof qlang - 1] = 0;
    }
    for (pass = 0; pass < 2; pass++) {
        const char *t = text;
        double scale = 1.0;
        Curve a;
        int n;

        if (pass) {
            if (!(opt->flags & PHRASE_HEARD) || heard_clear(bests, second))
                break;
            fixed = phrase_heard_as(text, list, count, opt->lang);
            if (!fixed)
                break;
            t = fixed;
            scale = PHRASE_HEARD_SCALE;
        }
        n = opt->curves ? phrase_to_curve(t, &a, qlang)
                        : phrase_to_polyline(t, &a, qlang, opt->flags);
        for (i = 0; n > 0 && i < count; i++) {
            double si = -1.0, exists = 1.0;
            char *read = NULL;
            int label;

            if (!list[i] || !list[i][0])
                continue;
            label = is_label(list[i], count);
            if (label)
                exists = item_lang(list[i], llang, 0.3, ilang);
            for (k = 0; !k || (label && (read = label_reading(list[i], k, ilang, exists)) != NULL); k++) {
                const char *e = k ? read : list[i], *el = label ? ilang : opt->lang;
                double ratio = 1.0, s;
                Curve b;

                if (!*e) {
                    free(read);
                    read = NULL;
                    continue;
                }
                if ((opt->curves ? phrase_to_curve(e, &b, el)
                                 : phrase_to_polyline(e, &b, el, opt->flags)) > 0) {
                    if (opt->curves)
                        s = curve_similarity(&a, &b);
                    else if (opt->min_ratio < 1.0)
                        s = polyline_similarity_ex(&a, &b, opt->threshold, &ratio, NULL);
                    else
                        s = polyline_similarity(&a, &b);
                    s *= scale;
                    if (s > opt->threshold && s > si && (opt->curves || ratio >= opt->min_ratio))
                        si = s;
                }
                curve_free(&b);
                free(read);
                read = NULL;
            }
            if (si < 0.0)
                continue;
            if (scores && si > scores[i])
                scores[i] = si;
            if (si > bests) {
                if (best != (int)i)
                    second = bests;
                bests = si;
                best = (int)i;
                if (pass && heard_as && !*heard_as) {
                    *heard_as = fixed;
                    fixed = NULL;
                }
            } else if (si > second && best != (int)i) {
                second = si;
            }
        }
        curve_free(&a);
    }
    detect_end(memo);
    free(fixed);
    if (score)
        *score = bests;
    return best;
}

static int match_labels_as_is(const char *text, const char *const *labels,
                              size_t count, const char *lang, int flags,
                              PhraseMatch *out);

int phrase_match_labels(const char *text, const char *const *labels,
                        size_t count, const char *lang, int flags,
                        PhraseMatch *out)
{
    PhraseMatch m, h;
    char *fixed;

    match_labels_as_is(text, labels, count, lang, flags, &m);
    if ((flags & PHRASE_HEARD) && !heard_clear(m.score, m.second_score) &&
        (fixed = phrase_heard_as(text, labels, count, lang)) != NULL) {
        match_labels_as_is(fixed, labels, count, lang, flags, &h);
        free(fixed);
        if (h.index >= 0 && h.score * PHRASE_HEARD_SCALE > m.score) {
            h.score *= PHRASE_HEARD_SCALE;
            h.second_score *= PHRASE_HEARD_SCALE;
            h.margin = h.score - h.second_score;
            h.corrected = 1;
            m = h;
        }
    }
    if (out)
        *out = m;
    return m.index;
}

static int match_labels_as_is(const char *text, const char *const *labels,
                              size_t count, const char *lang, int flags,
                              PhraseMatch *out)
{
    PhraseMatch m;
    Curve q;
    size_t i, k;
    char llang[8], qlang[8], ilang[8];

    memset(&m, 0, sizeof m);
    m.index = m.second = -1;
    if (out)
        *out = m;
    if (!text || !labels || !count)
        return -1;
    pc_init();

    list_lang(labels, count, lang, llang);
    if (lang_is_auto(lang)) {
        item_lang(text, llang, 0.2, qlang);
    } else {
        strncpy(qlang, lang, sizeof qlang - 1);
        qlang[sizeof qlang - 1] = '\0';
    }
    if (phrase_to_polyline(text, &q, qlang, flags) <= 0) {
        curve_free(&q);
        return -1;
    }
    for (i = 0; i < count; i++) {
        StList ex;
        char *val = NULL;
        double best = 0.0;

        if (!labels[i])
            continue;
        memset(&ex, 0, sizeof ex);
        if (st_parse_item(labels[i], &val, &ex, 0) == 0) {
            for (k = 0; k <= ex.n; k++) {          /* the name, then the ( ) */
                const char *e = k ? ex.v[k - 1] : val;
                char *read;
                size_t r;
                double exists;

                if (!e || !e[0])
                    continue;
                if (is_label(e, count)) {
                    exists = item_lang(e, llang, 0.3, ilang);
                } else {
                    exists = 1.0;
                    strncpy(ilang, llang[0] ? llang : phrase_detect_language(e), sizeof ilang - 1);
                    ilang[sizeof ilang - 1] = 0;
                }
                for (r = 0; (r < 1 || is_label(e, count)) &&
                            (read = label_reading(e, r, ilang, exists)) != NULL; r++) {
                    Curve c;

                    if (!*read) {
                        free(read);
                        continue;
                    }
                    if (phrase_to_polyline(read, &c, ilang, flags) > 0) {
                        double s = match_score(&q, &c);
                        if (s > best)
                            best = s;
                    }
                    curve_free(&c);
                    free(read);
                }
            }
        }
        free(val);
        st_list_free(&ex);
        if (best > m.score) {
            m.second = m.index;
            m.second_score = m.score;
            m.index = (int)i;
            m.score = best;
        } else if (best > m.second_score) {
            m.second = (int)i;
            m.second_score = best;
        }
    }
    curve_free(&q);
    m.margin = m.score - m.second_score;
    if (out)
        *out = m;
    return m.index;
}

/* ====================================================================== */
/*  One phrase against many: PhraseIndex                                  */
/* ====================================================================== */
/*
 * Thousands of phrases use few different words, so the index keeps every
 * distinct word once ("term") and the phrases as lists of terms. A search
 *   1. bounds the similarity of every query word and every term from above,
 *      with an int8 dot product and a chart distance;
 *   2. gives every phrase an upper bound of its score from that table (what
 *      the score would be if word order were perfect and nothing
 *      contradicted);
 *   3. scores phrases exactly, with word_sim(), from the highest bound down,
 *      and stops when no bound can beat the results found so far.
 * The scores are those of polyline_similarity_ex(), not approximations.
 */

#define PX_EDGE 1                /* may not start or end a segment */
#define PX_NOUN 2
#define PX_VERB 4
#define PX_CANVERB 8

typedef struct {
    Wd       wd;                 /* imp, flag, verb ... belong to the post */
    unsigned alt[CURVE_ALT_MAX];
    unsigned next;               /* hash chain: term + 1 */
} PxTerm;

typedef struct {
    double imp;
    unsigned term;
    unsigned char flag, bits;
} PxPost;

typedef struct {                 /* one sense of a term */
    float x, y;
    unsigned term;
    unsigned char dom, vec;
} PxSense;

struct PhraseIndex {
    char      lang[8];
    int       flags;
    PxTerm   *term;    size_t nterm, cterm;
    unsigned *hash;    size_t nhash;             /* term + 1 */
    PxSense  *sense;   size_t nsense, csense;
    signed char *q;                              /* nsense rows of dim */
    float    *qs;                                /* scale of every row */
    float    *qe;                                /* rounding error of every row */
    size_t    dim;
    uint32_t  space;                             /* vec_hash when built */
    PxPost   *post;    size_t npost, cpost;
    size_t   *off;                               /* n + 1 */
    double   *sum;                               /* importance per phrase */
    size_t    n, cn;
};

static int px_grow(void **v, size_t *cap, size_t need, size_t size)
{
    size_t c = *cap ? *cap : 64;
    void *p;

    if (need <= *cap)
        return 0;
    while (c < need)
        c *= 2;
    p = realloc(*v, c * size);
    if (!p)
        return -1;
    *v = p;
    *cap = c;
    return 0;
}

/* int8 copy of a unit vector: v = scale * q, off by at most *err (length of
 * the difference), so a dot product is off by at most ea + eb + ea * eb. */
static float px_quant(const VecRef *r, size_t dim, signed char *q, float *err)
{
    float mx = 0.0f, s;
    double e = 0.0;
    size_t k;

    for (k = 0; k < dim; k++) {
        float v = (r->f ? r->f[k] : (float)r->q[k]) * r->scale;
        if (v < 0)
            v = -v;
        if (v > mx)
            mx = v;
    }
    s = mx > 0.0f ? mx / 127.0f : 1.0f;
    for (k = 0; k < dim; k++) {
        float o = (r->f ? r->f[k] : (float)r->q[k]) * r->scale, v = o / s;
        q[k] = (signed char)(v < 0 ? v - 0.5f : v + 0.5f);
        e += ((double)o - s * q[k]) * ((double)o - s * q[k]);
    }
    *err = (float)sqrt(e) + 1e-6f;
    return s;
}

PC_HOT static int px_dot(const signed char *PC_RESTRICT a, const signed char *PC_RESTRICT b, size_t n)
{
    int acc = 0;
    size_t k;

    for (k = 0; k < n; k++)
        acc += (int)a[k] * (int)b[k];
    return acc;
}

/* best[k] = max(best[k], row[k]) */
PC_HOT static void px_max(float *PC_RESTRICT best, const float *PC_RESTRICT row, size_t n)
{
    size_t k;

    for (k = 0; k < n; k++)
        best[k] = best[k] > row[k] ? best[k] : row[k];
}

static unsigned px_hash(const Wd *w, const unsigned *alt)
{
    unsigned h = hash_bytes(w->key, strlen(w->key));
    size_t k;

    h = (h ^ w->eid) * 16777619u;
    h = (h ^ (unsigned)(w->fn * 2 + w->dom * 4)) * 16777619u;
    for (k = 0; k < CURVE_ALT_MAX; k++)
        h = (h ^ alt[k]) * 16777619u;
    return h ^ (h >> 15);
}

static int px_rehash(PhraseIndex *ix, size_t nh)
{
    unsigned *h = calloc(nh, sizeof *h);
    size_t i;

    if (!h)
        return -1;
    free(ix->hash);
    ix->hash = h;
    ix->nhash = nh;
    for (i = 0; i < ix->nterm; i++) {
        size_t s = px_hash(&ix->term[i].wd, ix->term[i].alt) & (nh - 1);
        ix->term[i].next = h[s];
        h[s] = (unsigned)i + 1;
    }
    return 0;
}

static int px_sense(PhraseIndex *ix, const Wd *w, unsigned term)
{
    size_t c0 = ix->csense, i = ix->nsense;
    VecRef r;

    if (px_grow((void **)&ix->sense, &ix->csense, i + 1, sizeof *ix->sense))
        return -1;
    if (ix->csense != c0 && ix->dim) {
        signed char *q = realloc(ix->q, ix->csense * ix->dim);
        float *s, *e;

        if (q)
            ix->q = q;
        s = realloc(ix->qs, ix->csense * sizeof *s);
        if (s)
            ix->qs = s;
        e = realloc(ix->qe, ix->csense * sizeof *e);
        if (e)
            ix->qe = e;
        if (!q || !s || !e) {
            ix->csense = c0;
            return -1;
        }
    }
    ix->sense[i].x = (float)w->x;
    ix->sense[i].y = (float)w->y;
    ix->sense[i].dom = w->dom;
    ix->sense[i].term = term;
    ix->sense[i].vec = 0;
    if (ix->dim && vec_ref(w->eid, &r)) {
        ix->sense[i].vec = 1;
        ix->qs[i] = px_quant(&r, ix->dim, ix->q + i * ix->dim, &ix->qe[i]);
    }
    ix->nsense++;
    return 0;
}

/* The term of word w (added when it is new), -1 on error. */
static long px_term(PhraseIndex *ix, const Wd *w)
{
    unsigned alt[CURVE_ALT_MAX] = { 0 }, t;
    size_t s, k;
    PxTerm *p;
    Wd o;

    if (w->alt)
        memcpy(alt, w->alt, sizeof alt);
    s = px_hash(w, alt);
    for (t = ix->hash[s & (ix->nhash - 1)]; t; t = p->next) {
        p = &ix->term[t - 1];
        if (p->wd.eid == w->eid && p->wd.fn == w->fn && p->wd.dom == w->dom &&
            p->wd.x == w->x && p->wd.y == w->y &&
            memcmp(p->alt, alt, sizeof alt) == 0 && strcmp(p->wd.key, w->key) == 0)
            return (long)t - 1;
    }
    if (px_grow((void **)&ix->term, &ix->cterm, ix->nterm + 1, sizeof *ix->term))
        return -1;
    if (ix->nterm >= ix->nhash && px_rehash(ix, ix->nhash * 2))
        return -1;
    t = (unsigned)ix->nterm;
    if (px_sense(ix, w, t))
        return -1;
    for (k = 0; wd_sense(w, k, &o); k++)
        if (px_sense(ix, &o, t))
            return -1;
    p = &ix->term[t];
    p->wd = *w;
    p->wd.txt = NULL;
    p->wd.alt = NULL;
    memcpy(p->alt, alt, sizeof alt);
    s = px_hash(w, alt) & (ix->nhash - 1);
    p->next = ix->hash[s];
    ix->hash[s] = t + 1;
    ix->nterm++;
    return (long)t;
}

long phrase_index_add(PhraseIndex *ix, const char *phrase)
{
    Curve c;
    Wd *w = NULL;
    size_t k, cap;
    double sum = 0.0;

    if (!ix || !phrase || ix->n >= 0x7FFFFFFEu)
        return -1;
    if (!ix->lang[0])
        strcpy(ix->lang, phrase_detect_language(phrase));
    if (phrase_to_polyline(phrase, &c, ix->lang, ix->flags) < 0)
        return -1;
    cap = ix->cn;
    if (px_grow((void **)&ix->off, &cap, ix->n + 2, sizeof *ix->off))
        goto fail;
    if (cap != ix->cn) {
        double *s = realloc(ix->sum, cap * sizeof *s);
        if (!s)
            goto fail;
        ix->sum = s;
        ix->cn = cap;
    }
    if (ix->n == 0)
        ix->off[0] = 0;
    if (px_grow((void **)&ix->post, &ix->cpost, ix->npost + c.n_ctrl + 1, sizeof *ix->post))
        goto fail;
    if (c.n_ctrl) {
        w = malloc(c.n_ctrl * sizeof *w);
        if (!w || !extract_words(&c, w))
            goto fail;
    }
    for (k = 0; k < c.n_ctrl; k++) {
        long t = px_term(ix, &w[k]);
        PxPost *o = &ix->post[ix->npost + k];

        if (t < 0)
            goto fail;
        o->term = (unsigned)t;
        o->imp = w[k].imp;
        o->flag = w[k].flag;
        o->bits = (unsigned char)((w[k].edge ? PX_EDGE : 0) | (w[k].nn ? PX_NOUN : 0) |
                                  (w[k].vv ? PX_VERB : 0) | (w[k].verb ? PX_CANVERB : 0));
        sum += w[k].imp;
    }
    ix->npost += c.n_ctrl;
    ix->sum[ix->n] = sum;
    ix->off[++ix->n] = ix->npost;
    free(w);
    curve_free(&c);
    return (long)ix->n - 1;
fail:
    free(w);
    curve_free(&c);
    return -1;
}

void phrase_index_free(PhraseIndex *ix)
{
    if (!ix)
        return;
    free(ix->term);
    free(ix->hash);
    free(ix->sense);
    free(ix->q);
    free(ix->qs);
    free(ix->qe);
    free(ix->post);
    free(ix->off);
    free(ix->sum);
    free(ix);
}

size_t phrase_index_count(const PhraseIndex *ix)
{
    return ix ? ix->n : 0;
}

PhraseIndex *phrase_index_new(const char *const *phrases, size_t count,
                              const char *lang, int flags)
{
    PhraseIndex *ix;
    size_t i;

    pc_init();
    ix = calloc(1, sizeof *ix);
    if (!ix)
        return NULL;
    ix->flags = flags;
    ix->dim = vec_data ? vec_dim : 0;
    ix->space = vec_hash;
    if (px_rehash(ix, 4096)) {
        phrase_index_free(ix);
        return NULL;
    }
    if (lang && lang[0] && !word_equals(lang, strlen(lang), "auto")) {
        strncpy(ix->lang, lang, sizeof ix->lang - 1);
    } else if (phrases && count) {      /* one language for the whole list */
        SBuf all;
        DetectMemo *memo;

        memset(&all, 0, sizeof all);
        for (i = 0; i < count && i < 2000; i++)
            if (phrases[i]) {
                sb_add(&all, phrases[i]);
                sb_add(&all, ". ");
            }
        memo = detect_begin(count);
        strcpy(ix->lang, all.p ? phrase_detect_language(all.p) : "en");
        detect_end(memo);
        free(all.p);
    }
    for (i = 0; phrases && i < count; i++)
        if (phrase_index_add(ix, phrases[i] ? phrases[i] : "") < 0) {
            phrase_index_free(ix);
            return NULL;
        }
    return ix;
}

/* Upper bound of a whole-text score from the coverages. */
static float px_bound(float cq, float iq, float cp, float ip, int cmp)
{
    float cov, ord, rev;

    if (cmp == 0) {
        cov = 0.5f * (cq / iq + cp / ip);
        ord = (cq + cp) / (iq + ip);
        if (ord > 1.0f)
            ord = 1.0f;
        rev = cov;
    } else {
        cov = cmp < 0 ? cq / iq : cp / ip;    /* cmp < 0: the query is shorter */
        rev = cmp < 0 ? cp / ip : cq / iq;
        ord = cov;
    }
    return (float)((cov + CURVE_POLY_ORDER * ord + CURVE_POLY_REVERSE * rev) /
                   (1.0 + CURVE_POLY_ORDER + CURVE_POLY_REVERSE));
}

/* Hits are ordered by score, then by index. */
static int px_worse(const PhraseHit *a, const PhraseHit *b)
{
    return a->score != b->score ? a->score < b->score : a->index > b->index;
}

static int px_hit_cmp(const void *a, const void *b)
{
    return px_worse(a, b) ? 1 : px_worse(b, a) ? -1 : 0;
}

/* h[0..n) is a heap with the worst hit on top. */
static void px_sift(PhraseHit *h, size_t n)
{
    size_t i = 0;

    for (;;) {
        size_t c = 2 * i + 1, m = i;
        PhraseHit t;

        if (c < n && px_worse(&h[c], &h[m]))
            m = c;
        if (c + 1 < n && px_worse(&h[c + 1], &h[m]))
            m = c + 1;
        if (m == i)
            return;
        t = h[i];
        h[i] = h[m];
        h[m] = t;
        i = m;
    }
}

#define PX_BUCKETS 1024

/* What the bound of a word pair needs to know about a sense of the query. */
typedef struct {
    float x, y, scale, err;
    size_t word;
    const Wd *w;
    int vec, links;
} PxQuery;

/* chart part of sense_sim() for a distance of at least i units */
#define PX_CHART 118
static void px_chart_table(float *t)
{
    int i;

    for (i = 0; i < PX_CHART; i++) {
        double s = (exp(-i / CURVE_WORD_SIGMA) - CURVE_WORD_FLOOR) / (1.0 - CURVE_WORD_FLOOR);

        s = s > 0.0 ? s : 0.0;
        t[i] = (float)(CURVE_DIFF_SHARPEN != 1.0 ? pow(s, CURVE_DIFF_SHARPEN) : s) + 1e-6f;
    }
}

size_t phrase_index_search(const PhraseIndex *ix, const char *text,
                           double threshold, double segmentation_threshold,
                           PhraseHit *out, size_t max)
{
    Curve qc;
    Wd *qw = NULL, *qsn = NULL, *pw = NULL;
    size_t nq, st, i, j, k, p, nqs = 0, found = 0, cpw = 0, nwin = 0;
    float *F = NULL, *tmax = NULL, *ub = NULL, *best = NULL, *qimp = NULL, *pre = NULL;
    double *D = NULL, *M = NULL, iq = 0.0;
    float chart[PX_CHART];
    PxQuery *pq = NULL;
    signed char *qq = NULL;
    unsigned char *have = NULL;       /* 1: the exact row of D is filled in */
    unsigned *head = NULL, *next = NULL;
    struct { unsigned st, len; float imp; } *win = NULL;
    int seg = segmentation_threshold > 0.0, b;
    const char *lang;

    if (!ix || !text || !out || !max || !ix->n)
        return 0;
    pc_init();
    if (ix->dim != (vec_data ? vec_dim : 0) || ix->space != vec_hash)
        return 0;                         /* other vectors: build it again */
    if (threshold < 0.0)
        threshold = 0.0;
    lang = phrase_words_exists(text, ix->lang) >= 0.5 ? ix->lang
                                                      : phrase_detect_language(text);
    if (phrase_to_polyline(text, &qc, lang, ix->flags) <= 0) {
        curve_free(&qc);
        return 0;
    }
    nq = qc.n_ctrl;
    st = (nq + 3) & ~(size_t)3;
    qw = malloc(nq * sizeof *qw);
    qsn = malloc(nq * (CURVE_ALT_MAX + 1) * sizeof *qsn);
    pq = malloc(nq * (CURVE_ALT_MAX + 1) * sizeof *pq);
    F = calloc(ix->nterm * st + 1, sizeof *F);
    D = malloc((ix->nterm * nq + 1) * sizeof *D);
    tmax = calloc(ix->nterm + 1, sizeof *tmax);
    have = calloc(ix->nterm + 1, 1);
    ub = malloc(ix->n * sizeof *ub);
    next = malloc(ix->n * sizeof *next);
    head = calloc(PX_BUCKETS + 1, sizeof *head);
    best = malloc(st * sizeof *best);
    qimp = calloc(st, sizeof *qimp);
    pre = malloc((nq + 1) * sizeof *pre);
    win = malloc((nq * POLYSEG_MAX_WORDS + 1) * sizeof *win);
    if (!qw || !qsn || !pq || !F || !D || !tmax || !have || !ub || !next || !head ||
        !best || !qimp || !pre || !win || !extract_words(&qc, qw))
        goto done;

    /* ---- 1. words of the query against the terms ---- */
    for (i = 0; i < nq; i++) {
        iq += qw[i].imp;
        qimp[i] = (float)qw[i].imp;
        qsn[nqs] = qw[i];
        pq[nqs++].word = i;
        for (k = 0; wd_sense(&qw[i], k, &qsn[nqs]); k++)
            pq[nqs++].word = i;
    }
    qq = malloc(nqs * ix->dim + 1);
    if (!qq)
        goto done;
    for (i = 0; i < nqs; i++) {
        VecRef r;

        pq[i].w = &qsn[i];
        pq[i].x = (float)qsn[i].x;
        pq[i].y = (float)qsn[i].y;
        pq[i].links = (qsn[i].la | qsn[i].lb) != 0;
        pq[i].vec = ix->dim && vec_ref(qsn[i].eid, &r);
        if (pq[i].vec)
            pq[i].scale = px_quant(&r, ix->dim, qq + i * ix->dim, &pq[i].err);
    }
    px_chart_table(chart);
    for (i = 0; i < ix->nsense; i++) {
        const PxSense *s = &ix->sense[i];
        const PxTerm *tm = &ix->term[s->term];
        size_t tl = topic_lower((int)s->x, (int)s->y);
        unsigned long long tp = s->dom != DOMAIN_UNKNOWN && tl < topic_n &&
                                topic_pos[tl].x == (int)s->x && topic_pos[tl].y == (int)s->y
                                ? topic_pos[tl].m : 0;
        float *f = F + (size_t)s->term * st, *mx = &tmax[s->term];
        const signed char *sq = ix->q + i * ix->dim;

        for (j = 0; j < nqs; j++) {
            const PxQuery *e = &pq[j];
            float dx = s->x - e->x, dy = s->y - e->y, d2 = dx * dx + dy * dy, u = 0.0f;
            int unk = (s->dom == DOMAIN_UNKNOWN) + (e->w->dom == DOMAIN_UNKNOWN);

            if (unk == 2) {                       /* spelling decides */
                Wd t = tm->wd;

                u = (float)sense_sim(e->w, &t) + 1e-6f;
            } else {
                int sd = s->dom && s->dom == e->w->dom;
                float dc = sd ? (float)(CURVE_DOMAIN_CLOSER * PX_CHART) : (float)PX_CHART;

                if (d2 < dc * dc) {
                    if (d2 == 0.0f)
                        u = 1.0f;                 /* the same entry */
                    else if (unk)
                        u = (float)CURVE_UNKNOWN_MAXSIM;
                    else
                        u = chart[(int)(sqrtf(d2) / (sd ? (float)CURVE_DOMAIN_CLOSER : 1.0f))
                                  ];
                }
                if (e->links && (tm->wd.la | tm->wd.lb))
                    u = 1.0f;
                if (e->vec && s->vec && u < 1.0f) {
                    float c = (float)px_dot(qq + j * ix->dim, sq, ix->dim) *
                              e->scale * ix->qs[i] +
                              e->err + ix->qe[i] + e->err * ix->qe[i];

                    if (sd)
                        c += (float)CURVE_VEC_DOMAIN_BOOST;
                    c = (float)((c - CURVE_VEC_FLOOR) / (1.0 - CURVE_VEC_FLOOR)) + 1e-6f;
                    if (c > 0.0f) {
                        if (c > 1.0f)
                            c = 1.0f;
                        c = CURVE_VEC_SHARPEN == 1.5 ? c * sqrtf(c)
                                                     : powf(c, (float)CURVE_VEC_SHARPEN);
                        c += 1e-6f;
#if CURVE_VEC_COMBINE == 2
                        u = 1.0f - (1.0f - u) * (1.0f - c);
#else
                        if (c > u)
                            u = c;
#endif
                    }
                }
            }
            if (tp & e->w->tp) {
                float t = (float)topic_sim(tp, e->w->tp) + 1e-6f;

                u = t > u ? t : u;
            }
            if (u < (float)SND_SCALE) {
                float h = (float)sound_sim(e->w, &tm->wd) + 1e-6f;

                if (h > 2e-6f && h > u)
                    u = h;
            }
            if (u > f[e->word]) {
                f[e->word] = u;
                if (u > *mx)
                    *mx = u;
            }
        }
    }

    /* ---- 2. upper bounds ---- */
    if (seg)                                      /* usable segments of the query */
        for (k = 1; k <= POLYSEG_MAX_WORDS && k < nq; k++)
            for (i = 0; i + k <= nq; i++)
                if (window_ok(qw + i, k, k >= 2)) {
                    double s = 0.0;

                    for (j = i; j < i + k; j++)
                        s += qw[j].imp;
                    win[nwin].st = (unsigned)i;
                    win[nwin].len = (unsigned)k;
                    win[nwin++].imp = (float)s;
                }
    for (p = 0; p < ix->n; p++) {
        const PxPost *o = ix->post + ix->off[p];
        size_t np = ix->off[p + 1] - ix->off[p];
        float cp = 0.0f, cq = 0.0f, ip = (float)ix->sum[p], u;

        ub[p] = -1.0f;
        for (j = 0; j < np; j++)
            cp += (float)o[j].imp * tmax[o[j].term];
        if (cp <= 0.0f)
            continue;
        memset(best, 0, st * sizeof *best);
        for (j = 0; j < np; j++)
            if (tmax[o[j].term] > 0.0f)
                px_max(best, F + (size_t)o[j].term * st, st);
        for (i = 0; i < nq; i++)
            cq += qimp[i] * best[i];
        u = px_bound(cq, (float)iq, cp, ip, nq < np ? -1 : nq > np);
        if (seg) {
            size_t mn = nq < np ? nq : np;
            size_t maxw = mn < POLYSEG_MAX_WORDS ? mn : POLYSEG_MAX_WORDS;
            size_t minw = mn == 1 ? 1 : POLYSEG_MIN_WORDS;
            float uw = 0.0f, v;

            if (nq >= np) {
                pre[0] = 0.0f;
                for (i = 0; i < nq; i++)
                    pre[i + 1] = pre[i] + qimp[i] * best[i];
                for (k = 0; k < nwin; k++) {
                    if (win[k].len < minw)
                        continue;
                    if (win[k].len > maxw)
                        break;
                    v = px_bound(pre[win[k].st + win[k].len] - pre[win[k].st], win[k].imp,
                                 cp, ip, win[k].len < np ? -1 : 0);
                    if (v > uw)
                        uw = v;
                }
            }
            if (np >= nq)
                for (i = 0; i < np; i++) {
                    float c = 0.0f, m = 0.0f;

                    if (o[i].bits & PX_EDGE)
                        continue;
                    for (k = 1; k <= maxw && i + k <= np; k++) {
                        const PxPost *e = &o[i + k - 1];

                        c += (float)e->imp * tmax[e->term];
                        m += (float)e->imp;
                        if (k < minw || k == np || (e->bits & PX_EDGE))
                            continue;
                        v = px_bound(c, m, cq, (float)iq, k < nq ? -1 : 0);
                        if (v > uw)
                            uw = v;
                    }
                }
            uw = (float)((1.0 - POLYSEG_WHOLE_BLEND) * uw + POLYSEG_WHOLE_BLEND * u);
            if (uw > u)
                u = uw;
        }
        u += 1e-5f;                               /* float rounding */
        if (u <= threshold)
            continue;
        ub[p] = u;
        b = (int)(u * PX_BUCKETS);
        if (b > PX_BUCKETS)
            b = PX_BUCKETS;
        next[p] = head[b];
        head[b] = (unsigned)p + 1;
    }

    /* ---- 3. exact scores, best bounds first ---- */
    for (b = PX_BUCKETS; b >= 0; b--) {
        unsigned e;

        if (found == max && b < PX_BUCKETS && (b + 1.0) / PX_BUCKETS < out[0].score)
            break;
        for (e = head[b]; e; e = next[e - 1]) {
            const PxPost *o = ix->post + ix->off[e - 1];
            size_t np = ix->off[e] - ix->off[e - 1];
            PhraseHit h;
            SimM sm;

            if (found == max && ub[e - 1] < out[0].score)
                continue;
            if (np > cpw) {
                size_t c = np + 32;

                free(pw);
                free(M);
                pw = malloc(c * sizeof *pw);
                M = malloc(c * nq * sizeof *M);
                cpw = c;
                if (!pw || !M)
                    goto done;
            }
            for (j = 0; j < np; j++) {
                const PxTerm *tm = &ix->term[o[j].term];

                pw[j] = tm->wd;
                pw[j].alt = tm->alt[0] ? tm->alt : NULL;
                pw[j].imp = o[j].imp;
                pw[j].flag = o[j].flag;
                pw[j].edge = (o[j].bits & PX_EDGE) != 0;
                pw[j].nn = (o[j].bits & PX_NOUN) != 0;
                pw[j].vv = (o[j].bits & PX_VERB) != 0;
                pw[j].verb = (o[j].bits & PX_CANVERB) != 0;
                if (tmax[o[j].term] > 0.0f) {
                    double *d = D + (size_t)o[j].term * nq;

                    if (!have[o[j].term]) {
                        const float *f = F + (size_t)o[j].term * st;

                        have[o[j].term] = 1;
                        for (k = 0; k < nq; k++)
                            d[k] = f[k] > 0.0f ? word_sim(&qw[k], &pw[j]) : 0.0;
                    }
                    memcpy(M + j * nq, d, nq * sizeof *M);
                }
                else
                    memset(M + j * nq, 0, nq * sizeof *M);
            }
            sm.s = M;
            sm.da = 1;
            sm.db = nq;
            h.index = e - 1;
            h.ratio = 1.0;
            h.score = similarity_ex_wd(qw, nq, pw, np, sm, segmentation_threshold,
                                       &h.ratio, NULL);
            if (!(h.score > threshold))
                continue;
            if (found < max) {
                size_t c = found++;               /* push */

                out[c] = h;
                while (c && px_worse(&out[c], &out[(c - 1) / 2])) {
                    PhraseHit t = out[c];
                    out[c] = out[(c - 1) / 2];
                    out[(c - 1) / 2] = t;
                    c = (c - 1) / 2;
                }
            } else if (px_worse(&out[0], &h)) {
                out[0] = h;
                px_sift(out, found);
            }
        }
    }
    qsort(out, found, sizeof *out, px_hit_cmp);
done:
    free(qw); free(qsn); free(pq); free(F); free(D); free(tmax); free(have);
    free(ub); free(next); free(head); free(best); free(qimp); free(pre); free(win);
    free(qq); free(pw); free(M);
    curve_free(&qc);
    return found;
}
