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

bool ascii_token_char(char c) {
    const uint8_t b = static_cast<uint8_t>(c);
    return b > 0x20 && b < 0x7f;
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

bool is_ascii_format(char mark, const char* before, uint32_t before_len,
                     const char* after, uint32_t after_len) {
    if (mark == '@' || mark == '#') return true;

    if (before_len > 0) {
        uint32_t prev = 0;
        prev_codepoint(before, before_len, &prev);
        if (prev >= '0' && prev <= '9') {
            switch (mark) {
                case '-': case '/': case '+': case '*': case '=':
                case '%': case '&': case '|': case '^': case '~':
                case '_': case '$': case '<': case '>':
                    return true;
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
            return true;
        }
    }

    /* The printable-ASCII run touching the caret; CJK and spaces end it. */
    char token[512];
    uint32_t token_len = 0;
    uint32_t left = before_len;
    while (left > 0 && ascii_token_char(before[left - 1])) --left;
    for (uint32_t i = left; i < before_len && token_len < sizeof(token); ++i)
        token[token_len++] = before[i];
    for (uint32_t i = 0; i < after_len && token_len < sizeof(token); ++i) {
        if (!ascii_token_char(after[i])) break;
        token[token_len++] = after[i];
    }
    if (token_len == 0) return false;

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
    if (!digit && !letter && !at && !hash) return false;
    if (contains(token, token_len, "://")) return true;
    if (token_len >= 4) {
        char head[4];
        for (uint32_t i = 0; i < 4; ++i) {
            char c = token[i];
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            head[i] = c;
        }
        if (head[0] == 'w' && head[1] == 'w' && head[2] == 'w' &&
            head[3] == '.')
            return true;
    }
    if (at || hash || slash) return true;
    if (colon && digit) return true;                       /* 12:30 */
    if ((dots >= 2 || dashes >= 2) && !letter) return true; /* IP / date */
    if (dashes >= 1 && digit && !letter && token_len >= 6) return true;
    if ((token[0] == 'v' || token[0] == 'V') && digit && dots >= 1)
        return true; /* v1.2.3 */
    return op;       /* x=1, a_b, C++ */
}

}  // namespace punct
