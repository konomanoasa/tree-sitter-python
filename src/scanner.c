#include "tokens.h"
#include "tree_sitter/alloc.h"
#include "tree_sitter/parser.h"
#include <stdint.h>
#include <string.h>

typedef struct {
  uint32_t tabs;
  uint32_t spaces;
  const uint8_t *runs;
  unsigned length;
} Indent;

enum Mode {
  RAW = 1,
  BYTES = 2,
  INTERPOLATED = 4,
  TRIPLE = 8,
  FIELD = 16,
  FORMAT = 32
};

typedef struct {
  uint16_t level;
  uint8_t flags;
  char quote;
} Frame;

enum {
  HEADER_BYTES = 6,
  STATE_CAPACITY = TREE_SITTER_SERIALIZATION_BUFFER_SIZE - HEADER_BYTES,
  FRAME_CAPACITY = STATE_CAPACITY / sizeof(Frame),
  // A uint32_t needs at most five varint bytes.
  NUMBER_BYTES = 5,
  RUN_CAPACITY = STATE_CAPACITY + NUMBER_BYTES
};

enum LeadingJoin { UNCHECKED_JOIN, BLANK_JOIN, NONBLANK_JOIN };
enum LineState { BEFORE_LINE, DEDENTING, IN_LINE };

typedef struct {
  uint8_t levels[STATE_CAPACITY];
  Frame frames[FRAME_CAPACITY];
  uint16_t layout_size;
  uint16_t groups;
  uint8_t count;
  uint8_t prefix;
  enum LineState line;
  enum LeadingJoin leading_join;
  bool in_comment;
  bool inline_try;
} Scanner;

static bool horizontal(int32_t c) {
  return c == ' ' || c == '\t' || c == '\f';
}
static bool newline(int32_t c) {
  return c == '\r' || c == '\n';
}

static void advance(TSLexer *lexer) {
  lexer->advance(lexer, false);
}

static void take_newline(TSLexer *lexer) {
  if (lexer->lookahead == '\r') advance(lexer);
  if (lexer->lookahead == '\n') advance(lexer);
}

static bool take_continuation(TSLexer *lexer) {
  advance(lexer);
  if (!newline(lexer->lookahead)) return false;
  take_newline(lexer);
  return true;
}

static bool skip_joined_space(TSLexer *lexer) {
  while (horizontal(lexer->lookahead) || lexer->lookahead == '\\') {
    if (lexer->lookahead == '\\') {
      if (!take_continuation(lexer)) return false;
    } else advance(lexer);
  }
  return true;
}

static bool joined_line_is_blank(TSLexer *lexer) {
  if (!skip_joined_space(lexer)) return false;
  return newline(lexer->lookahead) ||
    lexer->lookahead == '#' ||
    lexer->eof(lexer);
}

static bool emit(TSLexer *lexer, enum Token token) {
  lexer->result_symbol = token;
  return true;
}

static bool finish(TSLexer *lexer, enum Token token) {
  lexer->mark_end(lexer);
  return emit(lexer, token);
}

static bool scan_continuation(TSLexer *lexer) {
  return take_continuation(lexer) &&
    !lexer->eof(lexer) &&
    finish(lexer, TOK_LINE_CONTINUATION);
}

static unsigned write_number(uint8_t *out, uint32_t value) {
  unsigned length = 0;
  while (value >= 128) {
    out[length++] = (uint8_t)(value | 128);
    value >>= 7;
  }
  out[length++] = (uint8_t)value;
  return length;
}

static uint32_t read_number(const uint8_t **cursor, const uint8_t *end) {
  uint32_t value = 0;
  for (unsigned shift = 0; *cursor < end && shift < 32; shift += 7) {
    uint8_t byte = *(*cursor)++;
    value |= (uint32_t)(byte & 127) << shift;
    if (!(byte & 128)) break;
  }
  return value;
}

static Indent indentation(TSLexer *lexer, uint8_t *runs) {
  Indent indent = {.runs = runs};
  while (horizontal(lexer->lookahead)) {
    if (lexer->lookahead == '\f') {
      indent = (Indent){.runs = runs};
    } else if (lexer->lookahead == '\t') {
      if (indent.spaces && indent.length <= STATE_CAPACITY)
        indent.length += write_number(runs + indent.length, indent.spaces);
      ++indent.tabs;
      indent.spaces = 0;
    } else ++indent.spaces;
    advance(lexer);
  }
  return indent;
}

static uint16_t level_size(const uint8_t *end) {
  return (uint16_t)(end[-2] | ((uint16_t)(end[-1] & 3) << 8));
}

static uint8_t level_suite(const uint8_t *end) {
  return end[-1] >> 2;
}

