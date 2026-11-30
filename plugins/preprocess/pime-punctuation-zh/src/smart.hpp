/*
 * Smart punctuation heuristics over UTF-8 surrounding text.
 */
#ifndef PIME_PUNCTUATION_SMART_HPP
#define PIME_PUNCTUATION_SMART_HPP

#include <stdint.h>

namespace punct {

/* True when the caret's neighbourhood is Chinese prose (the default when
 * there is no script-bearing neighbour). */
bool prefers_full_width(const char* before, uint32_t before_len,
                        const char* after, uint32_t after_len);

/* True when the mark continues a strict ASCII format (URL, path, IP, date,
 * version, code expression) and must stay half-width. */
bool is_ascii_format(char mark, const char* before, uint32_t before_len,
                     const char* after, uint32_t after_len);

}  // namespace punct

#endif
