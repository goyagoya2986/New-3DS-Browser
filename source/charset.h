#ifndef CHARSET_H
#define CHARSET_H
#include <stddef.h>

typedef enum { ENC_UTF8 = 0, ENC_SJIS, ENC_EUCJP } Enc;

int utf8_encode(unsigned cp, char *out);
Enc charset_detect(const char *ctype, const char *body, size_t n);
char *charset_to_utf8(const char *in, size_t n, Enc enc, size_t *outn);

#endif
