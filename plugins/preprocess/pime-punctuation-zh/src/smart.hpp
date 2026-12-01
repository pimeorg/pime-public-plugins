/*
 * Smart punctuation heuristics over UTF-8 surrounding text.
 */
#ifndef PIME_PUNCTUATION_SMART_HPP
#define PIME_PUNCTUATION_SMART_HPP

#include <stdint.h>

namespace punct {

/* What the mark should be, given the text around the caret. */
enum Mark {
    /* No rule applies: the neighbours decide (prefers_full_width). */
    kContext = 0,
    /* Strict ASCII format or URL syntax: keep half-width. */
    kHalf = 1,
    /* Sentence punctuation after an embedded URL in Chinese prose. */
    kFull = 2,
};

/* True when the caret's neighbourhood is Chinese prose (the default when
 * there is no script-bearing neighbour). */
bool prefers_full_width(const char* before, uint32_t before_len,
                        const char* after, uint32_t after_len);

/* Decides the mark. A URL/email/path/IP/date/version/code expression keeps
 * its punctuation half-width, but sentence punctuation after a URL follows
 * the prose around it: 见 example.com， is a Chinese comma, not part of the
 * address. */
Mark decide(char mark, const char* before, uint32_t before_len,
            const char* after, uint32_t after_len);

}  // namespace punct

#endif