static Indent saved_indent(const uint8_t *levels, unsigned size) {
  if (!size) return (Indent){.runs = levels};
  const uint8_t *end = levels + size;
  const uint8_t *cursor = end - level_size(end);
  end -= 2;
  uint32_t tabs = read_number(&cursor, end);
  uint32_t spaces = read_number(&cursor, end);
  return (Indent){tabs, spaces, cursor, (unsigned)(end - cursor)};
}

static unsigned state_size(unsigned layout_size, unsigned count) {
  return HEADER_BYTES + layout_size + count * sizeof(Frame);
}

static bool inside_try(const Scanner *scanner) {
  return scanner->inline_try ||
    (scanner->layout_size &&
      level_suite(scanner->levels + scanner->layout_size));
}

static bool push_indent(Scanner *scanner, Indent indent, bool in_try) {
  uint8_t counts[2 * NUMBER_BYTES];
  unsigned length = write_number(counts, indent.tabs);
  length += write_number(counts + length, indent.spaces);
  unsigned size = length + indent.length + 2;
  if (
    state_size(scanner->layout_size + size, scanner->count) >
    TREE_SITTER_SERIALIZATION_BUFFER_SIZE
  )
    return false;
  uint8_t *out = scanner->levels + scanner->layout_size;
  memcpy(out, counts, length);
  memcpy(out + length, indent.runs, indent.length);
  out[size - 2] = (uint8_t)size;
  out[size - 1] = (uint8_t)((size >> 8) | ((unsigned)in_try << 2));
  scanner->layout_size += (uint16_t)size;
  return true;
}

static uint64_t tab_stops(Indent indent, uint32_t width, uint32_t *last) {
  uint64_t stops = indent.tabs;
  const uint8_t *cursor = indent.runs;
  const uint8_t *end = cursor + indent.length;
  while (cursor < end) {
    uint32_t spaces = read_number(&cursor, end);
    uint32_t extra = spaces / width;
    if (extra) {
      stops += extra;
      if (last && spaces / extra < *last) *last = spaces / extra;
    }
  }
  return stops;
}

static uint64_t column(Indent indent) {
  return tab_stops(indent, 8, NULL) * 8 + indent.spaces;
}

static int compare(uint64_t left, uint64_t right) {
  return (left > right) - (left < right);
}

static bool consistent_indent(Indent line, Indent top, int order) {
  if (
    line.tabs == top.tabs &&
    line.length == top.length &&
    memcmp(line.runs, top.runs, line.length) == 0
  )
    return compare(line.spaces, top.spaces) == order;
  for (uint32_t width = 1;;) {
    uint32_t last = UINT32_MAX;
    uint64_t a = tab_stops(line, width, &last);
    uint64_t b = tab_stops(top, width, &last);
    if (compare(a * width + line.spaces, b * width + top.spaces) != order)
      return false;
    // Columns are linear between quotient changes. After the last, compare slopes.
    if (last == UINT32_MAX) return a == b || compare(a, b) == order;
    if (compare(a * last + line.spaces, b * last + top.spaces) != order)
      return false;
    width = last + 1;
  }
}

static bool scan_start(Scanner *scanner, TSLexer *lexer, const bool *valid) {
  bool padded = horizontal(lexer->lookahead);
  uint8_t runs[RUN_CAPACITY];
  Indent indent = indentation(lexer, runs);
  if (newline(lexer->lookahead)) {
    scanner->leading_join = UNCHECKED_JOIN;
    take_newline(lexer);
    return finish(lexer, TOK_SPACE);
  }
  if (lexer->lookahead == '#' || (lexer->eof(lexer) && padded))
    return padded && finish(lexer, TOK_SPACE);
  if (lexer->lookahead == '\\') {
    if (scanner->leading_join == UNCHECKED_JOIN) {
      scanner->leading_join =
        joined_line_is_blank(lexer) ? BLANK_JOIN : NONBLANK_JOIN;
      return emit(lexer, TOK_SPACE);
    }
    if (scanner->leading_join == BLANK_JOIN)
      return padded ? finish(lexer, TOK_SPACE) : scan_continuation(lexer);
  }
  if (indent.length > STATE_CAPACITY) return false;
  bool eof = lexer->eof(lexer);
  Indent top = saved_indent(scanner->levels, scanner->layout_size);
  int order = compare(column(indent), column(top));
  if (!eof && !consistent_indent(indent, top, order)) return false;
  if (scanner->layout_size && (eof || order < 0) && valid[TOK_DEDENT]) {
    scanner->layout_size -= level_size(scanner->levels + scanner->layout_size);
    scanner->line = DEDENTING;
    return emit(lexer, TOK_DEDENT);
  }
  if (eof) return false;
  enum Token token = TOK_LINE_START;
  if (order != 0) {
    if (order < 0 || scanner->line == DEDENTING) return false;
    token = valid[TOK_TRY_SUITE_START] ? TOK_TRY_SUITE_START : TOK_INDENT;
    if (
      !valid[token] ||
      !push_indent(
        scanner,
        indent,
        token == TOK_TRY_SUITE_START || inside_try(scanner)
      )
    )
      return false;
  } else if (!valid[token]) return false;
  scanner->line = IN_LINE;
  scanner->leading_join = UNCHECKED_JOIN;
  return finish(lexer, token);
}

