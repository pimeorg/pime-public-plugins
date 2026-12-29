/*
 * Smart punctuation heuristics, ported from the Windows TSF host. Input is
 * UTF-8 and everything here is freestanding: no allocation, no libc.
 */
#include "smart.hpp"

#include <pimeplug/utf8.hpp>

namespace {

bool ascii_alpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool ascii_digit(char c) { return c >= '0' && c <= '9'; }

bool ascii_token_char(char c) {
    const uint8_t b = static_cast<uint8_t>(c);
    return b > 0x20 && b < 0x7f;
}

char ascii_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

bool contains(const char* hay, uint32_t len, const char* needle) {
    uint32_t n = 0;
    while (needle[n]) ++n;
    if (n == 0 || len < n) return false;
    for (uint32_t i = 0; i + n <= len; ++i) {
        uint32_t j = 0;
        while (j < n && hay[i + j] == needle[j]) ++j;
        if (j == n) return true;
    }
    return false;
}

/* Decodes the codepoint ending at pos; returns the new position (== pos when
 * there is nothing decodable). */
uint32_t prev_codepoint(const char* s, uint32_t pos, uint32_t* cp) {
    if (pos == 0) return pos;
    uint32_t i = pos - 1;
    while (i > 0 && (static_cast<uint8_t>(s[i]) & 0xc0) == 0x80) --i;
    uint32_t consumed = 0;
    const uint32_t value = pimeplug::utf8_decode(s + i, pos - i, &consumed);
    if (!consumed) return pos;
    *cp = value;
    return i;
}

/* 1 CJK, -1 non-CJK letter, 0 for symbols/digits/spaces both scripts use. */
int char_script(uint32_t c) {
    if ((c >= 0x2E80 && c <= 0x9FFF) || (c >= 0xAC00 && c <= 0xD7AF) ||
        (c >= 0xD840 && c <= 0xD8BF) || (c >= 0xF900 && c <= 0xFAFF) ||
        (c >= 0xFE30 && c <= 0xFE4F) || (c >= 0xFF00 && c <= 0xFFEF)) {
        return 1;
    }
    if (c <= 0x20 || c == 0x7F || (c >= '0' && c <= '9') ||
        (c >= '!' && c <= '/') || (c >= ':' && c <= '@') ||
        (c >= '[' && c <= '`') || (c >= '{' && c <= '~') ||
        (c >= 0x00A0 && c <= 0x00BF) || (c >= 0x2000 && c <= 0x2BFF) ||
        (c >= 0xD800 && c <= 0xD83F) || (c >= 0xD8C0 && c <= 0xDFFF) ||
        (c >= 0xFE10 && c <= 0xFE1F)) {
        return 0;
    }
    return -1;
}

/* Marks that close a sentence or bracket, so after an embedded URL they are
 * prose rather than address syntax. A dot is special-cased: inside a host
 * name it is address syntax, at the end it is a full stop. */
bool is_sentence_mark(char mark) {
    switch (mark) {
        case ',': case '.': case ';': case '!': case '?':
        case '(': case ')': case '[': case ']': case '{': case '}':
        case '<': case '>': case '"': case '\'':
            return true;
        default:
            return false;
    }
}

/* A byte that can sit inside a host label: an ASCII letter/digit/hyphen or
 * any byte of a Chinese domain name. */
bool host_byte(uint8_t b) {
    return b >= 0x80 || ascii_alpha(static_cast<char>(b)) ||
           ascii_digit(static_cast<char>(b)) || b == '-';
}

bool is_host_label(const char* label, uint32_t len) {
    if (len == 0) return false;
    for (uint32_t i = 0; i < len; ++i) {
        if (!host_byte(static_cast<uint8_t>(label[i]))) return false;
    }
    return true;
}

/* The last label of a domain is a TLD-shaped word ("com", "cn"). */
bool is_tld(const char* label, uint32_t len) {
    if (len < 2) return false;
    for (uint32_t i = 0; i < len; ++i) {
        if (!ascii_alpha(label[i])) return false;
    }
    return true;
}

/* Dotted host name. With require_dot false this also accepts the tail of one
 * ("com", "com.cn") when the label before the caret is Chinese. */
bool host_shape(const char* s, uint32_t len, bool require_dot) {
    uint32_t start = 0;
    bool dots = false;
    for (uint32_t i = 0; i < len; ++i) {
        if (s[i] != '.') continue;
        if (i == start || !is_host_label(s + start, i - start)) return false;
        start = i + 1;
        dots = true;
    }
    if (!is_host_label(s + start, len - start)) return false;
    if (!is_tld(s + start, len - start)) return false;
    return dots || !require_dot;
}

/* Scheme URL, www host or bare domain, with an optional port, path, query or
 * fragment. `prev` is the byte before the token: ".com" continues a Chinese
 * label such as 百度|.com. */
bool is_url_token(const char* token, uint32_t len, uint8_t prev) {
    if (contains(token, len, "://")) return true;
    /* The host is what precedes the path/query/fragment. */
    uint32_t host_len = len;
    for (uint32_t i = 0; i < len; ++i) {
        const char c = token[i];
        if (c == '/' || c == '?' || c == '#' || c == '&' || c == '=') {
            host_len = i;
            break;
        }
    }
    /* A port ("example.com:8080") is address syntax, not part of the host. */
    for (uint32_t i = host_len; i > 0; --i) {
        if (token[i - 1] != ':') continue;
        bool port = i < host_len;
        for (uint32_t j = i; j < host_len && port; ++j) {
            if (!ascii_digit(token[j])) port = false;
        }
        if (port) host_len = i - 1;
        break;
    }
    if (host_len == 0) return false;
    if (host_len >= 4 && ascii_lower(token[0]) == 'w' &&
        ascii_lower(token[1]) == 'w' && ascii_lower(token[2]) == 'w' &&
        token[3] == '.') {
        return true;
    }
    if (token[0] == '.' && host_len > 1 && host_byte(prev) &&
        host_shape(token + 1, host_len - 1, false)) {
        return true;
    }
    return host_shape(token, host_len, true);
}

}  // namespace

