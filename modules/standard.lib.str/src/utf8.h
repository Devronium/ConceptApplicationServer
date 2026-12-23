#include <stdarg.h>
#include <stdint.h>

#ifndef utf8_int32_t
 #define utf8_int32_t    unsigned int
#endif

/* is c the start of a utf8 sequence? */
#define isutf(c)    (((c) & 0xC0) != 0x80)

/* convert UTF-8 data to wide character */
intptr_t u8_toucs(utf8_int32_t *dest, intptr_t sz, char *src, intptr_t srcsz);

/* the opposite conversion */
intptr_t u8_toutf8(char *dest, intptr_t sz, utf8_int32_t *src, intptr_t srcsz);

/* single character to UTF-8 */
int u8_wc_toutf8(char *dest, utf8_int32_t ch);

/* character number to byte offset */
intptr_t u8_offset(char *str, intptr_t charnum, intptr_t max_len);

/* byte offset to character number */
intptr_t u8_charnum(char *s, intptr_t offset);

/* return next character, updating an index variable */
utf8_int32_t u8_nextchar(char *s, intptr_t *i, intptr_t max_len);

/* move to next character */
void u8_inc(char *s, intptr_t *i);

/* move to previous character */
void u8_dec(char *s, intptr_t *i);

/* returns length of next utf-8 sequence */
int u8_seqlen(char *s);

/* assuming src points to the character after a backslash, read an
   escape sequence, storing the result in dest and returning the number of
   input characters processed */
int u8_read_escape_sequence(char *src, utf8_int32_t *dest);

/* given a wide character, convert it to an ASCII escape sequence stored in
   buf, where buf is "sz" bytes. returns the number of characters output. */
int u8_escape_wchar(char *buf, int sz, utf8_int32_t ch);

/* convert a string "src" containing escape sequences to UTF-8 */
intptr_t u8_unescape(char *buf, intptr_t sz, char *src);

/* convert UTF-8 "src" to ASCII with escape sequences.
   if escape_quotes is nonzero, quote characters will be preceded by
   backslashes as well. */
intptr_t u8_escape(char *buf, intptr_t sz, char *src, int escape_quotes, intptr_t max_len);

/* utility predicates used by the above */
int octal_digit(char c);
int hex_digit(char c);

/* return a pointer to the first occurrence of ch in s, or NULL if not
   found. character index of found character returned in *charn. */
char *u8_strchr(char *s, utf8_int32_t ch, int *charn, intptr_t max_len);

/* same as the above, but searches a buffer of a given size instead of
   a NUL-terminated string. */
char *u8_memchr(char *s, utf8_int32_t ch, size_t sz, int *charn);

/* count the number of characters in a UTF-8 string */
intptr_t u8_strlen(char *s, intptr_t max_len);

int u8_is_locale_utf8(char *locale);

/* printf where the format string and arguments may be in UTF-8.
   you can avoid this function and just use ordinary printf() if the current
   locale is UTF-8. */
int u8_vprintf(char *fmt, va_list ap);
int u8_printf(char *fmt, ...);
