#ifndef PHRASE_CURVE_H
#define PHRASE_CURVE_H

#include <stddef.h>

typedef struct {
    double x;
    double y;
} Point;

/* Kind of a control point (Curve.kind): nouns win over verbs, verbs over the
 * rest, as in the weights below. Unknown words are CURVE_KIND_OTHER. */
#define CURVE_KIND_OTHER 0
#define CURVE_KIND_NOUN  1
#define CURVE_KIND_VERB  2

typedef struct {
    Point  *pts;     /* sampled polyline along the curve                  */
    double *w;       /* importance weight of every point in pts (same n); */
                     /* NULL is allowed and means weight 1.0 everywhere   */
    unsigned char *dom; /* domain id of every point in pts (same n): 0 =  */
                     /* none (not a noun/verb, or "general" domain), 255  */
                     /* = word not in the dictionary (virtual point);     */
                     /* NULL is allowed and means 0 everywhere            */
    unsigned char *kind; /* CURVE_KIND_* of every control point (n_ctrl    */
                     /* entries, not n); NULL = unknown                   */
    char  **word;    /* text of the word(s) of every control point as     */
                     /* written in the phrase (n_ctrl malloc'd strings);  */
                     /* NULL = not available                              */
    size_t  n;       /* number of sampled points in pts                   */
    size_t  n_ctrl;  /* number of words (control points) it passes through */
    unsigned char *pos; /* every part of speech each control point can be     */
                     /* (n_ctrl entries): CURVE_POS_* bits ORed together, so  */
                     /* a word that is both noun and verb has both bits      */
                     /* (kind only keeps the strongest). 0 = unknown word.   */
                     /* NULL = unknown (hand-built curve)                    */
    unsigned int *eid;   /* vector id of every control point (n_ctrl entries):*/
                     /* index into english_words[] + 1 for a dictionary word, */
                     /* ENGLISH_WORD_COUNT + 1 + i for word i of the         */
                     /* vocabulary, 0 = no vector. Selects the word vector.  */
                     /* NULL = unknown (hand-built curve: chart distance).   */
                     /* Vocabulary ids are only valid while that vocabulary  */
                     /* stays loaded: rebuild curves after changing it.      */
    unsigned int *alt;   /* other senses of every control point:             */
                     /* CURVE_ALT_MAX dictionary ids (entry + 1, 0 = none)    */
                     /* per point, n_ctrl * CURVE_ALT_MAX entries. A word is  */
                     /* compared in the sense that fits the other word best   */
                     /* ("mare" = sea / great / big). NULL = none             */
    unsigned char *flag; /* CURVE_FLAG_* bits of every control point (n_ctrl  */
                     /* entries); NULL = unknown (hand-built curve)          */
} Curve;

/* Alternative senses kept per word (Curve.alt). */
#define CURVE_ALT_MAX 4

/* Bits of Curve.flag. */
#define CURVE_FLAG_NEG      0x01  /* a negated verb: "nu vreau", "do not want" */
#define CURVE_FLAG_AUXNEG   0x02  /* carried by a negated auxiliary:           */
                                  /* "internet" in "nu am internet"            */
#define CURVE_FLAG_AUXPOS   0x04  /* carried by an auxiliary: "am internet"    */
#define CURVE_FLAG_AUX      0x08  /* is an auxiliary (be, have, can, will ...) */
#define CURVE_FLAG_FUNCTION 0x10  /* function word of the phrase's language    */
#define CURVE_FLAG_KEEP     0x20  /* function word that carries meaning (nu,   */
                                  /* da, not, nicht ...)                       */
#define CURVE_FLAG_HEARD    0x40  /* from speech recognition (PHRASE_HEARD)     */
#define CURVE_FLAG_POLARITY (CURVE_FLAG_NEG | CURVE_FLAG_AUXNEG | CURVE_FLAG_AUXPOS)

/* Bits of Curve.pos (same values as BASIC_WORD_NOUN / BASIC_WORD_VERB of
 * english_words.h). */
#define CURVE_POS_NOUN 0x01
#define CURVE_POS_VERB 0x02

/* ------------------------------------------------------------------ */
/* Part-of-speech weighting                                           */
/* ------------------------------------------------------------------ */
/*
 * When two curves / polylines are compared, the distance at each point is
 * weighted by the importance of the word it comes from, so a mismatch on a
 * noun costs a little more than a mismatch on a verb, which costs a little
 * more than one on any other word. The weight comes from the part_of_speach
 * mask of the dictionary entry; a word that can be several things gets the
 * highest weight among its parts of speech (noun > verb > rest).
 * A noun used in its exact dictionary form ("house", not "houses", and in the
 * other languages a dictionary-form match, not one found by stemming)
 * weighs even more (CURVE_WEIGHT_EXACT_NOUN).
 * Between two words the weight is interpolated linearly along the curve.
 * Set all of them to 1.0 to switch the weighting off.
 */
#define CURVE_WEIGHT_EXACT_NOUN 1.70  /* exact noun: "even more"          */
#define CURVE_WEIGHT_NOUN  1.30   /* "a little bit more" */
#define CURVE_WEIGHT_VERB  1.15   /* "half a bit more"   */
#define CURVE_WEIGHT_OTHER 1.00

/*
 * Domain bonus: every dictionary word has a usage domain (the `domain` field
 * of english_words[]: technology, food, law, ...). When two points that are
 * compared are both nouns or verbs and belong to the same domain (anything
 * but "general"), the weight of that pair is multiplied by this factor, so
 * agreement (or disagreement) between words from the same field of use
 * counts more. Set to 1.0 to switch it off.
 */
#define CURVE_DOMAIN_BONUS 1.30

/*
 * Words that are not in the dictionary are not dropped: each one becomes a
 * virtual point at (CURVE_UNKNOWN_X, CURVE_UNKNOWN_Y), in the middle of the
 * plane (the chart spans roughly 4..842 on both axes; no dictionary word
 * lies closer than ~13 units to this spot), with the standard weight
 * CURVE_WEIGHT_OTHER and no domain. A phrase in which no word at all is
 * known still produces an empty curve.
 */
#define CURVE_UNKNOWN_X 401.0
#define CURVE_UNKNOWN_Y 423.0

/*
 * Small penalty for unknown words: when a point that comes from an unknown
 * word is compared with any other point (known or unknown), this many chart
 * units are added to their distance, because nothing is known about the
 * word. With CURVE_SIMILARITY_SCALE 150 a pair of fully unknown phrases tops
 * out at about exp(-15/150) = 0.90. Set to 0.0 to switch it off.
 */
#define CURVE_UNKNOWN_PENALTY 15.0

/* Samples generated per spline segment (between two consecutive words). */
#define CURVE_SAMPLES_PER_SEGMENT 16

/* Number of points both curves are resampled to when compared (only used for
 * hand-built curves that carry no word layout). */
#define CURVE_COMPARE_POINTS 128

/* Distance (in chart units) at which similarity drops to 1/e (~0.37), for the
 * point-based fallback comparison of hand-built curves. */
#define CURVE_SIMILARITY_SCALE 150.0