namespace punct {

bool prefers_full_width(const char* before, uint32_t before_len,
                        const char* after, uint32_t after_len) {
    int vote = 0;
    uint32_t pos = before_len;
    while (pos > 0) {
        uint32_t cp = 0;
        const uint32_t next = prev_codepoint(before, pos, &cp);
        if (next == pos) break;
        pos = next;
        vote = char_script(cp);
        if (vote != 0) break;
    }
    if (vote == 0) {
        uint32_t i = 0;
        while (i < after_len) {
            uint32_t consumed = 0;
            const uint32_t cp =
                pimeplug::utf8_decode(after + i, after_len - i, &consumed);
            if (!consumed) break;
            i += consumed;
            vote = char_script(cp);
            if (vote != 0) break;
        }
    }
    return vote >= 0;
}

Mark decide(char mark, const char* before, uint32_t before_len,
            const char* after, uint32_t after_len) {
    if (mark == '@' || mark == '#') return kHalf;

    if (before_len > 0) {
        uint32_t prev = 0;
        prev_codepoint(before, before_len, &prev);
        if (prev >= '0' && prev <= '9') {
            switch (mark) {
                case '.': case ':':
                case '-': case '/': case '+': case '*': case '=':
                case '%': case '&': case '|': case '^': case '~':
                case '_': case '$': case '<': case '>':
                    return kHalf;
                default:
                    break;
            }
        }
    }

    /* A path may contain Chinese segments: while the word before the caret
     * already looks like a path its separators stay ASCII. */
    if (mark == '\\' || mark == '/') {
        uint32_t start = before_len;
        while (start > 0 && static_cast<uint8_t>(before[start - 1]) > 0x20)
            --start;
        const char* word = before + start;
        const uint32_t word_len = before_len - start;
        const bool drive =
            word_len >= 2 && word[1] == ':' && ascii_alpha(word[0]);
        if (drive || contains(word, word_len, ":\\") ||
            contains(word, word_len, ":/") ||
            contains(word, word_len, "\\\\") ||
            contains(word, word_len, "/")) {
            return kHalf;
        }
    }

    /* The printable-ASCII run touching the caret; CJK and spaces end it. */
    char token[512];
    uint32_t token_len = 0;
    uint32_t left = before_len;
    while (left > 0 && ascii_token_char(before[left - 1])) --left;
    for (uint32_t i = left; i < before_len && token_len < sizeof(token); ++i)
        token[token_len++] = before[i];
    uint32_t right = 0;
    while (right < after_len && token_len < sizeof(token) &&
           ascii_token_char(after[right])) {
        token[token_len++] = after[right++];
    }
    if (token_len == 0) return kContext;

    const uint8_t prev_byte = left > 0 ? static_cast<uint8_t>(before[left - 1]) : 0;
    if (is_url_token(token, token_len, prev_byte)) {
        /* A dot with URL text after it continues the host ("百度|.com"),
         * even though the label before the caret is Chinese. */
        if (mark == '.' && right > 0) return kHalf;
        /* URL text on both sides of the caret: the mark lands inside the
         * address, whatever it is. A token that only starts after the caret
         * is the URL the mark precedes, not the address itself. */
        if (left < before_len && right > 0) return kHalf;
        if (is_sentence_mark(mark)) {
            return prefers_full_width(before, left, after + right,
                                      after_len - right)
                       ? kFull
                       : kHalf;
        }
        return kHalf;
    }

    /* A dot typed between two label halves ("example|com", "百度|.com")
     * continues a domain even though the token without it has no dot. */
    if (mark == '.') {
        const uint32_t split = before_len - left;
        char joined[513];
        uint32_t joined_len = 0;
        for (uint32_t i = 0; i < token_len && joined_len + 2 <= sizeof(joined);
             ++i) {
            if (i == split) joined[joined_len++] = '.';
            joined[joined_len++] = token[i];
        }
        if (split >= token_len && joined_len + 1 <= sizeof(joined))
            joined[joined_len++] = '.';
        if (joined_len > 0 && is_url_token(joined, joined_len, prev_byte))
            return kHalf;
    }

    bool digit = false, letter = false, colon = false, slash = false;
    bool at = false, hash = false, op = false;
    int dots = 0, dashes = 0;
    for (uint32_t i = 0; i < token_len; ++i) {
        const char c = token[i];
        if (c >= '0' && c <= '9') {
            digit = true;
        } else if (ascii_alpha(c)) {
            letter = true;
        } else if (c == '.') {
            ++dots;
        } else if (c == '-') {
            ++dashes;
        } else if (c == ':') {
            colon = true;
        } else if (c == '/' || c == '\\') {
            slash = true;
        } else if (c == '@') {
            at = true;
        } else if (c == '#') {
            hash = true;
        } else if (c == '=' || c == '<' || c == '>' || c == '!' || c == '&' ||
                   c == '|' || c == '^' || c == '~' || c == '+' || c == '*' ||
                   c == '$' || c == '_' || c == '(' || c == ')' || c == '[' ||
                   c == ']' || c == '{' || c == '}') {
            op = true;
        }
    }
    if (!digit && !letter && !at && !hash) return kContext;
    if (at || hash || slash) return kHalf;
    if (colon && digit) return kHalf;                        /* 12:30 */
    if ((dots >= 2 || dashes >= 2) && !letter) return kHalf; /* IP / date */
    if (dashes >= 1 && digit && !letter && token_len >= 6) return kHalf;
    if ((token[0] == 'v' || token[0] == 'V') && digit && dots >= 1)
        return kHalf; /* v1.2.3 */
    if (op) return kHalf; /* x=1, a_b, C++ */
    /* An inline English/alphanumeric word directly touching preceding Chinese
     * text ("我用iPhone", "我买了iPhone16", "支持5G", "打开PPT") is part of
     * Chinese prose, so sentence punctuation after it follows Chinese context
     * (note: trailing digit + '.'/':'/'-'/'/' like "v1." or "3." was already
     * returned as kHalf above!). */
    if (letter && left > 0 && right == 0 &&
        static_cast<uint8_t>(before[left - 1]) >= 0x80 &&
        (is_sentence_mark(mark) || mark == ':')) {
        return prefers_full_width(before, left, after + right,
                                  after_len - right)
                   ? kFull
                   : kContext;
    }
    return kContext;
}

}  // namespace punct