static bool decimal_digit(int32_t c) {
  return c >= '0' && c <= '9';
}

static bool word_end(int32_t c) {
  return c < 128 &&
    c != '_' &&
    !decimal_digit(c) &&
    !(c >= 'A' && c <= 'Z') &&
    !(c >= 'a' && c <= 'z');
}

static bool take_word(TSLexer *lexer, const char *suffix) {
  while (*suffix) {
    if (lexer->lookahead != *suffix++) return false;
    advance(lexer);
  }
  return word_end(lexer->lookahead);
}

static bool quote(int32_t c) {
  return c == '\'' || c == '"';
}

static bool closing(int32_t c) {
  return c == ')' || c == ']' || c == '}';
}

// Size for the longest accepted import name, including its terminator.
enum { IMPORT_NAME_SIZE = sizeof("unicode_literals") };

static bool read_import_name(TSLexer *lexer, char name[IMPORT_NAME_SIZE]) {
  size_t length = 0;
  while (!word_end(lexer->lookahead)) {
    int32_t c = lexer->lookahead;
    advance(lexer);
    char ascii[] = {(char)c, 0};
    const char *part = c < 128 ? ascii : nfkc_import_spelling(c);
    if (!part || strlen(part) >= IMPORT_NAME_SIZE - length) return false;
    while (*part) name[length++] = *part++;
  }
  name[length] = 0;
  return length != 0;
}

static bool scan_future_feature(TSLexer *lexer) {
  static const char features[][IMPORT_NAME_SIZE] = {
    "nested_scopes",
    "generators",
    "division",
    "absolute_import",
    "with_statement",
    "print_function",
    "unicode_literals",
    "barry_as_FLUFL",
    "generator_stop",
    "annotations",
  };
  char name[IMPORT_NAME_SIZE];
  if (!read_import_name(lexer, name)) return false;
  for (size_t i = 0; i < sizeof(features) / sizeof(features[0]); ++i)
    if (strcmp(name, features[i]) == 0)
      return finish(lexer, TOK_FUTURE_FEATURE);
  return false;
}

enum ImportWord { NO_NAME, MODULE_NAME, FUTURE_NAME, IMPORT_WORD };

static enum ImportWord import_word(TSLexer *lexer) {
  int32_t c = lexer->lookahead;
  if (word_end(c) || decimal_digit(c)) return NO_NAME;
  if (c == 'i' && take_word(lexer, "import")) return IMPORT_WORD;
  // Only ASCII underscore can start an identifier and normalize to underscore.
  if (c == '_') {
    char name[IMPORT_NAME_SIZE];
    if (read_import_name(lexer, name) && strcmp(name, "__future__") == 0)
      return FUTURE_NAME;
  }
  while (!word_end(lexer->lookahead)) advance(lexer);
  return MODULE_NAME;
}

static bool scan_lazy(const Scanner *scanner, TSLexer *lexer) {
  if (inside_try(scanner) || !take_word(lexer, "lazy")) return false;
  lexer->mark_end(lexer);
  if (!skip_joined_space(lexer)) return false;
  if (lexer->lookahead == 'i')
    return take_word(lexer, "import") && emit(lexer, TOK_LAZY_IMPORT);
  if (!take_word(lexer, "from")) return false;
  if (!skip_joined_space(lexer)) return false;
  bool relative = lexer->lookahead == '.';
  while (lexer->lookahead == '.') {
    advance(lexer);
    if (!skip_joined_space(lexer)) return false;
  }
  enum ImportWord word = import_word(lexer);
  bool future = !relative && word == FUTURE_NAME;
  if (word != IMPORT_WORD) {
    if (word == NO_NAME || !skip_joined_space(lexer)) return false;
    while (lexer->lookahead == '.') {
      future = false;
      advance(lexer);
      if (!skip_joined_space(lexer)) return false;
      word = import_word(lexer);
      if (word == NO_NAME || word == IMPORT_WORD || !skip_joined_space(lexer))
        return false;
    }
    if (!take_word(lexer, "import")) return false;
  } else if (!relative) return false;
  return !future &&
    skip_joined_space(lexer) &&
    lexer->lookahead != '*' &&
    emit(lexer, TOK_LAZY_IMPORT);
}