/* ------------------------------------------------------------------ */
/* Language selection                                                 */
/* ------------------------------------------------------------------ */
/*
 * Every function that reads a phrase takes a `lang` argument:
 *
 *   NULL            detect the language of the phrase (see
 *                   phrase_detect_language()); falls back to "en"
 *   "auto"          same as NULL
 *   "" or "en"      English
 *   "ro"            Romanian (UTF-8 input; diacritics optional, comma-below
 *                   and cedilla s/t forms accepted, case-insensitive)
 *   "fr"            French   (l'homme, aujourd'hui, vingt-deux, ...)
 *   "de"            German   (ä ö ü ß or ae oe ue ss; compounds such as
 *                   Handschuh are split: the last part is the word)
 *   "es"            Spanish  (¿ ¡ ñ and accents optional; veintiuno, ...)
 *   "hu"            Hungarian (accents optional; case endings, possessives,
 *                   verb endings, huszonegy, ...)
 *   "sv"            Swedish  (å ä ö optional; definite and plural endings,
 *                   verb forms, compounds such as fotbollsplan, tjugoett)
 *   "tr"            Turkish  (ç ğ ı İ ö ş ü optional; agglutinative: plural,
 *                   possessive and case suffixes, verb tenses, consonant
 *                   softening kitap -> kitabı, yirmi bir, ...)
 *   "nl"            Dutch    (ë ï optional; plurals, diminutives, gewerkt,
 *                   mannen -> man, huizen -> huis, eenentwintig, ...)
 *   "pt"            Portuguese (Brazilian spelling; ã õ ç optional; plurals,
 *                   feminine forms, verb conjugations, diminutives, -mente,
 *                   vinte e um, ...)
 *   "ar"            Arabic   (vowel marks and tatweel are ignored, alef/hamza
 *                   variants, alef maqsura and ta marbuta are unified; the
 *                   clitics و ف ب ك ل س ال, plural / dual / pronoun suffixes,
 *                   verb prefixes, the common broken plurals, and numbers
 *                   such as "ثلاثة وعشرون")
 *   "ro-RO", "RO"   accepted too (only the first two letters count)
 *   anything else   English
 *
 * All the languages are looked up in the same table (english_words[]): the
 * English headword is `word`, the others are `word_ro`, `word_fr`,
 * `word_de`, `word_es`, `word_hu`, `word_sv`, `word_tr`, `word_nl`, `word_pt` and `word_ar`, and all of them map to the same
 * coordinates, so phrases in different languages that mean the same thing
 * produce (nearly) the same curve. A phrase is read in one language; for
 * mixed text pick the main language.
 *
 * Every language except English has its own stemmer: a table of irregular
 * forms (suis -> être, ging -> gehen, tengo -> tener, vagyok -> van, ...)
 * and suffix rules whose result must be a word of the dictionary
 * (mangeons -> manger, Häuser -> Haus, hablaron -> hablar, házban -> ház).
 */

/*
 * Guesses the language of `phrase`: returns "en", "ro", "fr", "de", "es",
 * "hu", "sv", "tr", "nl", "pt" or "ar" (a static string, never NULL). Every language is scored on its
 * dictionary hits (an exact word counts more than a stemmed one), on words
 * that exist only in that language and on typical letters and punctuation
 * (ă ș ț, ß, ñ ¿ ¡, ő ű, å, ğ ı İ, ã õ, Arabic letters, French elisions such as l' d' j', Romanian n-am).
 * Returns "en" when the phrase has no recognizable words or when English
 * ties with another language: pass `lang` explicitly for one-word input.
 */
const char *phrase_detect_language(const char *phrase);

/* ------------------------------------------------------------------ */
/* Numbers                                                            */
/* ------------------------------------------------------------------ */
/*
 * Runs of digits are words too. The dictionary has an entry for every whole
 * number 0..100 written in digits ("42"), and the written-out numerals
 * (zero..twenty, thirty..ninety, hundred, thousand, million; unu, doi, ...,
 * douăzeci, sută, ...) sit next to the digits they stand for. All of them are
 * grouped in one area of the chart, next to "number" / "număr" and "figure" /
 * "cifră", ordered by value in a 6-column zigzag: close values are close on
 * the chart (42 ~ 43), distant values are far apart (1 ~ 100), and "5",
 * "five" and "cinci" are neighbours. "twenty-one", "twenty one" and
 * "douăzeci și unu" are read as the single number 21; leading zeros ("007")
 * and ordinal suffixes ("21st") are accepted. Numbers above 100, and
 * letter-and-digit tokens such as "mp3", are not in the dictionary: they are
 * unknown words that match only an identical token.
 */

/* ------------------------------------------------------------------ */
/* Thread safety                                                      */
/* ------------------------------------------------------------------ */
/*
 * Everything that used to be built lazily (the dictionary and language
 * tables, the link table, the per-entry caches, and the embedded word
 * vectors / vocabulary) is built once, under a lock, by the first call of a
 * function that needs it. phrase_curve_init() does it explicitly; call it at
 * start-up if you want the cost (some milliseconds) paid there and not by the
 * first request. After that all of it is read-only.
 *
 *   - Any number of threads may call phrase_to_curve(), phrase_to_polyline(),
 *     curve_similarity(), polyline_similarity*(), *_bestmatch*(),
 *     phrase_detect_language(), phrase_word_exists(), phrase_words_exists(),
 *     phrase_curves_to_svg(), curve_view() and curve_free() at the same time,
 *     also on the same const Curve. A thread must not modify or free a Curve
 *     that another thread is reading.
 *   - The configuration functions phrase_vectors_load*(),
 *     phrase_vectors_unload(), phrase_vocab_load*(), phrase_vocab_unload()
 *     and phrase_alias_add()
 *     are serialised with each other and with the initialisation. They
 *     replace data that comparisons read, so do not call them while another
 *     thread is comparing or building curves: configure first, then start the
 *     workers. (phrase_vectors_load() before the first comparison also saves
 *     decoding the embedded vectors.) Curves built before a vocabulary change
 *     must not be used after it (see Curve.eid).
 *   - -DPHRASE_CURVE_SINGLE_THREAD builds without atomics / locking, for a
 *     compiler that has none (the library is then single-threaded).
 */
void phrase_curve_init(void);

/* ------------------------------------------------------------------ */
/* Word vectors (optional)                                            */
/* ------------------------------------------------------------------ */
/*
 * By default two words are related when their points are close on the 2-D
 * chart. A 2-D chart cannot hold many independent relations at once, so the
 * scorer can instead use a real embedding: one dense vector per dictionary
 * entry (e.g. aligned fastText vectors, reduced to 64..300 dimensions),
 * compared by cosine similarity. Everything else is unchanged: the
 * dictionary, the stemmers, the language handling, the soft alignment, the
 * segment search, and the chart is still used for numbers, for the
 * contradiction (opposite pole) logic, for cross-sense links and for SVG.
 *
 * Because all languages map to the same dictionary entry, one vector per
 * entry is enough for every language ("casa", "house", "Haus" share it).
 *
 * The vectors live in a binary file made by tools/build_vectors.py (format
 * "PCV1": 16 byte header, then float32 or int8 rows, one per entry of
 * english_words[], in dictionary order). Entries without a vector (numbers,
 * words missing from the embedding) keep using the chart distance, so a
 * partial file works.
 *
 * Embedded default: a copy of words.pcv is compiled into the library
 * (phrase_vectors_data.h, made by tools/embed_vectors.py). If you never call
 * one of the load functions, the first comparison (or a call to
 * phrase_vectors_dim() / phrase_vectors_coverage()) loads it automatically.
 *   phrase_vectors_load(), _load_mem()   replace it with your own vectors; if
 *                                        the load fails (-1) the embedded
 *                                        ones stay the fallback
 *   phrase_vectors_unload()              no vectors at all: the old chart-only
 *                                        behaviour, and no automatic fallback
 *   phrase_vectors_load_embedded()       switch back to the embedded vectors
 * Compile with -DPHRASE_VECTORS_NO_EMBED to leave them out (the library is
 * then chart-only until a file is loaded, and phrase_vectors_data.h is not
 * needed).
 *
 * The automatic load is part of the one-time initialisation (see "Thread
 * safety" above). Do not load / unload while other threads compare phrases.
 */
int  phrase_vectors_load(const char *path);                /* 0 = ok, -1 = error */
int  phrase_vectors_load_mem(const void *data, size_t size); /* same, from memory */
int  phrase_vectors_load_embedded(void);   /* -1 when built with NO_EMBED     */
void phrase_vectors_unload(void);
int  phrase_vectors_dim(void);       /* dimension, 0 = no vectors loaded     */
double phrase_vectors_coverage(void);/* share of entries that have a vector  */

/* Cosine -> word similarity (see word_sim in phrase_curve.c):
 *   s = ((cos + domain boost) - FLOOR) / (1 - FLOOR), clamped to [0,1],
 *   then s^SHARPEN, then damped when the two words sit on opposite poles of
 * the chart (static embeddings put antonyms close together; the chart does
 * not). Tune FLOOR / SHARPEN on your own pairs: they depend on the vectors
 * (run build_vectors.py with --remove-pcs 1..3 for well spread cosines). */
#ifndef CURVE_VEC_FLOOR
#define CURVE_VEC_FLOOR        0.20  /* cosines below this are no match      */
#endif
#ifndef CURVE_VEC_SHARPEN
#define CURVE_VEC_SHARPEN      1.5   /* exponent on s of two different words */
#endif
#ifndef CURVE_VEC_DOMAIN_BOOST
#define CURVE_VEC_DOMAIN_BOOST 0.05  /* added to cos for same-domain words   */
#endif
/* How the vector similarity and the chart similarity of a word pair are
 * combined (both are in [0,1]):
 *   0  vectors only
 *   1  the larger of the two  (the chart keeps what it knows about your
 *      domain, the vectors add general-language relatedness)
 *   2  noisy-or: 1 - (1 - chart) * (1 - vectors)
 *   3  average
 * Pairs where either word has no vector always use the chart alone. */
