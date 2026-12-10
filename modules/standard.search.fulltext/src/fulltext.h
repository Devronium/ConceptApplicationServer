/*
 * fulltext - compact single-file full-text index (C99, POSIX)
 *
 * - Stores only a hashed inverted index (stems -> doc ids + positions) and the
 *   document keys.  The document text itself is never stored.
 * - 64-bit document ids, delta/varint compressed postings, immutable segments
 *   merged in the background (log-structured), so the index is not limited by RAM.
 * - whole-file locking (flock on POSIX, LockFileEx on Windows): shared lock for searches, exclusive lock for commits.
 * - Stemmers: the official Snowball stemmers for english, romanian, german, french, spanish,
 *   portuguese, hungarian, turkish, arabic, swedish, norwegian, finnish and russian (see stemmers/).  Matching is case- and
 *   accent-insensitive (Arabic: also ignores diacritics and tatweel).
 *
 * Query syntax:   word  +mustword  -notword  "exact phrase"  +"must phrase"  -"not phrase"
 *   - if the query has at least one + clause, every + clause must match;
 *     plain words then only add to the score.
 *   - otherwise a document must match at least one plain clause.
 *   - a query made only of - clauses returns nothing.
 *   - results are ordered by score (BM25-like, no length normalisation), then by insertion order.
 */
#ifndef FULLTEXT_H
#define FULLTEXT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct fulltext fulltext;

/* flags for fulltext_new() */
#define FULLTEXT_REOPEN 1  /* open + lock + close the file for every add/remove/search.
                              Every add/remove is committed immediately, every search sees
                              the latest data written by anybody. */
#define FULLTEXT_NOSYNC 2  /* do not fsync (faster, but not crash safe) */
#define FULLTEXT_UPDATE_OR_ADD 4 /* fulltext_add() replaces the document(s) already stored under the key
                              (update) or just adds it if the key does not exist yet.  In REOPEN mode
                              the removal of the old version and the add of the new one are committed
                              together, so other processes see either the old or the new version.
                              The new version counts as newly inserted for result tie-breaking. */

typedef struct {
    size_t    count;   /* number of entries in keys[]/scores[] (the requested window) */
    uint64_t  total;   /* total number of matching documents */
    char    **keys;    /* count NUL terminated keys */
    double   *scores;  /* count scores */
} fulltext_results;

/* Open (or create) the store.
 * language: "english", "romanian", "german", "french", "spanish", "portuguese", "hungarian",
 * "turkish", "arabic", "swedish", "norwegian", "finnish", "russian" (or "en", "ro", "de", "fr", "es",
 * "pt", "hu", "tr", "ar", "sv", "no", "fi", "ru") or "none" (no stemming).
 * NULL = use the language the file
 * was created with (english for a new file). A different language than the file's fails (EINVAL).
 * Returns NULL and sets errno on failure. */
fulltext *fulltext_new(const char *store_file_name, const char *language, unsigned flags);

/* Index a document under key. Several documents may share a key, unless the store was opened with
 * FULLTEXT_UPDATE_OR_ADD, in which case an existing key is updated (old version kept on error).
 * 0 on success, -1 on error. */
int fulltext_add(fulltext *ft, const char *document_text, const char *key);

/* Remove every document that was added with this key. Returns the number of documents
 * removed, or -1 on error.  (The document text is not needed - it is not stored.) */
int fulltext_remove(fulltext *ft, const char *key);

/* Search. Returns the keys of results [start, start+len) ordered by relevance. NULL on error.
 * Free with fulltext_results_free(). */
fulltext_results *fulltext_search(fulltext *ft, const char *query, uint64_t start, uint64_t len);
void fulltext_results_free(fulltext_results *r);

/* Write everything pending to disk (adds are buffered in RAM unless FULLTEXT_REOPEN). */
int fulltext_flush(fulltext *ft);

/* Merge all segments into one and reclaim unused file space. Can take a while. */
int fulltext_optimize(fulltext *ft);

/* RAM buffered before an automatic flush (default 64 MB). */
void fulltext_set_memory_limit(fulltext *ft, size_t bytes);

/* Flush (if needed), close the file and free the object. */
void fulltext_free(fulltext *ft);

#ifdef __cplusplus
}
#endif
#endif
