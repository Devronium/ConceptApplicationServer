#include "phrase_curve.h"
#include "english_words.h"

#if BASIC_WORD_NOUN != CURVE_POS_NOUN || BASIC_WORD_VERB != CURVE_POS_VERB
#error "CURVE_POS_* must equal BASIC_WORD_NOUN / BASIC_WORD_VERB"
#endif

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef enum { L_EN = 0, L_RO = 1 } Lang;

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

#define HASH_BITS 13                       /* 8192 slots for ~4000 words */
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

    return stem_lookup(buf, len);           /* 3. suffix stripping */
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
           (cp >= 0x1E00 && cp <= 0x1EFF);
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
static size_t ro_normalize(const char *src, size_t n, char *dst, size_t cap,
                           int fold)
{
    size_t i = 0, o = 0;

    while (i < n) {
        int l;
        unsigned cp = utf8_decode(src + i, n - i, &l);
        char f;

        i += (size_t)l;
        cp = lower_cp(cp);
        if (o + 5 > cap)
            return 0;
        if (fold && cp >= 0x80 && (f = fold_cp(cp)) != 0)
            dst[o++] = f;
        else
            o += utf8_encode(cp, dst + o);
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

static unsigned short ro_exact_table[HASH_SIZE];   /* normalized, diacritics kept */
static unsigned short ro_fold_table[HASH_SIZE];    /* diacritics removed          */
static int ro_ready = 0;

static const BasicWord *ro_lookup(const unsigned short *table, const char *key,
                                  size_t len, int fold)
{
    unsigned slot = hash_bytes(key, len) & HASH_MASK;

    while (table[slot]) {
        const BasicWord *bw = &english_words[table[slot] - 1];
        char kb[64];
        size_t kl = ro_normalize(bw->word_ro, strlen(bw->word_ro), kb,
                                 sizeof kb, fold);
        if (kl == len && memcmp(kb, key, len) == 0)
            return bw;
        slot = (slot + 1) & HASH_MASK;
    }
    return NULL;
}

static void ro_insert(unsigned short *table, size_t i, int fold)
{
    const char *s = english_words[i].word_ro;
    char key[64];
    size_t len = ro_normalize(s, strlen(s), key, sizeof key, fold);
    unsigned slot;

    if (len == 0)
        return;
    slot = hash_bytes(key, len) & HASH_MASK;
    while (table[slot]) {
        char kb[64];
        const char *o = english_words[table[slot] - 1].word_ro;
        size_t kl = ro_normalize(o, strlen(o), kb, sizeof kb, fold);
        if (kl == len && memcmp(kb, key, len) == 0)
            return;                    /* keep the first entry */
        slot = (slot + 1) & HASH_MASK;
    }
    table[slot] = (unsigned short)(i + 1);
}

static void ro_build(void)
{
    size_t i;
    for (i = 0; i < ENGLISH_WORD_COUNT; i++) {
        ro_insert(ro_exact_table, i, 0);
        ro_insert(ro_fold_table, i, 1);
    }
    ro_ready = 1;
}

/* Looks a dictionary-spelled Romanian word up (exact first, then folded). */
static const BasicWord *ro_lookup_any(const char *word)
{
    char norm[64], fold[64];
    size_t n = strlen(word);
    size_t nl = ro_normalize(word, n, norm, sizeof norm, 0);
    size_t fl = ro_normalize(word, n, fold, sizeof fold, 1);
    const BasicWord *bw;

    if (!nl || !fl)
        return NULL;
    bw = ro_lookup(ro_exact_table, norm, nl, 0);
    return bw ? bw : ro_lookup(ro_fold_table, fold, fl, 1);
}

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
    {NULL, NULL}
};

/* Suffix rules, longest suffix first. All matching is done on the
 * diacritics-free form. Each rule strips `suf` and tries the replacements
 * in order; with alt=1 the stem vowel alternations e->a and e->ea are also
 * tried (mese -> masa, fete -> fata, ferestre -> fereastra). The last rule
 * (empty suffix) just appends a verb/noun ending to the bare stem
 * (pun -> pune, las -> lasa, dorm -> dormi). */
static const struct {
    const char *suf;
    const char *rep[6];
    int alt;
} RO_RULES[] = {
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
    {"ii",     {"", "ie", "i", NULL},                1},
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

static const BasicWord *ro_try(const char *stem, size_t sl, const char *add)
{
    char c[64];
    size_t al = strlen(add);

    if (sl + al < 2 || sl + al >= sizeof c)
        return NULL;
    memcpy(c, stem, sl);
    memcpy(c + sl, add, al);
    return ro_lookup(ro_fold_table, c, sl + al, 1);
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

static const BasicWord *ro_stem_lookup(const char *f, size_t len)
{
    size_t r, k;

    for (r = 0; r < sizeof RO_RULES / sizeof *RO_RULES; r++) {
        size_t sl = strlen(RO_RULES[r].suf), stem;

        if (len < sl + 2 || (sl == 0 && len < 3))
            continue;
        if (sl && memcmp(f + len - sl, RO_RULES[r].suf, sl) != 0)
            continue;
        stem = len - sl;
        for (k = 0; RO_RULES[r].rep[k]; k++) {      /* pass 1: plain stem */
            const BasicWord *bw = ro_try(f, stem, RO_RULES[r].rep[k]);
            if (bw)
                return bw;
        }
        if (!RO_RULES[r].alt)
            continue;
        for (k = 0; RO_RULES[r].rep[k]; k++) {      /* pass 2: vowel/consonant alternations */
            const BasicWord *bw = ro_try_alt(f, stem, RO_RULES[r].rep[k]);
            if (bw)
                return bw;
        }
    }
    return NULL;
}

/* quality (optional): 2 = dictionary form (with or without diacritics),
 * 1 = found through irregular table / stemming. */
static const BasicWord *find_word_ro(const char *w, size_t len, int *quality)
{
    char norm[64], fold[64];
    size_t nl, fl, i;
    const BasicWord *bw;

    if (quality)
        *quality = 0;
    if (!ro_ready)
        ro_build();
    if (len == 0 || len >= 60)
        return NULL;
    nl = ro_normalize(w, len, norm, sizeof norm, 0);
    fl = ro_normalize(w, len, fold, sizeof fold, 1);
    if (!nl || !fl)
        return NULL;

    bw = ro_lookup(ro_exact_table, norm, nl, 0);        /* 1. exact spelling */
    if (!bw)
        bw = ro_lookup(ro_fold_table, fold, fl, 1);     /* 2. ignoring diacritics */
    if (bw) {
        if (quality)
            *quality = 2;
        return bw;
    }
    for (i = 0; RO_IRREGULAR[i][0]; i++)               /* 3. irregular forms */
        if (strcmp(fold, RO_IRREGULAR[i][0]) == 0) {
            bw = ro_lookup_any(RO_IRREGULAR[i][1]);
            if (bw && quality)
                *quality = 1;
            return bw;
        }
    bw = ro_stem_lookup(fold, fl);                      /* 4. suffix stripping */
    if (bw && quality)
        *quality = 1;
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
        if (hyphens && cp == '-' && p + 1 < end) {
            int l2;
            unsigned cp2 = utf8_decode(p + 1, (size_t)(end - (p + 1)), &l2);
            if (is_tok_cp(cp2)) {
                p += 1;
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

/* Words that exist only in Romanian (not in English), so they settle the
 * language of a short phrase where ambiguous words ("am", "net", "are") tie. */
static const char *const RO_MARKER_WORDS[] = {
    "nu", "nici", "foarte", "pentru", "acasa", "daca", "dupa", "multumesc"
};

static int is_ro_marker(const char *tok, size_t tl)
{
    char buf[24], key[24];
    size_t i;

    if (tl == 0 || tl >= sizeof buf)
        return 0;
    memcpy(buf, tok, tl);
    buf[tl] = '\0';
    fold_key(buf, key, sizeof key);
    for (i = 0; i < sizeof RO_MARKER_WORDS / sizeof *RO_MARKER_WORDS; i++)
        if (strcmp(key, RO_MARKER_WORDS[i]) == 0)
            return 1;
    return 0;
}

const char *phrase_detect_language(const char *phrase)
{
    int en = 0, ro = 0;
    const char *p, *end, *tok, *q;
    size_t tl;

    if (!phrase)
        return "en";
    if (!ro_ready)
        ro_build();
    end = phrase + strlen(phrase);
    p = phrase;
    while (next_token(&p, end, 0, &tok, &tl)) {
        size_t i = 0;
        int ascii = 1, strong = 0, weak = 0, q;

        if (has_digit(tok, tl))
            continue;                          /* numbers say nothing */

        while (i < tl) {                       /* Romanian-only letters? */
            int l;
            unsigned cp = lower_cp(utf8_decode(tok + i, tl - i, &l));
            i += (size_t)l;
            if (cp >= 0x80)
                ascii = 0;
            if (cp == 0x103 || cp == 0x219 || cp == 0x21B)
                strong = 1;                    /* ă ș ț */
            else if (cp == 0xE2 || cp == 0xEE)
                weak = 1;                      /* â î (also in French) */
        }
        ro += strong ? 3 : weak ? 1 : 0;
        if (is_ro_marker(tok, tl))
            ro += 2;

        if (ascii && tl < 32) {
            if (lookup_exact(tok, tl))
                en += 2;
            else if (find_word_en(tok, tl))
                en += 1;
        }
        if (find_word_ro(tok, tl, &q))
            ro += q == 2 ? 2 : 1;
    }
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
            ro += 3;      /* vowel next: n-am, m-a, s-au (not "s-curve") */
    }
    return ro > en ? "ro" : "en";
}

static int lang_is(const char *s, const char *code)
{
    return lower(s[0]) == code[0] && s[0] && lower(s[1]) == code[1] &&
           (s[2] == '\0' || s[2] == '-' || s[2] == '_');
}

static Lang resolve_lang(const char *phrase, const char *lang)
{
    if (!lang || (lower(lang[0]) == 'a' && word_equals(lang, strlen(lang), "auto")))
        return strcmp(phrase_detect_language(phrase), "ro") == 0 ? L_RO : L_EN;
    if (lang[0] == '\0')
        return L_EN;
    if (lang_is(lang, "ro"))
        return L_RO;
    return L_EN;                               /* "en" and anything unknown */
}

/* ====================================================================== */
/*  Curves                                                                */
/* ====================================================================== */

static Point catmull_rom(Point p0, Point p1, Point p2, Point p3, double t)
{
    double t2 = t * t, t3 = t2 * t;
    Point r;
    r.x = 0.5 * ((2.0 * p1.x) + (-p0.x + p2.x) * t +
                 (2.0 * p0.x - 5.0 * p1.x + 4.0 * p2.x - p3.x) * t2 +
                 (-p0.x + 3.0 * p1.x - 3.0 * p2.x + p3.x) * t3);
    r.y = 0.5 * ((2.0 * p1.y) + (-p0.y + p2.y) * t +
                 (2.0 * p0.y - 5.0 * p1.y + 4.0 * p2.y - p3.y) * t2 +
                 (-p0.y + 3.0 * p1.y - 3.0 * p2.y + p3.y) * t3);
    return r;
}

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

static unsigned char word_domain(const BasicWord *bw)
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

/* Control points collected from a phrase. word[k] is a malloc'd copy of the
 * word(s) of the phrase that produced point k (as written in the phrase). */
typedef struct {
    Point         *pts;
    double        *w;
    unsigned char *dom;
    unsigned char *kind;     /* CURVE_KIND_* of every point */
    unsigned char *pos;      /* CURVE_POS_* bits of every point */
    char         **word;
    size_t         n, cap, known;
    int            err;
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
    c->word = calloc(cap, sizeof *c->word);
    if (!c->pts || !c->w || !c->dom || !c->kind || !c->pos || !c->word) {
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

/* Appends the point of dictionary entry `bw`; txt/tl is the word as written
 * in the phrase. A NULL `bw` is a word that is not in the dictionary: it
 * becomes the virtual point (CURVE_UNKNOWN_X, CURVE_UNKNOWN_Y) in the middle
 * of the plane, with the standard weight and no domain. c->known counts the
 * dictionary words actually used. */
static void push_point(Ctrl *c, const char *txt, size_t tl,
                       const BasicWord *bw, int exact, int skip_stop)
{
    Point pt;
    double wt;
    unsigned char dm, kd, pm;
    char *ws;

    if (c->err || (bw && skip_stop && is_stopword(bw->word)))
        return;
    if (bw) {
        pt.x = bw->x;
        pt.y = bw->y;
        wt = word_weight(bw, exact);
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
    }
    /* merge consecutive identical points (keep the heavier weight / kind;
     * the label becomes "first second") */
    if (c->n > 0 && c->pts[c->n - 1].x == pt.x && c->pts[c->n - 1].y == pt.y) {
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
    c->word[c->n] = ws;
    c->n++;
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

    return ro_normalize(t, n, buf, sizeof buf, 1) == 2 && buf[0] == 's' &&
           buf[1] == 'i';
}

/* Splits phrase into words, looks them up and fills *c (points, weights,
 * domains, kinds and word texts). c->n may be 0. Returns 0, or -1 on error
 * (nothing to free then). */
static int collect_points(const char *phrase, Lang lang, int skip_stop,
                          Ctrl *c)
{
    const char *p = phrase;

    if (ctrl_init(c, strlen(phrase) / 2 + 1) != 0)
        return -1;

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

        while (next_token(&p, end, 1, &tok, &tl)) {
            int q = 0, isnum = 0, v;
            const BasicWord *bw;

            if (has_digit(tok, tl)) {
                bw = find_number(tok, tl, &isnum);
                if (bw || !memchr(tok, '-', tl)) {   /* "21-30" is two numbers */
                    push_point(c, tok, tl, bw, 1, skip_stop);
                    continue;
                }
            }
            bw = find_word_ro(tok, tl, &q);
            v = numeral_value(bw);
            if (bw && is_tens(v)) {              /* "douăzeci și unu" */
                const char *p2 = p, *t2, *t3;
                size_t l2, l3;

                if (next_token(&p2, end, 1, &t2, &l2) &&
                    gap_is_blank(tok + tl, t2) && is_ro_and(t2, l2) &&
                    next_token(&p2, end, 1, &t3, &l3) &&
                    gap_is_blank(t2 + l2, t3)) {
                    int q3 = 0, u = numeral_value(find_word_ro(t3, l3, &q3));

                    if (u >= 1 && u <= 9 && number_entry(v + u)) {
                        push_point(c, tok, (size_t)(t3 + l3 - tok),
                                   number_entry(v + u), 1, skip_stop);
                        p = p2;
                        continue;
                    }
                }
            }
            if (bw) {
                push_point(c, tok, tl, bw, q == 2, skip_stop);
            } else if (memchr(tok, '-', tl)) {   /* "dă-mi" -> "dă", "mi" */
                const char *r = tok, *te = tok + tl;
                while (r < te) {
                    const char *h = memchr(r, '-', (size_t)(te - r));
                    size_t pl = h ? (size_t)(h - r) : (size_t)(te - r);
                    if (pl) {
                        int pq = 0;
                        const BasicWord *pb = find_word_ro(r, pl, &pq);
                        push_point(c, r, pl, pb, pq == 2, skip_stop);
                    }
                    r += pl + 1;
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
    if (c->known == 0) {   /* no dictionary word at all: nothing to draw */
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
    for (i = 0; i + 1 < n_ctrl; i++) {
        Point p0 = c.pts[i > 0 ? i - 1 : 0];
        Point p1 = c.pts[i];
        Point p2 = c.pts[i + 1];
        Point p3 = c.pts[i + 2 < n_ctrl ? i + 2 : n_ctrl - 1];
        int s;
        for (s = 0; s < CURVE_SAMPLES_PER_SEGMENT; s++) {
            double t = (double)s / CURVE_SAMPLES_PER_SEGMENT;
            out->w[out->n] = c.w[i] + t * (c.w[i + 1] - c.w[i]);
            out->dom[out->n] = t < 0.5 ? c.dom[i] : c.dom[i + 1];
            out->pts[out->n++] = catmull_rom(p0, p1, p2, p3, t);
        }
    }
    out->w[out->n] = c.w[n_ctrl - 1];
    out->dom[out->n] = c.dom[n_ctrl - 1];
    out->pts[out->n++] = c.pts[n_ctrl - 1];  /* end exactly on last word */
    out->n_ctrl = n_ctrl;
    out->kind = c.kind;                      /* per control point */
    out->pos = c.pos;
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

    l = resolve_lang(phrase, lang);
    if (collect_points(phrase, l, flags & POLY_SKIP_STOPWORDS, &c) != 0)
        return -1;
    if (c.n == 0 && (flags & POLY_SKIP_STOPWORDS)) {   /* only stop words */
        ctrl_free(&c);
        if (collect_points(phrase, l, 0, &c) != 0)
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
    char key[24];            /* folded lowercase text of the word         */
    unsigned long long la, lb; /* cross-sense links this word is an end of */
} Wd;

static const char *const FN_WORDS[] = {   /* sorted by strcmp for bsearch: EN + RO (also without diacritics) */
    "a", "al", "ale", "am", "an", "and", "are", "as", "at", "au", "be",
    "been", "but", "by", "ca", "can", "ce", "cu", "c\xc4\x83", "dar", "de", "did",
    "do", "does", "e", "ei", "este", "for", "from", "had", "has", "have",
    "he", "her", "his", "i", "if", "il", "in", "intre", "is", "it", "its", "la",
    "le", "lor", "lui", "mai", "me", "mi", "my", "ne", "nu", "o", "of",
    "on", "or", "our", "pe", "pentru", "sa", "sau", "se", "she", "si", "so", "sunt",
    "s\xc4\x83", "ta", "than", "that", "the", "their", "them", "there",
    "they", "this", "ti", "to", "un", "us", "va", "v\xc4\x83", "was", "we",
    "were", "will", "with", "would", "you", "your", "\xc3\xael",
    "\xc3\xaen", "\xc3\xaentre", "\xc8\x99i", "\xc8\x9bi"
};

static int fn_cmp(const void *k, const void *e)
{
    return strcmp((const char *)k, *(const char *const *)e);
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

/* Fills w[0..n_ctrl) with the control points of c. Returns 0 when the curve
 * does not have the layout produced by phrase_to_curve() /
 * phrase_to_polyline() (hand-built curves); the caller then falls back to
 * the point-based scoring. */
static int extract_words(const Curve *c, Wd *w)
{
    size_t k, step;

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
        w[k].txt = c->word ? c->word[k] : NULL;
        w[k].imp = base * base;
        w[k].la = w[k].lb = 0;
        if (w[k].dom != DOMAIN_UNKNOWN) {
            size_t li;
            if (!link_ready)
                link_build();
            for (li = 0; li < link_n; li++) {
                if (link_pos[li].ax == (int)w[k].x && link_pos[li].ay == (int)w[k].y)
                    w[k].la |= 1ULL << li;
                if (link_pos[li].bx == (int)w[k].x && link_pos[li].by == (int)w[k].y)
                    w[k].lb |= 1ULL << li;
            }
        }
        w[k].key[0] = '\0';
        if (w[k].txt)
            fold_key(w[k].txt, w[k].key, sizeof w[k].key);
        w[k].fn = w[k].txt && is_function_text(w[k].txt);
        if (w[k].fn)
            w[k].imp *= CURVE_FUNCTION_SCALE;
        {
            double dx = w[k].x - CURVE_CHART_CENTER;
            double dy = w[k].y - CURVE_CHART_CENTER;
            double r = sqrt(dx * dx + dy * dy);
            w[k].r = w[k].dom == DOMAIN_UNKNOWN ? 0.0 : r;
            w[k].ux = r > 1e-9 ? dx / r : 0.0;
            w[k].uy = r > 1e-9 ? dy / r : 0.0;
        }
    }
    return 1;
}

/* Similarity in [0,1] of two words. */
static double word_sim(const Wd *a, const Wd *b)
{
    /* beyond this distance the kernel is under CURVE_WORD_FLOOR anyway */
    static const double cutoff = CURVE_WORD_SIGMA * 2.31; /* ~ ln(1/0.10) */
    double dx = a->x - b->x, dy = a->y - b->y, d, s;
    int ua = a->dom == DOMAIN_UNKNOWN, ub = b->dom == DOMAIN_UNKNOWN;

    if (ua || ub) {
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
                return s > 0.0 ? s : 0.0;
            }
        }
        d = sqrt(dx * dx + dy * dy) + CURVE_UNKNOWN_PENALTY;
        s = exp(-d / CURVE_WORD_SIGMA);
        if (s > CURVE_UNKNOWN_MAXSIM)
            s = CURVE_UNKNOWN_MAXSIM;
    } else {
        d = sqrt(dx * dx + dy * dy);
        if (d == 0.0 && a->key[0] && b->key[0]) {
            /* same dictionary entry: the exact written form scores best */
            size_t p = 0, la = strlen(a->key), lb = strlen(b->key);
            size_t mn = la < lb ? la : lb, mx = la < lb ? lb : la;

            while (p < mn && a->key[p] == b->key[p])
                p++;
            return 1.0 - CURVE_SURFACE_WEIGHT * (1.0 - (double)p / (double)mx);
        }
        if (a->dom && a->dom == b->dom)
            d /= CURVE_DOMAIN_CLOSER;     /* same field of use: closer */
        s = 0.0;
        if (d < cutoff) {
            s = exp(-d / CURVE_WORD_SIGMA);
            s = (s - CURVE_WORD_FLOOR) / (1.0 - CURVE_WORD_FLOOR);
            if (s > 0.0 && CURVE_DIFF_SHARPEN != 1.0)
                s = pow(s, CURVE_DIFF_SHARPEN);
            if (s < 0.0)
                s = 0.0;
        }
        {   /* cross-sense links: related although far apart on the chart */
            unsigned long long m = (a->la & b->lb) | (a->lb & b->la);
            size_t li;
            for (li = 0; m; li++, m >>= 1)
                if ((m & 1ULL) && link_pos[li].sim > s)
                    s = link_pos[li].sim;
        }
        return s;
    }
    s = (s - CURVE_WORD_FLOOR) / (1.0 - CURVE_WORD_FLOOR);
    return s > 0.0 ? s : 0.0;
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

/* Gain of pairing word i of a with word j of b in the soft LCS. */
static double pair_gain(const Wd *x, const Wd *y, double *s_out, int pattern)
{
    double s = word_sim(x, y);

    *s_out = s;
    if (s <= 0.0)
        return 0.0;
    /* pattern mode: the pattern's own weight bounds the credit, so a heavier
     * word in the long phrase (exact noun vs stemmed noun) adds nothing */
    return pattern ? s * x->imp : s * sqrt(x->imp * y->imp);
}

/* Computes the features of the pair (ca, cb); 0 when either curve is not a
 * phrase curve (see extract_words). */
static int features(const Curve *ca, const Curve *cb, Feat *f, int pattern)
{
    Wd sa[WD_STACK], sb[WD_STACK], *a = sa, *b = sb;
    double sdp[(WD_STACK + 1) * (WD_STACK + 1)];
    double sba[WD_STACK], sbb[WD_STACK];
    size_t sia[WD_STACK], sib[WD_STACK];
    double *dp = sdp, *besta = sba, *bestb = sbb;
    size_t *anc_a = sia, *anc_b = sib;
    size_t na = ca->n_ctrl, nb = cb->n_ctrl, i, j, w, nanc = 0, minn;
    void *heap = NULL;
    int ok = 0;

    minn = na < nb ? na : nb;
    w = nb + 1;
    if (na > WD_STACK || nb > WD_STACK) {
        size_t bytes = (na + nb) * sizeof(Wd) +
                       ((na + 1) * (nb + 1) + na + nb) * sizeof(double) +
                       2 * minn * sizeof(size_t);
        char *p = heap = malloc(bytes);
        if (!p)
            return 0;
        a = (Wd *)p;            p += na * sizeof(Wd);
        b = (Wd *)p;            p += nb * sizeof(Wd);
        dp = (double *)p;       p += (na + 1) * (nb + 1) * sizeof(double);
        besta = (double *)p;    p += na * sizeof(double);
        bestb = (double *)p;    p += nb * sizeof(double);
        anc_a = (size_t *)p;    p += minn * sizeof(size_t);
        anc_b = (size_t *)p;
    }
    if (!extract_words(ca, a) || !extract_words(cb, b))
        goto done;

    for (j = 0; j <= nb; j++)
        dp[j] = 0.0;
    for (j = 0; j < nb; j++)
        bestb[j] = 0.0;
    f->cov_ab = f->cov_ba = f->ia = f->ib = 0.0;
    f->opp_a = f->opp_b = 0.0;

    /* one pass: best partner per word (soft coverage) and the soft LCS table
     * (monotone pairing; gain = s * sqrt(imp_i * imp_j)) */
    for (i = 1; i <= na; i++) {
        double best_i = 0.0;
        double *cur = dp + i * w, *prv = dp + (i - 1) * w;

        cur[0] = 0.0;
        f->ia += a[i - 1].imp;
        for (j = 1; j <= nb; j++) {
            double s, g = pair_gain(&a[i - 1], &b[j - 1], &s, pattern);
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
        double s, g = pair_gain(&a[i - 1], &b[j - 1], &s, pattern);
        if (g > 0.0 && dp[i * w + j] == dp[(i - 1) * w + (j - 1)] + g) {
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
    ok = 1;
done:
    free(heap);
    return ok;
}

double curve_similarity(const Curve *a, const Curve *b)
{
    Feat f;
    double cov, ord;

    if (!a || !b || a->n == 0 || b->n == 0)
        return 0.0;
    if (!features(a, b, &f, 0))
        return legacy_curve_similarity(a, b);

    /* symmetric and mass-weighted (soft Dice): words left unmatched on
     * either side lower the score */
    cov = (f.cov_ab * f.ia + f.cov_ba * f.ib) / (f.ia + f.ib);
    ord = 2.0 * f.lcs / (f.ia + f.ib);
    if (ord > 1.0)
        ord = 1.0;
    return 0.5 * (cov + ord) /
           (1.0 + CURVE_CONTRAST_STRENGTH * (f.opp_a + f.opp_b) / (f.ia + f.ib));
}

double polyline_similarity(const Curve *a, const Curve *b)
{
    Feat f;
    const Curve *sh, *lg;
    double cov, ord, rev, opp;

    if (!a || !b || a->n == 0 || b->n == 0)
        return 0.0;
    /* the phrase with fewer words is the pattern (a on ties) */
    if (b->n_ctrl < a->n_ctrl) { sh = b; lg = a; } else { sh = a; lg = b; }
    if (!features(sh, lg, &f, sh->n_ctrl != lg->n_ctrl))
        return legacy_polyline_similarity(a, b);

    if (sh->n_ctrl == lg->n_ctrl) {       /* same size: symmetric */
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
    return (cov + CURVE_POLY_ORDER * ord + CURVE_POLY_REVERSE * rev) /
           (1.0 + CURVE_POLY_ORDER + CURVE_POLY_REVERSE) /
           (1.0 + CURVE_CONTRAST_STRENGTH * opp);
}

/* ---------- best segment ---------- */

/* A window of c: words [start, start+len) as a Curve that shares c's
 * arrays (no copy, nothing to free). Only for polylines (n == n_ctrl). */
static Curve curve_view(const Curve *c, size_t start, size_t len)
{
    Curve v;

    v.pts  = c->pts + start;
    v.w    = c->w    ? c->w    + start : NULL;
    v.dom  = c->dom  ? c->dom  + start : NULL;
    v.kind = c->kind ? c->kind + start : NULL;
    v.pos  = c->pos  ? c->pos  + start : NULL;
    v.word = c->word ? c->word + start : NULL;
    v.n = v.n_ctrl = len;
    return v;
}

/* Best segment of `src` (lengths minw..maxw, never the whole of src) against
 * `other`. Returns the best raw score (0 when there was no valid segment). */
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
static int is_blocked_edge(const char *t)
{
    return is_function_text(t) && !is_keep_word(t);
}

static int window_has_noun_verb(const Curve *src, size_t st, size_t len)
{
    size_t k, cn = 0, cv = 0, cu = 0;   /* nouns, verbs, noun-or-verb words */

    for (k = st; k < st + len; k++) {
        int fn = src->word && is_function_text(src->word[k]);
        /* auxiliaries ("am", "sunt", "is") are verbs; function words are
         * never the noun ("nu" is listed as a noun in the dictionary) */
        int nn = !fn && (src->pos[k] & CURVE_POS_NOUN) != 0;
        int vv = (src->pos[k] & CURVE_POS_VERB) != 0;

        cn += nn;
        cv += vv;
        cu += (nn || vv);
    }
    /* a noun and a verb that are two different words */
    return cn >= 1 && cv >= 1 && cu >= 2;
}

static double best_window(const Curve *src, int src_is_a, const Curve *other,
                          size_t minw, size_t maxw, int need_pos,
                          size_t *out_st, size_t *out_len)
{
    size_t n = src->n_ctrl, len, st;
    double best = 0.0;

    *out_len = 0;
    for (len = minw; len <= maxw && len <= n; len++) {
        if (len == n)
            continue;                 /* the whole text is not a segment */
        for (st = 0; st + len <= n; st++) {
            Curve win;
            double s;

            if (src->word &&
                (is_blocked_edge(src->word[st]) ||
                 is_blocked_edge(src->word[st + len - 1])))
                continue;             /* must start and end on content words */
            if (need_pos && src->pos && !window_has_noun_verb(src, st, len))
                continue;             /* needs a noun and a verb */
            win = curve_view(src, st, len);
            s = src_is_a ? polyline_similarity(&win, other)
                         : polyline_similarity(other, &win);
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

double polyline_similarity_ex(const Curve *a, const Curve *b,
                              double segmentation_threshold,
                              double *segment_ratio, PolySegment *seg)
{
    double whole, best = 0.0;
    size_t na, nb, minn, minw, maxw, st = 0, len = 0, bst = 0, blen = 0;
    int best_in_a = 1, need_pos;

    whole = polyline_similarity(a, b);
    if (segment_ratio)
        *segment_ratio = 1.0;
    if (seg) {
        seg->start = 0;
        seg->len = a ? a->n_ctrl : 0;
        seg->in_a = 1;
        seg->whole = whole;
    }
    if (!a || !b || a->n == 0 || b->n == 0 || !(whole < segmentation_threshold))
        return whole;
    if (a->n != a->n_ctrl || b->n != b->n_ctrl)   /* splines: no segments */
        return whole;

    na = a->n_ctrl;
    nb = b->n_ctrl;
    minn = na < nb ? na : nb;
    maxw = minn < POLYSEG_MAX_WORDS ? minn : POLYSEG_MAX_WORDS;
    minw = minn == 1 ? 1 : POLYSEG_MIN_WORDS;
    if (maxw < minw)
        return whole;
    need_pos = POLYSEG_NEED_NOUN_VERB && minw >= 2;

    /* segments come from the longer text (from both when equal) */
    if (na >= nb) {
        double s = best_window(a, 1, b, minw, maxw, need_pos, &st, &len);
        if (len && s > best) { best = s; bst = st; blen = len; best_in_a = 1; }
    }
    if (nb >= na) {
        double s = best_window(b, 0, a, minw, maxw, need_pos, &st, &len);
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

        while (next_token(&p, end, 1, &tok, &tl)) {
            int isnum = 0;

            if (has_digit(tok, tl) && (find_number(tok, tl, &isnum) || isnum ||
                                       !memchr(tok, '-', tl))) {
                (*total)++;
                if (find_number(tok, tl, &isnum))
                    (*found)++;
            } else if (find_word_ro(tok, tl, NULL)) {
                (*total)++;
                (*found)++;
            } else if (memchr(tok, '-', tl)) {
                const char *q = tok, *te = tok + tl;
                while (q < te) {
                    const char *h = memchr(q, '-', (size_t)(te - q));
                    size_t pl = h ? (size_t)(h - q) : (size_t)(te - q);
                    if (pl) {
                        (*total)++;
                        if (find_word_ro(q, pl, NULL))
                            (*found)++;
                    }
                    q += pl + 1;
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

    if (!phrase)
        return 0.0;
    count_words(phrase, resolve_lang(phrase, language), &total, &found);
    return total ? (double)found / (double)total : 0.0;
}

int phrase_word_exists(const char *word, const char *language)
{
    size_t total, found;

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