#ifndef CURVE_VEC_COMBINE
#define CURVE_VEC_COMBINE      1
#endif
#ifndef CURVE_VEC_OPPOSE_DAMP
#define CURVE_VEC_OPPOSE_DAMP  1.0   /* s *= 1 - DAMP * oppose(a, b)         */
#endif
/* ------------------------------------------------------------------ */
/* Vocabulary (optional): vectors for words without a dictionary entry */
/* ------------------------------------------------------------------ */
/*
 * A word that is not in the dictionary ("apeluri", "decodorul", ...) normally
 * matches other words by spelling only. A vocabulary adds a vector for such
 * words, in the same space as the dictionary vectors, so they can be related
 * to dictionary words and to each other with the same cosine kernel
 * (CURVE_VEC_FLOOR / CURVE_VEC_SHARPEN). The better of the spelling score and
 * the vector score is used. A word found in the vocabulary also counts as
 * known when deciding whether a phrase has anything to draw.
 *
 * The vocabulary file (format "PCW1": folded keys sorted for binary search,
 * one int8 row per word) is made together with the dictionary vectors by
 * tools/build_vectors.py (--vocab-top N, --vocab-words FILE, --vocab-out
 * FILE). Words are looked up by a folded key (lowercase, diacritics removed),
 * so "Intrerup" finds "întrerup". Only words the dictionary does not know are
 * looked up; an inflected form that is not listed is tried again as its base
 * form (lucrati -> lucra), with the suffix rules of the language.
 *
 * A vocabulary is tied to the dictionary vectors it was built with (a
 * checksum of their rows): it is refused with -2 when they differ, and it is
 * dropped when the dictionary vectors are replaced by different ones or
 * unloaded. So load the dictionary vectors first (or rely on the embedded
 * ones: they are loaded automatically before a vocabulary is read).
 *
 *   phrase_vocab_load(), _load_mem()   0 = ok, -1 = unreadable / bad file,
 *                                      -2 = made for other vectors, or no
 *                                      dictionary vectors are available
 *   phrase_vocab_load_embedded()       the vocabulary compiled in with
 *                                      -DPHRASE_VOCAB_EMBED (see
 *                                      tools/embed_vectors.py); -1 without it.
 *                                      With PHRASE_VOCAB_EMBED it is loaded
 *                                      automatically on first use, like the
 *                                      embedded dictionary vectors
 *   phrase_vocab_unload()              no vocabulary (and no automatic one)
 *   phrase_vocab_size()                number of words, 0 = none
 *
 * Same threading rules as the word vectors above (see "Thread safety"). Without
 * a vocabulary the behaviour is exactly as before.
 */
int    phrase_vocab_load(const char *path);
int    phrase_vocab_load_mem(const void *data, size_t size);
int    phrase_vocab_load_embedded(void);
void   phrase_vocab_unload(void);
size_t phrase_vocab_size(void);

/* ------------------------------------------------------------------ */
/* Typo / mishearing correction (optional pre-processing)             */
/* ------------------------------------------------------------------ */
/*
 * Flags for phrase_to_polyline() and phrase_to_curve_ex(): correct the phrase
 * against the dictionary before building. Only words that are neither in the
 * dictionary (stemming included) nor in the vocabulary are touched.
 */
#define PHRASE_FIX_TYPOS 0x02

/*
 * Flag for phrase_to_polyline(), phrase_match_labels() and phrase_index_new(): the text comes from speech recognition. Words of the
 * two phrases that sound alike then match, for reduced credit, even when both
 * are real words ("citirea condorului" / "citirea contorului"), and a phrase
 * made of unknown words only is kept instead of giving no points. Set it for
 * the phrase that was heard; it is enough on one side.
 *
 * Without the flag only words the library does not know at all are compared by
 * sound ("contorolui" / "contorului").
 */
#define PHRASE_HEARD 0x04

/*
 * Returns a corrected copy of `phrase` (malloc'd, free() it), or NULL on
 * error. Words are compared by a weighted edit distance in which sounds that
 * are easily confused (b/p, d/t, b/d, m/n, vowels, ...) cost less; two words
 * may be joined ("in genta") and one word split ("cotverde").
 *
 * context: NULL-terminated list of the phrases you expect (menu labels,
 * intents); the last element must be NULL. May itself be NULL. Their words are preferred, may be domain words the dictionary
 * lacks ("dermato"), and allow more distant corrections.
 *
 * aggressive != 0: words that DO exist but occur nowhere in the context may
 * also be replaced by a similar sounding context word ("marele" -> "orele").
 * Needs a context; it can change correct words, so use it only for noisy
 * input such as speech recognition with a narrow set of expected phrases.
 */
char *phrase_correct(const char *phrase, const char *lang,
                     const char *const *context, int aggressive);

/* phrase_to_curve() with flags (0 or PHRASE_FIX_TYPOS). */
int phrase_to_curve_ex(const char *phrase, Curve *out, const char *lang,
                       int flags);

/* ------------------------------------------------------------------ */
/* Spline curve                                                       */
/* ------------------------------------------------------------------ */

/*
 * Splits `phrase` into words (anything that is neither a letter nor a digit
 * is a separator, so punctuation is ignored), looks every word up (case-insensitively, with
 * stemming for plurals, verb forms, ...) and builds a smooth Catmull-Rom
 * curve that passes through the coordinates of the words, in phrase order.
 *
 * Words that are not in the table become the virtual point
 * (CURVE_UNKNOWN_X, CURVE_UNKNOWN_Y) with the standard weight. If none of the
 * words is in the table the curve is empty. Consecutive words that map to
 * the same point (so also consecutive unknown words) are merged.
 *
 * Returns the number of control points (words used, unknown ones included;
 * may be 0, in which case the curve is empty), or -1 on invalid arguments /
 * out of memory.
 * The curve must be released with curve_free().
 */
int phrase_to_curve(const char *phrase, Curve *out, const char *lang);

void curve_free(Curve *c);

/*
 * Similarity between two curves, in [0, 1] (1 = same words or words that sit
 * at the same place of the chart, 0 = nothing in common).
 *
 * Scored on the words (control points) of the two phrases, not on the
 * sampled spline: every word is softly matched to its closest word in the
 * other phrase (kernel exp(-distance/50) on the chart, boosted for words of
 * the same domain), and the matches are also aligned in order (soft longest
 * common subsequence), so paraphrases, filler words and a different number of
 * words are handled, while word order still counts. Function words weigh
 * little, nouns and verbs more (CURVE_WEIGHT_*). An identical unknown word
 * (a name) on both sides is a perfect match; different unknown words are not.
 * Inflected forms count as the same word: two forms of one dictionary entry
 * (scoate / scoată / scos) score 1.0 minus a small penalty that grows with
 * how different the written forms are, and two words that are NOT in the
 * dictionary but share a long stem (at least 4 letters and 70% of the
 * shorter word, diacritics ignored) count as variants of one word instead of
 * as unrelated unknowns; identical unknown words (names) match exactly.
 *
 * Two different words that merely sit near each other on the chart count
 * for less than their distance suggests (the kernel is squared), so a related
 * noun cannot outweigh an exact match of another word. A word's second sense
 * can be declared in english_word_links[] (english_words.h): linked headwords
 * (root / radish) are related to the given degree however far apart they sit.
 * Words that belong together at work without meaning the same (courier, mail,
 * address; theft, police) are listed in WORD_TOPICS[] (word_aliases.h).
 *
 * Contradictions are penalised: the chart puts opposites (happy/sad,
 * good/bad, hot/cold, big/small, male/female words) on opposite sides of its
 * middle, so when a word without a counterpart sits in the same slot of the
 * alignment as an unmatched word of the other phrase from the opposite pole
 * ("the king is happy" / "the king is sad"), the score is divided by
 * 1 + 2 * (share of the phrases' importance that is contradicted). Function
 * words never count.
 *
 * Negation: when a verb of one phrase is matched by the same or a similar verb
 * of the other and only one of the two is negated ("vreau sa platesc" / "nu
 * vreau sa platesc", "it works" / "it does not work"), or the same word is
 * carried by an auxiliary with different polarity ("am internet" / "nu am
 * internet"), CURVE_NEG_SHARE is added to the contradicted share, which halves
 * the score. A phrase without a verb ("probleme cu internetul") contradicts
 * neither. Turkish verbs carry the negation as a suffix (calismiyor, gelmedi,
 * yapamam); a bare "-ma / -me" is taken as the noun ("fatura odeme") unless "!"
 * follows. Not understood: opposites ("not fast" = "slow").
 *
 * Typical values: identical 1.0, paraphrase 0.5..0.9, unrelated < 0.15,
 * same sentence with one opposite word 0.3..0.6.
 * Curves not built by phrase_to_curve()/phrase_to_polyline() (no word
 * layout) fall back to the point-based comparison (CURVE_COMPARE_POINTS,
 * CURVE_SIMILARITY_SCALE). Returns 0 if either curve is empty.
 */