static bool push_frame(Scanner *scanner, Frame frame) {
  if (
    state_size(scanner->layout_size, scanner->count + 1) >
    TREE_SITTER_SERIALIZATION_BUFFER_SIZE
  )
    return false;
  scanner->frames[scanner->count++] = frame;
  return true;
}

static void pop_frame(Scanner *scanner) {
  if (scanner->frames[--scanner->count].flags & (FIELD | FORMAT))
    --scanner->groups;
}

static int lower_ascii(int32_t c) {
  return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

static int hex_digit(int32_t c) {
  if (decimal_digit(c)) return c - '0';
  c = lower_ascii(c);
  return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static bool bad_source(int32_t c) {
  return c <= 0 || (c >= 0xd800 && c <= 0xdfff);
}

static enum Token based_number_start(TSLexer *lexer, int base) {
  advance(lexer);
  bool need_digit = true;
  if (lexer->lookahead == '_') advance(lexer);
  for (;;) {
    int digit = hex_digit(lexer->lookahead);
    if (digit < 0 || digit >= base) break;
    advance(lexer);
    need_digit = lexer->lookahead == '_';
    if (need_digit) advance(lexer);
  }
  return !need_digit && !decimal_digit(lexer->lookahead)
    ? TOK_BASED_INTEGER_START
    : TOKEN_COUNT;
}

enum DecimalTail { NONZERO_DIGIT = 1, SEPARATOR = 2, TRAILING_SEPARATOR = 4 };

static unsigned decimal_tail(TSLexer *lexer) {
  unsigned flags = 0;
  for (;;) {
    if (lexer->lookahead == '_') {
      flags |= SEPARATOR;
      advance(lexer);
      if (!decimal_digit(lexer->lookahead)) return flags | TRAILING_SEPARATOR;
    } else if (!decimal_digit(lexer->lookahead)) return flags;
    if (lexer->lookahead != '0') flags |= NONZERO_DIGIT;
    advance(lexer);
  }
}

static enum Token decimal_number_start(TSLexer *lexer, int32_t first) {
  enum Token kind = TOKEN_COUNT;
  if (first != '.') {
    unsigned tail = decimal_tail(lexer);
    if (tail & TRAILING_SEPARATOR) return TOKEN_COUNT;
    if ((tail & SEPARATOR) && (first != '0' || !(tail & NONZERO_DIGIT)))
      kind = TOK_GROUPED_INTEGER_START;
  }
  if (lexer->lookahead == '.') {
    advance(lexer);
    kind = TOK_FLOAT_START;
    if (decimal_digit(lexer->lookahead)) {
      if (decimal_tail(lexer) & TRAILING_SEPARATOR) return TOKEN_COUNT;
    } else if (first == '.') return TOKEN_COUNT;
  }
  if (lower_ascii(lexer->lookahead) == 'e') {
    advance(lexer);
    if (lexer->lookahead == '+' || lexer->lookahead == '-') advance(lexer);
    // Keep the kind read so far for a malformed exponent: the generated
    // lexer alone would read `1.e` as an attribute of `1`.
    if (
      !decimal_digit(lexer->lookahead) ||
      (decimal_tail(lexer) & TRAILING_SEPARATOR)
    )
      return kind;
    kind = TOK_FLOAT_START;
  }
  return lower_ascii(lexer->lookahead) == 'j' ? TOK_IMAGINARY_START : kind;
}

static bool scan_number_start(TSLexer *lexer, const bool *valid) {
  int32_t first = lexer->lookahead;
  if (first != '.') advance(lexer);
  int base = 0;
  if (first == '0') {
    switch (lower_ascii(lexer->lookahead)) {
      case 'b':
        base = 2;
        break;
      case 'o':
        base = 8;
        break;
      case 'x':
        base = 16;
        break;
    }
  }
  enum Token token =
    base ? based_number_start(lexer, base) : decimal_number_start(lexer, first);
  if (token == TOKEN_COUNT || !valid[token]) return false;
  return emit(lexer, token);
}

static bool scan_number_part(TSLexer *lexer, const bool *valid) {
  int32_t c = lexer->lookahead;
  if (valid[TOK_NUMBER_SEPARATOR] && c == '_') {
    advance(lexer);
    return finish(lexer, TOK_NUMBER_SEPARATOR);
  }
  if (valid[TOK_FRACTION_DIGITS] && decimal_digit(c)) {
    do {
      advance(lexer);
    } while (decimal_digit(lexer->lookahead));
    return finish(lexer, TOK_FRACTION_DIGITS);
  }
  enum Token exponent = c == 'e' ? TOK_LOWER_EXPONENT : TOK_UPPER_EXPONENT;
  if (lower_ascii(c) == 'e' && valid[exponent]) {
    advance(lexer);
    if (
      decimal_digit(lexer->lookahead) ||
      lexer->lookahead == '+' ||
      lexer->lookahead == '-'
    )
      return finish(lexer, exponent);
  }
  enum Token unit =
    c == 'j' ? TOK_LOWER_IMAGINARY_UNIT : TOK_UPPER_IMAGINARY_UNIT;
  if (lower_ascii(c) == 'j' && valid[unit]) {
    advance(lexer);
    return finish(lexer, unit);
  }
  return valid[TOK_NUMBER_END] && emit(lexer, TOK_NUMBER_END);
}

static bool string_prefix_letter(int32_t c) {
  c = lower_ascii(c);
  return c == 'b' || c == 'f' || c == 'r' || c == 't' || c == 'u';
}

static enum Token string_prefix(TSLexer *lexer, uint8_t *flags) {
  int first = lower_ascii(lexer->lookahead);
  if (!string_prefix_letter(first)) return TOKEN_COUNT;
  advance(lexer);
  int second = lower_ascii(lexer->lookahead);
  bool raw = first == 'r';
  if (
    (raw && (second == 'b' || second == 'f' || second == 't')) ||
    (second == 'r' && (first == 'b' || first == 'f' || first == 't'))
  ) {
    if (raw) first = second;
    raw = true;
    advance(lexer);
  }
  *flags = raw ? RAW : 0;
  if (first == 'b') {
    *flags |= BYTES;
    return TOK_BYTES_PREFIX;
  }
  if (first == 'f' || first == 't') {
    *flags |= INTERPOLATED;
    return first == 'f' ? TOK_FORMAT_PREFIX : TOK_TEMPLATE_PREFIX;
  }
  return TOK_TEXT_PREFIX;
}

static bool
scan_string_start(Scanner *scanner, TSLexer *lexer, const bool *valid) {
  if (quote(lexer->lookahead) && valid[TOK_STRING_OPEN]) {
    Frame frame = {.flags = scanner->prefix, .quote = (char)lexer->lookahead};
    advance(lexer);
    lexer->mark_end(lexer);
    if (lexer->lookahead == frame.quote) {
      advance(lexer);
      if (lexer->lookahead == frame.quote) {
        advance(lexer);
        lexer->mark_end(lexer);
        frame.flags |= TRIPLE;
      }
    }
    if (!push_frame(scanner, frame)) return false;
    scanner->prefix = 0;
    return emit(lexer, TOK_STRING_OPEN);
  }
  if (!(valid[TOK_TEXT_PREFIX] ||
        valid[TOK_BYTES_PREFIX] ||
        valid[TOK_FORMAT_PREFIX] ||
        valid[TOK_TEMPLATE_PREFIX]))
    return false;
  uint8_t flags;
  enum Token token = string_prefix(lexer, &flags);
  if (token == TOKEN_COUNT || !valid[token] || !quote(lexer->lookahead))
    return false;
  scanner->prefix = flags;
  return finish(lexer, token);
}

static enum Token
scan_escape(TSLexer *lexer, const Frame *frame, enum Token content) {
  advance(lexer);
  int32_t c = lexer->lookahead;
  if (lexer->eof(lexer)) return frame->flags & RAW ? content : TOKEN_COUNT;
  bool brace = c == '{' || c == '}';
  if (frame->flags & RAW) {
    if (newline(c)) take_newline(lexer);
    else if (c == frame->quote || c == '\\') advance(lexer);
    return content;
  }
  if (bad_source(c) || ((frame->flags & BYTES) && c > 127)) return content;
  if (brace && (frame->flags & INTERPOLATED)) return content;
  if (newline(c)) {
    take_newline(lexer);
    return TOK_ESCAPE_SEQUENCE;
  }
  advance(lexer);
  unsigned digits = c == 'x' ? 2 : 0;
  if (!(frame->flags & BYTES)) {
    if (c == 'u') digits = 4;
    if (c == 'U') digits = 8;
    if (c == 'N') return TOK_NAMED_ESCAPE_START;
  }
  uint32_t value = 0;
  for (unsigned i = 0; i < digits; ++i) {
    int d = hex_digit(lexer->lookahead);
    if (d < 0) return TOKEN_COUNT;
    value = value * 16 + (uint32_t)d;
    advance(lexer);
  }
  if (value > 0x10ffff) return TOKEN_COUNT;
  if (c >= '0' && c <= '7') {
    for (
      unsigned i = 1;
      i < 3 && lexer->lookahead >= '0' && lexer->lookahead <= '7';
      ++i
    )
      advance(lexer);
  }
  return TOK_ESCAPE_SEQUENCE;
}

static bool unicode_name_char(int32_t c, int32_t quote_char) {
  return !bad_source(c) && c != '}' && c != quote_char && !newline(c);
}

static bool scan_literal(Scanner *scanner, TSLexer *lexer, const bool *valid) {
  Frame *top = &scanner->frames[scanner->count - 1];
  bool format = (top->flags & FORMAT) != 0;
  const enum Token content = format ? TOK_FORMAT_TEXT : TOK_STRING_CONTENT;
  int32_t c = lexer->lookahead;
  bool eof = lexer->eof(lexer);
  if (
    (c == '{' && valid[TOK_NAMED_ESCAPE_OPEN]) ||
    (c == '}' && valid[TOK_NAMED_ESCAPE_CLOSE])
  ) {
    advance(lexer);
    return finish(
      lexer,
      c == '{' ? TOK_NAMED_ESCAPE_OPEN : TOK_NAMED_ESCAPE_CLOSE
    );
  }
  if (valid[TOK_UNICODE_NAME] && unicode_name_char(c, top->quote)) {
    do {
      advance(lexer);
    } while (unicode_name_char(lexer->lookahead, top->quote));
    return finish(lexer, TOK_UNICODE_NAME);
  }
  if (eof || bad_source(c) || (newline(c) && !(top->flags & TRIPLE)))
    return false;
  if (c == top->quote) {
    if (top->flags & TRIPLE) {
      for (unsigned i = 1; i < 3; ++i) {
        advance(lexer);
        if (lexer->lookahead != c)
          return valid[content] && finish(lexer, content);
      }
    }
    if (format || !valid[TOK_STRING_CLOSE]) return false;
    advance(lexer);
    pop_frame(scanner);
    return finish(lexer, TOK_STRING_CLOSE);
  }
  if (c == '\\') {
    enum Token token = scan_escape(lexer, top, content);
    return token != TOKEN_COUNT && valid[token] && finish(lexer, token);
  }
  if ((top->flags & INTERPOLATED) && (c == '{' || c == '}')) {
    advance(lexer);
    if (!format && lexer->lookahead == c) {
      advance(lexer);
      return valid[TOK_ESCAPED_BRACE] && finish(lexer, TOK_ESCAPED_BRACE);
    }
    if (c == '{' && valid[TOK_FIELD_OPEN] && scanner->groups < UINT16_MAX) {
      Frame field = {
        .flags = (top->flags & ~FORMAT) | FIELD,
        .quote = top->quote,
        .level = (uint16_t)(scanner->groups + 1)
      };
      if (!push_frame(scanner, field)) return false;
      ++scanner->groups;
      return finish(lexer, TOK_FIELD_OPEN);
    }
    if (c != '}' || !format || !valid[TOK_FIELD_CLOSE]) return false;
    pop_frame(scanner);
    return finish(lexer, TOK_FIELD_CLOSE);
  }
  if ((top->flags & BYTES) && c > 127) return false;
  if (!valid[content]) return false;
  do {
    advance(lexer);
    c = lexer->lookahead;
  } while (
    !bad_source(c) &&
    c != top->quote &&
    c != '\\' &&
    (!(top->flags & INTERPOLATED) || (c != '{' && c != '}')) &&
    (!(top->flags & BYTES) || c <= 127) &&
    ((top->flags & TRIPLE) || !newline(c))
  );
  return finish(lexer, content);
}

static bool start_comment(Scanner *scanner, TSLexer *lexer) {
  scanner->in_comment = true;
  advance(lexer);
  return finish(lexer, TOK_COMMENT_MARKER);
}

static bool scan_comment(Scanner *scanner, TSLexer *lexer, const bool *valid) {
  if (lexer->eof(lexer) || newline(lexer->lookahead)) {
    if (!valid[TOK_COMMENT_END]) return false;
    scanner->in_comment = false;
    return emit(lexer, TOK_COMMENT_END);
  }
  if (bad_source(lexer->lookahead)) return false;
  if (!valid[TOK_COMMENT_CONTENT]) return false;
  do {
    advance(lexer);
  } while (!bad_source(lexer->lookahead) && !newline(lexer->lookahead));
  return finish(lexer, TOK_COMMENT_CONTENT);
}

static enum Token delimiter_token(int32_t c) {
  switch (c) {
    case '(':
      return TOK_OPEN_PAREN;
    case ')':
      return TOK_CLOSE_PAREN;
    case '[':
      return TOK_OPEN_BRACKET;
    case ']':
      return TOK_CLOSE_BRACKET;
    case '{':
      return TOK_OPEN_BRACE;
    case '}':
      return TOK_CLOSE_BRACE;
    default:
      return TOKEN_COUNT;
  }
}

static bool
scan_group_close(Scanner *scanner, TSLexer *lexer, enum Token token) {
  --scanner->groups;
  advance(lexer);
  lexer->mark_end(lexer);
  if (token == TOK_CLOSE_PAREN && !scanner->groups) skip_joined_space(lexer);
  return emit(lexer, token);
}

static bool
scan_code(Scanner *scanner, TSLexer *lexer, const bool *valid, Frame *field) {
  int32_t c = lexer->lookahead;
  if (horizontal(c)) {
    do {
      advance(lexer);
    } while (horizontal(lexer->lookahead));
    return finish(lexer, TOK_SPACE);
  }
  if (c == '#')
    return valid[TOK_COMMENT_MARKER] && start_comment(scanner, lexer);
  if (newline(c) || lexer->eof(lexer)) {
    if (scanner->groups) {
      if (!newline(c)) return false;
      take_newline(lexer);
      return finish(lexer, TOK_SPACE);
    }
    if (!valid[TOK_NEWLINE]) return false;
    if (newline(c)) take_newline(lexer);
    scanner->line = BEFORE_LINE;
    scanner->inline_try = false;
    return finish(lexer, TOK_NEWLINE);
  }
  if (c == '\\')
    return valid[TOK_LINE_CONTINUATION] && scan_continuation(lexer);
  if (valid[TOK_TRY_SUITE_START]) {
    scanner->inline_try = true;
    return emit(lexer, TOK_TRY_SUITE_START);
  }
  if (valid[TOK_ORDINARY_MODULE_START] || valid[TOK_FUTURE_MODULE_START]) {
    bool future = c == '_' &&
      import_word(lexer) == FUTURE_NAME &&
      skip_joined_space(lexer) &&
      lexer->lookahead != '.';
    enum Token token =
      future ? TOK_FUTURE_MODULE_START : TOK_ORDINARY_MODULE_START;
    return valid[token] && emit(lexer, token);
  }
  if (valid[TOK_FUTURE_FEATURE] && !word_end(c))
    return scan_future_feature(lexer);
  bool field_level = field && field->level == scanner->groups;
  if (c == ':') {
    if (field_level) {
      if (!valid[TOK_FORMAT_COLON]) return false;
      field->flags = (field->flags & ~FIELD) | FORMAT;
      advance(lexer);
      return finish(lexer, TOK_FORMAT_COLON);
    }
    if (!valid[TOK_EXPRESSION_COLON]) return false;
    advance(lexer);
    return lexer->lookahead != '=' && finish(lexer, TOK_EXPRESSION_COLON);
  }
  if (field_level && c == '!' && valid[TOK_CONVERSION_START]) {
    advance(lexer);
    lexer->mark_end(lexer);
    int32_t name = lexer->lookahead;
    return (name == 's' || name == 'r' || name == 'a') &&
      emit(lexer, TOK_CONVERSION_START);
  }
  if (field_level && c == '}' && valid[TOK_FIELD_CLOSE]) {
    pop_frame(scanner);
    advance(lexer);
    return finish(lexer, TOK_FIELD_CLOSE);
  }
  if (
    (decimal_digit(c) || c == '.') &&
    (valid[TOK_GROUPED_INTEGER_START] ||
      valid[TOK_BASED_INTEGER_START] ||
      valid[TOK_FLOAT_START] ||
      valid[TOK_IMAGINARY_START])
  )
    return scan_number_start(lexer, valid);
  if (c == 'l' && valid[TOK_LAZY_IMPORT]) return scan_lazy(scanner, lexer);
  enum Token token = delimiter_token(c);
  if (token == TOKEN_COUNT) return scan_string_start(scanner, lexer, valid);
  if (!valid[token]) return false;
  if (closing(c))
    return scanner->groups &&
      !field_level &&
      scan_group_close(scanner, lexer, token);
  if (scanner->groups == UINT16_MAX) return false;
  ++scanner->groups;
  advance(lexer);
  return finish(lexer, token);
}

void *tree_sitter_python_external_scanner_create(void) {
  return ts_calloc(1, sizeof(Scanner));
}

void tree_sitter_python_external_scanner_destroy(void *payload) {
  ts_free(payload);
}

unsigned
tree_sitter_python_external_scanner_serialize(void *payload, char *buffer) {
  const Scanner *scanner = payload;
  if (!scanner) return 0;
  buffer[0] = (char)scanner->line;
  buffer[1] = (char)(scanner->leading_join |
    (scanner->in_comment << 2) |
    (scanner->inline_try << 3));
  memcpy(buffer + 2, &scanner->groups, sizeof(scanner->groups));
  buffer[4] = (char)scanner->count;
  buffer[5] = (char)scanner->prefix;
  memcpy(buffer + HEADER_BYTES, scanner->levels, scanner->layout_size);
  memcpy(
    buffer + HEADER_BYTES + scanner->layout_size,
    scanner->frames,
    scanner->count * sizeof(Frame)
  );
  return state_size(scanner->layout_size, scanner->count);
}

static bool valid_layout(const uint8_t *levels, unsigned size) {
  while (size >= 4) {
    unsigned step = level_size(levels + size);
    if (step < 4 || step > size || level_suite(levels + size) > 1) return false;
    size -= step;
  }
  return size == 0;
}

void tree_sitter_python_external_scanner_deserialize(
  void *payload,
  const char *buffer,
  unsigned length
) {
  Scanner *scanner = payload;
  if (!scanner) return;
  if (
    length < HEADER_BYTES ||
    length > TREE_SITTER_SERIALIZATION_BUFFER_SIZE ||
    (uint8_t)buffer[0] > IN_LINE ||
    ((uint8_t)buffer[1] & 3) > NONBLANK_JOIN ||
    state_size(0, (uint8_t)buffer[4]) > length
  ) {
    *scanner = (Scanner){0};
    return;
  }
  uint8_t count = (uint8_t)buffer[4];
  unsigned size = length - state_size(0, count);
  const uint8_t *levels = (const uint8_t *)buffer + HEADER_BYTES;
  if (
    size != scanner->layout_size || memcmp(scanner->levels, levels, size) != 0
  ) {
    if (!valid_layout(levels, size)) {
      *scanner = (Scanner){0};
      return;
    }
    memcpy(scanner->levels, levels, size);
    scanner->layout_size = (uint16_t)size;
  }
  scanner->line = (enum LineState)buffer[0];
  scanner->leading_join = (enum LeadingJoin)(buffer[1] & 3);
  scanner->in_comment = (buffer[1] & 4) != 0;
  scanner->inline_try = (buffer[1] & 8) != 0;
  memcpy(&scanner->groups, buffer + 2, sizeof(scanner->groups));
  scanner->count = count;
  scanner->prefix = (uint8_t)buffer[5];
  memcpy(scanner->frames, levels + size, count * sizeof(Frame));
}

bool tree_sitter_python_external_scanner_scan(
  void *payload,
  TSLexer *lexer,
  const bool *valid
) {
  Scanner *scanner = payload;
  if (!scanner) return false;
  Frame *top = scanner->count ? &scanner->frames[scanner->count - 1] : NULL;
  lexer->mark_end(lexer);
  if (valid[TOK_RECOVERY]) {
    int32_t c = lexer->lookahead;
    if (
      lexer->eof(lexer) || scanner->in_comment || (top && !(top->flags & FIELD))
    )
      return false;
    if (scanner->groups && (horizontal(c) || newline(c))) return false;

    // An existing indent level is known; the owner of a new suite is not.
    static const bool recovery_tokens[TOKEN_COUNT] = {
      [TOK_LINE_START] = true,
      [TOK_DEDENT] = true,
      [TOK_NEWLINE] = true,
      [TOK_SPACE] = true,
      [TOK_LINE_CONTINUATION] = true,
      [TOK_CLOSE_PAREN] = true,
      [TOK_CLOSE_BRACKET] = true,
      [TOK_CLOSE_BRACE] = true,
      [TOK_TEXT_PREFIX] = true,
      [TOK_BYTES_PREFIX] = true,
      [TOK_FORMAT_PREFIX] = true,
      [TOK_TEMPLATE_PREFIX] = true,
      [TOK_STRING_OPEN] = true,
      [TOK_COMMENT_MARKER] = true,
    };
    valid = recovery_tokens;
  }
  if (
    valid[TOK_NUMBER_END] ||
    valid[TOK_NUMBER_SEPARATOR] ||
    valid[TOK_FRACTION_DIGITS] ||
    valid[TOK_LOWER_EXPONENT] ||
    valid[TOK_UPPER_EXPONENT] ||
    valid[TOK_LOWER_IMAGINARY_UNIT] ||
    valid[TOK_UPPER_IMAGINARY_UNIT]
  )
    return scan_number_part(lexer, valid);
  if (scanner->in_comment) return scan_comment(scanner, lexer, valid);
  if (top && !(top->flags & FIELD)) return scan_literal(scanner, lexer, valid);
  if (scanner->line < IN_LINE && lexer->lookahead != '#')
    return scan_start(scanner, lexer, valid);
  return scan_code(scanner, lexer, valid, top);
}