double curve_similarity(const Curve *a, const Curve *b);

/* ------------------------------------------------------------------ */
/* Straight-line (polyline) variant, with partial matching            */
/* ------------------------------------------------------------------ */

#define POLY_KEEP_ALL       0
#define POLY_SKIP_STOPWORDS 1  /* ignore "the", "a", "and", "of", "to", ...
                                  (works in every language: the check is
                                  done on the English headword)           */

/* Points per segment used internally when aligning two polylines. */
#define POLY_ALIGN_POINTS_PER_SEGMENT 4

/*
 * Like phrase_to_curve(), but consecutive words are joined by straight
 * lines instead of a spline. Curve.pts holds exactly the word coordinates
 * (n == n_ctrl). With POLY_SKIP_STOPWORDS, common function words are
 * dropped (if that would leave no words at all, they are kept). Unknown
 * words become the virtual point CURVE_UNKNOWN_X/Y (see above).
 * Returns the number of words used, 0 if none were found, -1 on error.
 */
int phrase_to_polyline(const char *phrase, Curve *out, const char *lang,
                       int flags);

/*
 * Similarity in [0, 1] between a short and a long polyline: the phrase with
 * fewer words is the pattern and is matched against the long one with the
 * same soft word matching and ordered alignment as curve_similarity(), so
 * word order is respected (with a reduced weight, since word order is free in
 * many languages: "a ieșit rădăcina" / "rădăcina a ieșit") but the rest of the long phrase is (almost)
 * ignored: only a small penalty applies for long-phrase words that the
 * pattern does not cover (the credit for a matched word is bounded by the
 * pattern's own weight). This is the function to use to find which of several
 * passages a short query is about. Pattern words contradicted by an opposite word
 * of the long phrase in the same slot (see curve_similarity()) lower the
 * score. With the same number of words the score is symmetric. Returns 0 if
 * either polyline is empty.
 */
double polyline_similarity(const Curve *a, const Curve *b);

/* ------------------------------------------------------------------ */
/* Best-segment variant of polyline_similarity()                      */
/* ------------------------------------------------------------------ */

/*
 * A short relevant fragment ("nu am internet") hidden in a long, chatty text
 * ("nu am internet! atat am vrut sa spun, multumesc!") is diluted by the words
 * around it. polyline_similarity_ex() therefore works in two steps:
 *
 *   1. the two whole texts are compared (this is polyline_similarity());
 *   2. only if that score is below `segmentation_threshold`, stretches of
 *      consecutive words (segments) are compared instead, and the best
 *      score wins.
 *
 * Segments are taken from the text with more words (from both when the word
 * counts are equal; the other text is always used whole). Segment length:
 *   - from POLYSEG_MIN_WORDS (2: a segment is more than one word) up to
 *     min(words of a, words of b), but at most POLYSEG_MAX_WORDS;
 *   - exception: when one of the texts has a single word, segments have
 *     exactly one word;
 *   - the stretch equal to the whole text is not a segment.
 * A segment must start and end with a content word (not "cu", "de", "si",
 * "the", ...); function words inside a segment are fine. Exceptions that may
 * stand at either end because they carry the meaning: "nu" and "da"
 * (POLYSEG_KEEP_WORDS in phrase_curve.c), so "nu am internet" is a valid
 * segment.
 * With POLYSEG_NEED_NOUN_VERB a segment of two or more words must also
 * contain at least one noun and one verb, which are two different words
 * ("go" = noun or verb counts as one or the other, not both at once). The
 * verb may be an auxiliary ("am", "sunt", "este", "is", "will": "nu am
 * internet" = verb "am" + noun "internet"); the noun must be a content word,
 * so "nu am" alone is not a segment. The parts of speech come from
 * Curve.pos, so a word that can be several things counts for each of them. A single-word segment (the exception above) needs only
 * to be a content word. Curves without Curve.pos are not checked.
 *
 * The result is never lower than the whole-text score.
 */
#define POLYSEG_MIN_WORDS     2
#define POLYSEG_MAX_WORDS     8
#define POLYSEG_NEED_NOUN_VERB 1   /* 0 = no part-of-speech condition */

/* A segment is used only when its raw score beats the whole-text score by at
 * least this much; otherwise the whole texts stay (segment_ratio = 1.0). */
#define POLYSEG_MIN_GAIN      0.02

/* Final score of a segment = (1 - POLYSEG_WHOLE_BLEND) * segment score +
 * POLYSEG_WHOLE_BLEND * whole-text score. Breaks ties between candidates that
 * share a generic word (every label starting with "probleme cu ...").
 * 0.0 = pure segment score. */
#define POLYSEG_WHOLE_BLEND   0.15

/* Where the segment lies (filled by polyline_similarity_ex when not NULL):
 * words [start, start + len) of `a` (in_a = 1) or of `b` (in_a = 0), counted
 * in control points as returned by phrase_to_polyline(). When no segment was
 * used (segment_ratio == 1.0) it is the whole of `a`: start 0, len = words
 * of `a`, in_a = 1. */
typedef struct {
    size_t start;
    size_t len;
    int    in_a;
    double whole;   /* score of the whole texts (what polyline_similarity()
                       returns) */
} PolySegment;

/*
 * Similarity in [0, 1] between two polylines, with segment search.
 *
 *   segmentation_threshold  segments are searched only when the whole-text
 *                           score is below this value. <= 0 switches the
 *                           search off (the result is exactly
 *                           polyline_similarity()); > 1 always searches.
 *   segment_ratio           (may be NULL) receives how much of its text the
 *                           chosen segment is: 1.0 = the whole texts were
 *                           compared (no segment used); 0.5 = a segment of
 *                           50% of the words of one of the texts was used
 *                           (words of the segment / words of the text it was
 *                           taken from, always in (0, 1) for a segment).
 *   seg                     (may be NULL) the position of the segment.
 *
 * Curves that are not polylines (splines) are compared whole.
 */
double polyline_similarity_ex(const Curve *a, const Curve *b,
                              double segmentation_threshold,
                              double *segment_ratio, PolySegment *seg);

/* ------------------------------------------------------------------ */
/* Best match in a list                                               */
/* ------------------------------------------------------------------ */

/*
 * Compare `a` with each of the `count` curves in the array `list` and
 * return the index of the one with the highest similarity, provided that
 * similarity is strictly greater than `threshold` (e.g. 0.5). Returns -1 if
 * no curve is over the threshold (or on invalid arguments / count == 0).
 * On ties the lowest index wins. Empty curves never match.
 * If best_score is not NULL, it receives the winning similarity (0.0 when
 * the result is -1).
 *
 * curve_similarity_bestmatch()    scores with curve_similarity()
 *                                 (whole curve against whole curve; build
 *                                 the curves with phrase_to_curve())
 * polyline_similarity_bestmatch() scores with polyline_similarity()
 *                                 (best-matching stretch; build the curves
 *                                 with phrase_to_polyline())
 */
int curve_similarity_bestmatch(const Curve *a, const Curve *list, size_t count,
                               double threshold, double *best_score);
int polyline_similarity_bestmatch(const Curve *a, const Curve *list, size_t count,
                                  double threshold, double *best_score);

/* Same as polyline_similarity_bestmatch() but scores every entry with
 * polyline_similarity_ex(a, list[i], segmentation_threshold, ...). best_ratio
 * and best_seg (both may be NULL) describe the winning entry. */
int polyline_similarity_bestmatch_ex(const Curve *a, const Curve *list,
                                     size_t count, double threshold,
                                     double segmentation_threshold,
                                     double *best_score, double *best_ratio,
                                     PolySegment *best_seg);

/* ------------------------------------------------------------------ */
/* Choosing a label (intent, menu entry) for a text                   */
/* ------------------------------------------------------------------ */

/* Similarity in [0,1] of the overall subject of two phrases: the cosine of
 * their mean word vectors (function words and words such as "want", "please",
 * "how" hardly count), through the CURVE_VEC_FLOOR / CURVE_VEC_SHARPEN
 * kernel. No word order, no negation. 0 without word vectors. */
double phrase_sentence_similarity(const Curve *a, const Curve *b);

#define PHRASE_MATCH_SENTENCE 0.5  /* share of the sentence similarity; the   */
                                   /* rest is polyline_similarity_ex()        */
#define PHRASE_MATCH_SEGMENT  0.7  /* its segmentation_threshold              */

typedef struct {
    int    index;          /* best label, -1 = none                           */
    double score;          /* its score, [0,1]                                */
    int    second;         /* runner-up, -1 = none                            */
    double second_score;
    double margin;         /* score - second_score: when it is small, ask     */
                           /* ("did you mean ... or ...?")                    */
    int    corrected;      /* 1 = it was found in the corrected text, see     */
                           /* PHRASE_HEARD: better ask before acting on it    */
} PhraseMatch;

/*
 * Finds the label that `text` is about. A label may list other ways of saying
 * it in ( ), separated by |, as in phrase_structurize():
 *
 *   "plata facturii(vreau sa platesc|unde pot plati|achitare factura)"
 *
 * The score of a label is the best one among its name and its expressions:
 * the mean of polyline_similarity_ex() and phrase_sentence_similarity(), both
 * lowered by contradictions (negation included). The scores are not those of
 * polyline_similarity_bestmatch(): choose the thresholds again.
 *
 * lang NULL / "" / "auto": one language is detected for the whole list, and
 * the text is read in it too when at least half of its words exist there.
 * flags: as for phrase_to_polyline(); 0 is recommended, PHRASE_HEARD for text
 * from speech recognition: unless the text itself matches clearly, it is also
 * read as phrase_heard_as() corrects it with the words of the labels ("in
 * genta" -> "urgenta"). That reading counts PHRASE_HEARD_SCALE and sets
 * out->corrected when it wins.
 * Returns the index of the best label, -1 when nothing matched at all; no
 * threshold is applied. *out (may be NULL) receives the details.
 */
int phrase_match_labels(const char *text, const char *const *labels,
                        size_t count, const char *lang, int flags,
                        PhraseMatch *out);

#ifndef PHRASE_HEARD_SCALE
#define PHRASE_HEARD_SCALE    0.90 /* what a score of corrected text is worth */
#endif
#ifndef PHRASE_HEARD_CLEAR
#define PHRASE_HEARD_CLEAR    0.50 /* no correction when the text as it is    */
#endif                             /* scores this much ...                    */
#define PHRASE_HEARD_MARGIN   0.10 /* ... and leads by this much              */
#define PHRASE_HEARD_MAX_LIST 200  /* longer lists are not used: among so many */
                                   /* words something always sounds alike      */

/* `text` corrected with phrase_correct(), the words of the list (labels,
 * phrases, NULL entries allowed) being the expected ones. malloc'd, free() it;
 * NULL when there is nothing to correct or the list is too long. */
char *phrase_heard_as(const char *text, const char *const *list, size_t count,
                      const char *lang);

/* The phrase of a list most similar to `text`: as *_similarity_bestmatch(),
 * from the texts. With PHRASE_HEARD in flags the list also serves to correct
 * the text, as in phrase_match_labels().
 *
 * Both functions read a label in several ways and keep the best score: as it
 * is, with its typing errors corrected ("aquisitions"), and each alternative of
 * "secretariat/post office" ('/' or '|') alone. The labels may be in another
 * language than the text. */
typedef struct {
    const char *lang;      /* NULL = detect                                   */
    int    flags;          /* as for phrase_to_polyline()                     */
    int    curves;         /* 1 = phrase_to_curve() and curve_similarity()    */
    double threshold;      /* only scores above it count                      */
    double min_ratio;      /* >= 1: polyline_similarity(); below 1:           */
                           /* polyline_similarity_ex(), segments of at least  */
                           /* this share of the words                         */
} PhraseBestOpt;

/* Returns the index, -1 = none. opt NULL: { NULL, 0, 0, 0.0, 1.0 }. scores (may
 * be NULL) receives count values, -1 = not above the threshold. *heard_as (may
 * be NULL) is the corrected text when the best score comes from it (free() it),
 * else NULL. */
int phrase_bestmatch(const char *text, const char *const *list, size_t count,
                     const PhraseBestOpt *opt, double *scores, double *score,
                     char **heard_as);

/* Name of such a label, without the ( ) part; malloc'd, free() it. */
char *phrase_label_name(const char *label);

/* ------------------------------------------------------------------ */
/* One phrase against many (thousands)                                */
/* ------------------------------------------------------------------ */
/*
 * polyline_similarity_bestmatch() compares the query with every curve in
 * turn. For a large list that does not change with every query, build an index
 * once and search it: the scores are the same, the search is a hundred times
 * faster or more, because equal words are compared once and only the phrases
 * that can still win are scored.
 *
 *   PhraseIndex *ix = phrase_index_new(phrases, 10000, "ro", 0);
 *   PhraseHit hit[5];
 *   size_t n = phrase_index_search(ix, text, 0.3, 0.0, hit, 5);
 *   if (n) puts(phrases[hit[0].index]);
 *   phrase_index_free(ix);
 *
 * An index holds what it needs: the phrases may be freed after the call. Any
 * number of threads may search one index at the same time; phrase_index_add()
 * and phrase_index_free() need it for themselves. Build it after
 * phrase_alias_add() and after loading vectors or a vocabulary; when these
 * change, build it again.
 */
typedef struct PhraseIndex PhraseIndex;

typedef struct {
    size_t index;          /* position of the phrase in the list            */
    double score;          /* polyline_similarity_ex(text, phrase), [0,1]   */
    double ratio;          /* its segment_ratio: 1.0 = whole texts          */
} PhraseHit;

/* lang NULL / "" / "auto": one language is detected for the whole list.
 * flags: as for phrase_to_polyline(). count may be 0 (phrases NULL): add them
 * later. NULL entries count as empty phrases. NULL on out of memory. */
PhraseIndex *phrase_index_new(const char *const *phrases, size_t count,
                              const char *lang, int flags);

/* Appends a phrase; returns its index, -1 on error. */
long phrase_index_add(PhraseIndex *ix, const char *phrase);

/* Finds the (at most) `max` best phrases for `text` with a score above
 * `threshold`, best first (equal scores: lowest index first), and returns how
 * many there are. segmentation_threshold: as in polyline_similarity_ex();
 * 0 = whole texts only, which is faster. The text is read in the language of
 * the index when at least half of its words exist there. */
size_t phrase_index_search(const PhraseIndex *ix, const char *text,
                           double threshold, double segmentation_threshold,
                           PhraseHit *out, size_t max);

size_t phrase_index_count(const PhraseIndex *ix);
void   phrase_index_free(PhraseIndex *ix);

/* ------------------------------------------------------------------ */
/* Document splitting (txt / md) for retrieval                        */
/* ------------------------------------------------------------------ */

/*
 * Turns a whole document into a list of small passages, each one short
 * enough to be a good polyline: build one polyline per passage, then find
 * the passage a short query is about with polyline_similarity_bestmatch().
 *
 *   size_t n, cn;
 *   PhraseChunk *docs = phrase_document_split(text, &n, 0, 0, 0);
 *   Curve *cv = phrase_document_to_polylines(docs, NULL, POLY_SKIP_STOPWORDS, &cn);
 *   Curve q;
 *   phrase_to_polyline("how do I reset my password", &q, NULL, POLY_SKIP_STOPWORDS);
 *   double score;
 *   int best = polyline_similarity_bestmatch(&q, cv, cn, 0.3, &score);
 *   if (best >= 0) puts(docs[best].text);        (cv[i] belongs to docs[i])
 *   curve_free(&q);
 *   phrase_document_curves_free(cv, cn);
 *   phrase_document_free(docs);
 */
/*
 * Rich text support: HTML, PDF, DOCX and ODT (OpenDocument text) input, with
 * the ZIP / XML / inflate / font-decoding code it needs, is built in by
 * default. Compile phrase_curve.c with -DPHRASE_NO_RICH_TEXT to leave all of it
 * out (a much smaller library when you only index plain text and markdown).
 * Then:
 *   - txt and md are handled exactly as before;
 *   - phrase_document_split*() return NULL for a PDF ("%PDF-" header or
 *     PHRASE_DOC_PDF), for a Word / OpenDocument file ("PK\3\4" header or
 *     PHRASE_DOC_DOCX / PHRASE_DOC_ODT) and when PHRASE_DOC_HTML is requested;
 *   - HTML is not detected: a web page is split as plain text (tags and
 *     entities are not interpreted), and PHRASE_DOC_HTML_ALL has no effect;
 *   - phrase_pdf_text(), phrase_docx_text() and phrase_odt_text() still exist
 *     (so the program links) but always return NULL, with *out_len = 0.
 * The PHRASE_DOC_* flag values and PhraseChunk do not change. PHRASE_RICH_TEXT
 * is defined by this header when rich text support is built in; check it with
 * #ifdef if your code has to know. Define PHRASE_NO_RICH_TEXT for the library
 * and for every file that includes this header (the macro is the only switch).
 */
#ifndef PHRASE_NO_RICH_TEXT
#define PHRASE_RICH_TEXT 1
#endif

typedef struct {
    char  *text;      /* the passage, malloc'd, one line (single blanks, no  */
                      /* markdown marks / URLs); NULL only in the terminator */
    char  *heading;   /* nearest heading above it (md), malloc'd, or NULL    */
    size_t offset;    /* byte range of the source paragraph(s) it comes from */
    size_t length;    /* in the document (a passage cut out of a long        */
                      /* paragraph reports the whole paragraph)              */
    size_t line;      /* 1-based line where it starts                        */
    size_t page;      /* PDF: 1-based page of the passage; 0 for other input */
    size_t n_words;   /* words of text, counted as phrase_to_curve() does    */
} PhraseChunk;

#define PHRASE_DOC_AUTO            0     /* markdown is detected             */
#define PHRASE_DOC_MARKDOWN        0x01  /* force markdown handling          */
#define PHRASE_DOC_PLAIN           0x02  /* force plain text                 */
#define PHRASE_DOC_KEEP_CODE       0x04  /* keep fenced code blocks (md)     */
#define PHRASE_DOC_HEADING_IN_TEXT 0x08  /* prefix every passage with its    */
                                         /* heading ("Heading. text")        */
#define PHRASE_DOC_OVERLAP         0x10  /* when a long paragraph is cut, the*/
                                         /* last sentence of a passage also  */
                                         /* opens the next one               */
#define PHRASE_DOC_HTML            0x20  /* force HTML (a web page); it is   */
                                         /* also detected: a document that   */
                                         /* starts with a tag such as        */
                                         /* <!doctype html>, <html>, <p>...  */
#define PHRASE_DOC_HTML_ALL        0x40  /* HTML: keep <nav> <aside> <footer>*/
                                         /* and the part outside <main>      */
#define PHRASE_DOC_PDF             0x80  /* force PDF (also detected by its  */
                                         /* "%PDF-" header; binary input:    */
                                         /* use _buffer or _file)            */
#define PHRASE_DOC_ODT             0x200 /* force ODT (OpenDocument text);   */
                                         /* a ZIP is tried as DOCX, then ODT */
#define PHRASE_DOC_DOCX            0x100 /* force DOCX (also detected by the */
                                         /* "PK\3\4" ZIP header; binary     */
                                         /* input: use _buffer or _file)     */

#define PHRASE_DOC_DEFAULT_MAX_WORDS 48  /* used when max_words == 0         */
#define PHRASE_DOC_DEFAULT_MIN_WORDS 8   /* used when min_words == 0         */

/*
 * Splits `text` (UTF-8, LF / CRLF / CR line ends, optional BOM; txt or md)
 * into passages and returns them as a malloc'd array ended by an entry whose
 * text is NULL (so the count is optional: *count, when `count` is not NULL,
 * receives it). Returns NULL only on out of memory or text == NULL; an empty
 * document gives a list holding just the terminator. Release with
 * phrase_document_free().
 *
 *   - paragraphs (blank-line separated) and list items are the units;
 *   - a unit longer than max_words (0 = PHRASE_DOC_DEFAULT_MAX_WORDS) is cut
 *     at sentence ends, in groups of whole sentences of at most max_words
 *     words; a single sentence longer than that is cut every max_words words;
 *   - a unit shorter than min_words (0 = PHRASE_DOC_DEFAULT_MIN_WORDS) is
 *     merged with the next one when the result fits in max_words and both lie
 *     under the same heading (pass min_words = 1 to never merge);
 *   - markdown (detected from # headings, ``` fences or images, or forced
 *     with PHRASE_DOC_MARKDOWN): headings (also setext) are not passages but
 *     become the `heading` of what follows and stop merging; YAML front
 *     matter, fenced code (unless KEEP_CODE), table separator rows and rules
 *     are dropped; emphasis marks, `code` ticks, link targets, [12]
 *     footnotes, HTML tags and table bars are removed, link / image text is
 *     kept. In plain text only rules (--- === ***), block quote marks (>),
 *     list markers and URLs are treated specially (URLs are dropped in both,
 *     since they would only become unknown words);
 *   - HTML (a web page, UTF-8; detected, or forced with PHRASE_DOC_HTML):
 *     the text is extracted first. <title> becomes the first heading;
 *     h1..h6 become headings; p, div, section, li, tr, blockquote ... are
 *     paragraph breaks and every <li> is its own unit; <br> is a line break
 *     inside a paragraph, <hr> a section break. Dropped with their content:
 *     script, style, head, svg, iframe, noscript, template, canvas, select,
 *     button, <pre> (unless KEEP_CODE) and, unless PHRASE_DOC_HTML_ALL, nav,
 *     aside and footer; and when the page has a <main>, only that is read
 *     (PHRASE_DOC_HTML_ALL reads the whole body). Comments are ignored and
 *     entities (&amp; &eacute; &#8217; &#x2019; ...) are decoded. `offset`,
 *     `length` and `line` refer to the original HTML source. Other charsets
 *     (windows-1250, ISO-8859-x) must be converted to UTF-8 first; fetching
 *     the page is up to the caller (the library only gets the bytes).
 *   - PDF (phrase_document_split_buffer() / _file(); a PDF holds NUL bytes, so
 *     the plain NUL-terminated entry point cannot take it): the text layer is
 *     extracted without any library (see phrase_pdf_text()); pages give
 *     `page`; `offset`, `length` and `line` refer to the text that
 *     phrase_pdf_text() returns (with its form feeds taken out), not to the
 *     binary file. Lines of a paragraph are joined (a hyphen at the end of a
 *     line before a lowercase letter is dropped), paragraphs are recognised
 *     by their vertical gaps, and lines set in a noticeably larger size than
 *     the body text (>= 1.15 x the most common size) become headings. NULL
 *     for an encrypted or damaged file.
 *   - DOCX (Word, via phrase_document_split_buffer() / _file()): the ZIP is
 *     opened and word/document.xml read. Heading styles (Heading N, Title,
 *     Subtitle, outline levels) become headings, numbered / bulleted
 *     paragraphs separate units like markdown list items, a table row is
 *     one unit, tracked deletions and field codes are skipped, headers,
 *     footers, footnotes and comments are not read. `offset`, `length` and
 *     `line` refer to the text phrase_docx_text() returns (headings and list
 *     marks removed), not to the binary file. NULL for a ZIP that is not a
 *     .docx (an .xlsx, an .odt ...) or a damaged one.
 *   - ODT (OpenDocument text, same entry points as DOCX; a ZIP is tried as a
 *     Word file first, then as OpenDocument): content.xml is read; text:h
 *     headings, list items, one unit per table row; tracked changes,
 *     footnotes, comments and generated indexes are skipped. Offsets refer
 *     to the text phrase_odt_text() returns. NULL for another kind of ZIP.
 *   - sentences end at . ! ? … ؟ 。 followed by a blank, except after an
 *     initial, a common abbreviation (Dr, Mr, Prof, vs, nr, ...) or before a
 *     lowercase letter.
 * Passages are in document order, so index i of the list matches index i of
 * phrase_document_to_polylines().
 */
PhraseChunk *phrase_document_split(const char *text, size_t *count,
                                   size_t max_words, size_t min_words,
                                   int flags);

/* Like phrase_document_split() for data[0..len) that need not be NUL
 * terminated (a PDF, or any file read into memory). */
PhraseChunk *phrase_document_split_buffer(const void *data, size_t len,
                                          size_t *count, size_t max_words,
                                          size_t min_words, int flags);

/* Text layer of a PDF held in data[0..len), malloc'd, NUL terminated:
 * paragraphs are separated by blank lines and every page starts with a form
 * feed ('\f'); *out_len (may be NULL) is the length. NULL for something that
 * is not a PDF, an encrypted PDF or on out of memory. Pure scans without a
 * text layer give pages with no text (they need OCR). Free with free().
 * Supported: Flate / ASCIIHex / ASCII85 streams, object streams, text
 * through ToUnicode CMaps or simple encodings (WinAnsi, MacRoman, Standard,
 * /Differences); not supported: encryption, LZW, fonts without any usable
 * mapping. */
char *phrase_pdf_text(const void *data, size_t len, size_t *out_len);

/* Text of an OpenDocument text file (.odt) held in data[0..len): as
 * phrase_docx_text(). NULL if it is not an OpenDocument file or on out of
 * memory. Free with free(). */
char *phrase_odt_text(const void *data, size_t len, size_t *out_len);

/* Text of a Word .docx held in data[0..len), malloc'd, NUL terminated:
 * paragraphs separated by blank lines, headings as "# title", list items as
 * "- item". NULL if it is not a .docx or on out of memory. Free with free(). */
char *phrase_docx_text(const void *data, size_t len, size_t *out_len);

/* Reads the whole file `path` (a .txt, .md, .html, .pdf or .docx file) and calls
 * phrase_document_split_buffer() on it.
 * NULL if the file cannot be read or on out of memory. */
PhraseChunk *phrase_document_split_file(const char *path, size_t *count,
                                        size_t max_words, size_t min_words,
                                        int flags);

void phrase_document_free(PhraseChunk *chunks);

/*
 * Builds the polyline of every passage (phrase_to_polyline() with `flags`:
 * 0, POLY_SKIP_STOPWORDS, PHRASE_FIX_TYPOS). Returns a malloc'd array with
 * one Curve per passage, same order (a passage without words gives an empty
 * Curve, so the indexes always match); *count (may be NULL) receives its
 * size. `lang`: as in "Language selection"; NULL or "auto" detects ONE
 * language for the whole document from its first passages. Release with
 * phrase_document_curves_free(). NULL on out of memory or chunks == NULL.
 */
Curve *phrase_document_to_polylines(const PhraseChunk *chunks, const char *lang,
                                    int flags, size_t *count);
void phrase_document_curves_free(Curve *list, size_t count);

/* ------------------------------------------------------------------ */
/* Dictionary lookups                                                 */
/* ------------------------------------------------------------------ */

/*
 * Does `word` exist in the dictionary? Returns 1 if it does, 0 if not.
 * Lookup is the same as the one used to build curves: case-insensitive,
 * with stemming (plurals, verb forms, ...), and for every language except
 * English also without diacritics. `language` is as described under "Language selection":
 * NULL or "auto" detects the language of the word and falls back to "en".
 *
 * Letters are taken as the word; anything else around them (spaces,
 * punctuation) is ignored. If the string actually holds several words,
 * the result is 1 only if every one of them exists. Returns 0 for NULL or
 * a string without letters.
 */
int phrase_word_exists(const char *word, const char *language);

/*
 * Teaches the library a word: `word` of language `lang` (give it explicitly)
 * becomes another name of the dictionary entry whose English headword is
 * `headword`. Use it for the vocabulary of your field:
 *
 *   phrase_alias_add("robinet", "valve", "ro");
 *   phrase_alias_add("sold", "balance", "ro");
 *
 * Give the base form; inflected forms ("robinetul", "soldului") are found
 * with the suffix rules of the language. If the dictionary already knows the
 * word (sold = hip), the new meaning is added as another sense. Adding a word
 * again replaces its headword. A few everyday Romanian words are built in
 * (ALIAS_BUILTIN in phrase_curve.c).
 * Returns 0, or -1 when `headword` is not in the dictionary or out of memory.
 * A configuration function: see "Thread safety". Curves built earlier keep
 * the old meaning.
 */
int phrase_alias_add(const char *word, const char *headword, const char *lang);

/* Adds a proper name. type: "prenume", "judet", "localitate" (or another word
 * for them, see phrase_structurize()), or a kind of your own, which "@kind" in
 * a template then stands for: phrase_name_add("strada", "Aleea Rozelor", "ro").
 * Names equal only themselves: "din Cluj" and "din Brasov" are not similar.
 * "~Name": also a common word, taken as the name only with a capital letter or
 * after words such as "ma numesc", "orasul". Returns 0, or -1 on error. Call it
 * at start-up, before other threads use the library. */
int phrase_name_add(const char *type, const char *name, const char *lang);

/*
 * Fraction of the words of `phrase` that exist in the dictionary, in
 * [0, 1]: 0 = none of them, 1 = all of them, 0.5 = half, 0.333 = a third...
 * The phrase is split into words exactly as phrase_to_curve() does, and
 * every occurrence counts (a repeated word counts each time). Returns 0.0
 * for NULL or a phrase without words.
 */
double phrase_words_exists(const char *phrase, const char *language);

/* ------------------------------------------------------------------ */
/* SVG output                                                         */
/* ------------------------------------------------------------------ */

/*
 * Draws the plane and `curve_list_size` curves (from phrase_to_curve()) or
 * polylines (from phrase_to_polyline()) and returns the result as a
 * NUL-terminated SVG document in a malloc'd string; release it with free().
 *
 * The plane is a 850 x 850 canvas in chart units (x to the right, y
 * downwards, as in the dictionary) with a grid every 100 units, and every
 * dictionary word as a faint dot. Each curve is drawn as a solid thick line
 * in its own colour. Every word (control point) of a curve is marked on the
 * line: nouns with a full square, verbs with a full circle, all other words
 * (and unknown words) with a small dot, and its text is written next to the
 * marker, small, in the colour of the line. A curve built by hand without
 * Curve.word / Curve.kind gets only a dot at its first point. A legend lists
 * the curves as #1, #2, ... in list order, and the three marker shapes. Empty curves are skipped
 * (they only keep their number). Numbers are written with '.' whatever the
 * locale.
 *
 * Returns NULL on out of memory, or if curve_list is NULL while
 * curve_list_size > 0. With curve_list_size == 0 only the plane is drawn.
 */
char *phrase_curves_to_svg(const Curve *curve_list, size_t curve_list_size);

/* ------------------------------------------------------------------ */
/* Structured extraction: fill a JSON template from free text         */
/* ------------------------------------------------------------------ */

/* Tunables of phrase_structurize(). */
#define PHRASE_STRUCT_THRESHOLD     0.50 /* similarity for a value / flag  */
#define PHRASE_STRUCT_CUE_THRESHOLD 0.35 /* similarity for "what is asked" */
#define PHRASE_STRUCT_FLAG_THRESHOLD 0.60 /* similarity for a flag (1/0)   */
#define PHRASE_STRUCT_SPELLING      0.80 /* spelling ratio for literals    */
#define PHRASE_STRUCT_NEAR          8    /* words between a cue and its value */

/*
 * Reads `text` (what somebody said or wrote, e.g. a speech recognition
 * result) and returns the `json` template populated with what it says, as a
 * malloc'd, NUL-terminated JSON string (free() it); NULL on a template that
 * cannot be read or out of memory. `lang` is as everywhere ("ro", "en", ...;
 * NULL or "auto" detects it from the text).
 *
 * The template is one JSON object; the value of each key says what to look
 * for, the key may carry hints in ( ):
 *
 *   "name": ""                    any string: the words that follow the key
 *                                 (or its hint) in the text, capitalised or
 *                                 unknown words first ("Vasile Ion").
 *   "place(where we meet)": "home|park|other"
 *                                 one of the listed values. Each value may
 *                                 have its own expressions:
 *                                 "high(income over 4500)|low". The first
 *                                 value is not special; "other" (altul,
 *                                 autre, ...) is chosen when the key was
 *                                 asked but none of the values matched
 *                                 An expression may be a range of numbers:
 *                                 "high(>=4000)|mid(1600-3999)|none(<1600)"
 *   "amount due": 0               a number (any number except 1): digits
 *                                 (100000, 100 000, 100.000, 2,5); written
 *                                 forms (zece mii, 10 milioane, 10k) are
 *                                 returned as the text found unless
 *                                 PHRASE_STRUCT_NUM_TRANSLATE is set
 *   "can come": 1                 flag (the value 1, or 1/0): 1 when the key's
 *                                 expression matches the text, 0 when it
 *                                 matches but is negated ("nu pot veni",
 *                                 "I can't come")
 *   "hobbies": ["hiking(do you like walking/hiking)", "walking"]
 *                                 an array: every listed value that matches,
 *                                 with the same ( ) notation as above
 *
 *   "county": "@judet"            a proper name of that kind (word_names.h, or
 *                                 added with phrase_name_add()), in its proper
 *                                 spelling: "din iasi" -> "Iași". Kinds:
 *                                   @prenume  @first_name ...  a first name
 *                                   @nume     @name ...  first name + surname
 *                                   @nume_familie  @surname ...  the surname
 *                                   @judet    @county @region @state ...
 *                                   @localitate @oras @city @town ...
 *                                 or your own ("@strada"). In Romanian the
 *                                 county also follows from the town. A name
 *                                 misheard after "din", "orasul" ... is
 *                                 recognised by its sound ("bucur esti").
 *
 *   "when": "@data"               a date, returned as ISO "2026-12-10":
 *                                 "maine", "peste 3 zile", "acum doua
 *                                 saptamani", "sambata" (the next one),
 *                                 "sambata viitoare" (the one of next week),
 *                                 "luni saptamana viitoare", "10 decembrie"
 *                                 (this year), "pe 5" (the next 5th),
 *                                 "10.12.2026" (in English 12/10/2026).
 *                                 "31 februarie", "saptamana viitoare" are no
 *                                 dates. Names: @data @date @datum @fecha
 *                                 @tarih. @data_viitoare / @future_date never
 *                                 gives a day before today ("5 ianuarie" said
 *                                 in December is next year's), @data_trecuta /
 *                                 @past_date never one after it.
 *   "at": "@ora"                  a time of day, returned as "HH:MM": "la ora 10
 *                                 si jumatate", "8 fara un sfert", "diseara la
 *                                 8", "peste doua ore", "la pranz". Hours 1 to 6
 *                                 without a part of the day are in the afternoon
 *                                 ("la 3" = 15:00). Names: @ora @time @hora
 *                                 @heure @uhrzeit @saat @tijd @tid @ido.
 *                                 "Now" is the local time of the machine; to set
 *                                 it, pass "$now": "2026-12-31T09:20" among the
 *                                 known values of phrase_structurize_known().
 *   A short answer to a template that asks only for the name (or for one place,
 *   day or hour) needs no introduction: "Popescu", "da, Popescu", "10". When the
 *   template has other keys too, pass the asked ones as empty known values
 *   ({"nume": ""}).
 *
 * ( ) holds the expressions to look for, separated by | (the key's own name
 * is used when there is none). They are matched by meaning, with the same
 * polyline similarity as the rest of the library (so "doresc sa fiu
 * contactat" matches "doreste sa fie contactat", in any supported language,
 * the expression and the text may even be in different ones), and, for
 * values, by spelling too, so a misheard "bucur esti" still gives
 * "Bucuresti". The text is first corrected against the expected values with
 * phrase_correct(). A word of the text is used by one key only: the number in
 * "venituri peste 4500" is not the "amount due".
 *
 * The result keeps the keys in the template's order, without the ( ) part.
 * A value that is not in the text is "" (for every type) and its key is
 * listed in "$missing", which is added only when something is missing.
 * "please_clarify" is then added too: a sentence that asks for those fields, in
 * the language used: "Va rugam sa specificati suma, contact si servicii!"
 * (with diacritics). The fields are called by their keys, "_" read as a space.
 * A key can carry the name to say in [ ], in front of the ( ) part:
 * "suma[suma dorita](cat doriti)": 0 is returned as "suma" and asked for as
 * "suma dorita". Without a ( ) part that name is also listened for.
 * Comments and other junk around the entries of the template (and trailing
 * commas) are ignored.
 *
 * Example:
 *   char *r = phrase_structurize(
 *       "{\"nume(cum te numesti)\": \"\", \"judetul\": \"Constanta|Cluj\","
 *       " \"suma\": 0, \"contact(doreste sa fie contactat)\": 1}",
 *       "Ma numesc Vasile Ion, sunt din Constanta, doresc 100000 de lei. "
 *       "Doresc sa fiu contactat", "ro");
 *   -> {"nume": "Vasile Ion", "judetul": "Constanta", "suma": 100000,
 *       "contact": 1}
 */
char *phrase_structurize(const char *json, const char *text, const char *lang);

/*
 * phrase_structurize() with options (flags ORed together; all off by default):
 *
 *   PHRASE_STRUCT_NUM_TRANSLATE  number keys: a number written with words or
 *       with a multiplier ("zece mii", "10 milioane", "10k") is returned as
 *       the number (10000, 10000000), also when the words are misspelled
 *       ("zeci milllione"). Without it such a value is returned as the text
 *       found ("10 milioane"); plain digits ("100000", "25.000") are always
 *       numbers.
 *   PHRASE_STRUCT_NUM_CONCAT     number keys collect every number of the text
 *       (that no other key used), in order, and return their digits joined:
 *       "1,2,5 zece, 25 si cred ca si 40" -> 125102540 (a string, quoted, when
 *       it has more than 15 digits or starts with 0). A comma separates
 *       numbers here ("1,2" is 1 and 2); it is a thousands separator only
 *       before exactly three digits ("1,500"). Implies NUM_TRANSLATE.
 *       A key that asks for money ("suma", "venit", "price") is never joined:
 *       it gets the one number that fits ("5000 de lei pe 5 ani" -> 5000).
 *   PHRASE_STRUCT_NUM_ARRAY      the same numbers as an array of strings:
 *       ["1", "2", "5", "10", "25", "40"]. Wins over NUM_CONCAT. Implies
 *       NUM_TRANSLATE.
 *   PHRASE_STRUCT_OLD_LEI        Romanian: amounts said in millions are old
 *       lei ("pensie de 27 de milioane" -> 2700), unless "ron", "lei noi",
 *       "euro" follows. "... milioane vechi" is always converted.
 *   PHRASE_STRUCT_SPECULATE      a string key ("name": "") that was not found
 *       takes the first run of words that nothing else explains: words that
 *       are not in the dictionary (or capitalised words inside a sentence)
 *       and that no other key used. "vasile ion si vreau un credit" -> name
 *       "vasile ion"; in "constanta si vreau un credit" "constanta" belongs to
 *       the list "constanta|bucuresti" and is not taken as a name.
 */
#define PHRASE_STRUCT_NUM_TRANSLATE 0x01
#define PHRASE_STRUCT_NUM_CONCAT    0x02
#define PHRASE_STRUCT_NUM_ARRAY     0x04
#define PHRASE_STRUCT_SPECULATE     0x08
#define PHRASE_STRUCT_OLD_LEI       0x10

char *phrase_structurize_ex(const char *json, const char *text, const char *lang,
                            int flags);

/*
 * The same with what is known already: `known` is a JSON object, usually the
 * result of the call before (or NULL). Its values are taken over, the text
 * fills in the rest, and "$missing" / "please_clarify" name what is still open:
 *
 *   result = NULL;
 *   do {
 *       text = <what the caller says>;
 *       result = phrase_structurize_known(template, text, "ro",
 *                                         PHRASE_STRUCT_SPECULATE, result);
 *       <say "please_clarify" when there is one>
 *   } while (there was one);           (free() the former result each time)
 *
 *   - Keys the template does not have, empty values, and values the template
 *     does not allow (a county that is not in the list) are ignored.
 *   - A missing key has the first choice of what the text says. A known value
 *     changes only when the text names it ("suma este 600") or, for a value
 *     from a list, takes it back ("nu, din Cluj"); when no string is open, which
 *     could contain it ("strada Cluj 5"), saying another value is enough. Lists grow, and lose what is
 *     refused ("nu mai vreau internet").
 *   - When `known` has a key of the template, even an empty one, a question was
 *     asked: "da" / "nu" then answers the only flag that is still open, and with
 *     PHRASE_STRUCT_SPECULATE a short answer is the value of the only string
 *     that is still open ("strada Florilor 5").
 */
char *phrase_structurize_known(const char *json, const char *text, const char *lang,
                               int flags, const char *known);

#endif
