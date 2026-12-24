#include "tokens.h"
#include "tree_sitter/alloc.h"
#include "tree_sitter/parser.h"
#include <stdint.h>
#include <string.h>

typedef struct {
  uint64_t column;
  uint64_t alternate;
} Indent;

enum Mode {
  RAW = 1,
  BYTES = 2,
  INTERPOLATED = 4,
  TRIPLE = 8,
  FIELD = 16,
  FORMAT = 32,
  AFTER_CHILD = 64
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
  MAX_FIELD_DEPTH = 3,
  // Tab padding can reach 7 * UINT32_MAX.
  MAX_LEVEL_BYTES = 5 + 5 + 1
};

enum LineState { BEFORE_LINE, DEDENTING, INDENTED, IN_LINE, IN_HEADER };

typedef struct {
  uint8_t levels[STATE_CAPACITY];
  Frame frames[FRAME_CAPACITY];
  uint16_t layout_size;
  uint16_t groups;
  uint8_t count;
  uint8_t prefix;
  enum LineState line;
  bool blank_join;
  bool in_comment;
  bool barry_as_flufl;
} Scanner;

static bool horizontal(int32_t c) {
  return c == ' ' || c == '\t' || c == '\f';
}
static bool newline(int32_t c) {
  return c == '\r' || c == '\n';
}

static bool closing(int32_t c) {
  return c == ')' || c == ']' || c == '}';
}

static void advance(TSLexer *lexer) {
  lexer->advance(lexer, false);
}

static bool high_surrogate(int32_t c) {
  return c >= 0xd800 && c <= 0xdbff;
}

static int32_t take_scalar(TSLexer *lexer) {
  int32_t first = lexer->lookahead;
  advance(lexer);
  if (first < 0xd800 || first > 0xdfff) return first;
  int32_t low = lexer->lookahead;
  if (first > 0xdbff || low < 0xdc00 || low > 0xdfff) return -1;
  advance(lexer);
  return 0x10000 + ((first - 0xd800) << 10) + (low - 0xdc00);
}

static bool take_pair(TSLexer *lexer) {
  lexer->mark_end(lexer);
  return take_scalar(lexer) >= 0;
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

static unsigned write_number(uint8_t *out, uint64_t value) {
  unsigned length = 0;
  while (value >= 128) {
    out[length++] = (uint8_t)(value | 128);
    value >>= 7;
  }
  out[length++] = (uint8_t)value;
  return length;
}

static uint64_t read_number(const uint8_t **cursor, const uint8_t *end) {
  uint64_t value = 0;
  for (unsigned shift = 0; *cursor < end && shift < 35; shift += 7) {
    uint8_t byte = *(*cursor)++;
    value |= (uint64_t)(byte & 127) << shift;
    if (!(byte & 128)) break;
  }
  return value;
}

static Indent indentation(TSLexer *lexer) {
  Indent indent = {0};
  while (horizontal(lexer->lookahead)) {
    if (lexer->lookahead == '\f') indent = (Indent){0};
    else {
      ++indent.alternate;
      indent.column += lexer->lookahead == '\t' ? 8 - indent.column % 8 : 1;
    }
    advance(lexer);
  }
  return indent;
}

static bool continued_indentation(TSLexer *lexer, Indent *indent) {
  uint64_t first_column = 0;
  do {
    if (!take_continuation(lexer)) return false;
    if (!first_column) first_column = indent->column;
    *indent = indentation(lexer);
  } while (lexer->lookahead == '\\');
  if (first_column)
    *indent = (Indent){.column = first_column, .alternate = first_column};
  return true;
}

static unsigned level_size(const uint8_t *end) {
  return end[-1];
}

static Indent saved_indent(const uint8_t *levels, unsigned size) {
  if (!size) return (Indent){0};
  const uint8_t *end = levels + size;
  const uint8_t *cursor = end - level_size(end);
  uint64_t alternate = read_number(&cursor, end - 1);
  uint64_t padding = read_number(&cursor, end - 1);
  return (Indent){.column = alternate + padding, .alternate = alternate};
}

static unsigned state_size(unsigned layout_size, unsigned count) {
  return HEADER_BYTES + layout_size + count * sizeof(Frame);
}

static bool state_fits(unsigned layout_size, unsigned count) {
  return state_size(layout_size, count) <=
    TREE_SITTER_SERIALIZATION_BUFFER_SIZE;
}

static bool push_indent(Scanner *scanner, Indent indent) {
  uint8_t level[MAX_LEVEL_BYTES];
  unsigned length = write_number(level, indent.alternate);
  length += write_number(level + length, indent.column - indent.alternate);
  unsigned size = length + 1;
  if (!state_fits(scanner->layout_size + size, scanner->count)) return false;
  level[length] = (uint8_t)size;
  memcpy(scanner->levels + scanner->layout_size, level, size);
  scanner->layout_size += (uint16_t)size;
  return true;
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

static bool take_text(TSLexer *lexer, const char *text) {
  while (*text) {
    if (lexer->lookahead != *text++) return false;
    advance(lexer);
  }
  return true;
}

static bool take_word(TSLexer *lexer, const char *suffix) {
  return take_text(lexer, suffix) && word_end(lexer->lookahead);
}

static bool quote(int32_t c) {
  return c == '\'' || c == '"';
}

static enum Token take_keyword(TSLexer *lexer) {
  char word[sizeof("continue") + 1] = {0};
  for (size_t length = 0; length < sizeof(word) - 1; ++length) {
    int32_t c = lexer->lookahead;
    if (word_end(c)) break;
    advance(lexer);
    if (c >= 128) return TOK_IDENTIFIER;
    word[length] = (char)c;
  }
  return keyword_token(word);
}

static bool clause_keyword(enum Token word) {
  switch (word) {
    case TOK_KEYWORD_ELIF:
    case TOK_KEYWORD_ELSE:
    case TOK_KEYWORD_EXCEPT:
    case TOK_KEYWORD_FINALLY:
      return true;
    default:
      return false;
  }
}

static bool header_keyword(enum Token word) {
  switch (word) {
    case TOK_KEYWORD_ASYNC:
    case TOK_KEYWORD_CASE:
    case TOK_KEYWORD_CLASS:
    case TOK_KEYWORD_DEF:
    case TOK_KEYWORD_FOR:
    case TOK_KEYWORD_IF:
    case TOK_KEYWORD_MATCH:
    case TOK_KEYWORD_TRY:
    case TOK_KEYWORD_WHILE:
    case TOK_KEYWORD_WITH:
      return true;
    default:
      return clause_keyword(word);
  }
}

static enum Token start_line(Scanner *scanner, TSLexer *lexer) {
  while (
    word_end(lexer->lookahead) &&
    !quote(lexer->lookahead) &&
    !newline(lexer->lookahead) &&
    lexer->lookahead != '#' &&
    !lexer->eof(lexer)
  )
    advance(lexer);
  enum Token word = take_keyword(lexer);
  scanner->line = header_keyword(word) ? IN_HEADER : IN_LINE;
  return word;
}

static bool deeper(const Scanner *scanner, uint64_t column) {
  return column > saved_indent(scanner->levels, scanner->layout_size).column;
}

static bool takes_next_line(TSLexer *lexer, const bool *valid) {
  if (word_end(lexer->lookahead) || decimal_digit(lexer->lookahead))
    return true;
  return valid[take_keyword(lexer)] ||
    quote(lexer->lookahead) ||
    valid[TOK_FUTURE_FEATURE_START];
}

static uint64_t next_column(TSLexer *lexer) {
  for (;;) {
    uint64_t column = indentation(lexer).column;
    if (!newline(lexer->lookahead) && lexer->lookahead != '#') return column;
    while (!newline(lexer->lookahead) && !lexer->eof(lexer)) advance(lexer);
    take_newline(lexer);
  }
}

static bool scan_line_end(Scanner *scanner, TSLexer *lexer, const bool *valid) {
  take_newline(lexer);
  lexer->mark_end(lexer);
  if (scanner->groups) {
    uint64_t column = indentation(lexer).column;
    while (newline(lexer->lookahead)) {
      take_newline(lexer);
      column = indentation(lexer).column;
    }
    if (!lexer->eof(lexer)) {
      lexer->mark_end(lexer);
      return (deeper(scanner, column) || takes_next_line(lexer, valid)) &&
        emit(lexer, TOK_SPACE);
    }
  } else if (!valid[TOK_BLOCK_NEWLINE] && !lexer->eof(lexer)) return false;
  enum Token token = TOK_NEWLINE;
  if (!valid[TOK_NEWLINE]) {
    next_column(lexer);
    if (!lexer->eof(lexer)) token = TOK_BLOCK_NEWLINE;
  }
  scanner->line = BEFORE_LINE;
  return emit(lexer, token);
}

static bool scan_broken_line_end(Scanner *scanner, TSLexer *lexer) {
  take_newline(lexer);
  lexer->mark_end(lexer);
  bool deep = deeper(scanner, next_column(lexer)) && !lexer->eof(lexer);
  if (scanner->groups && (deep || closing(lexer->lookahead)))
    return emit(lexer, TOK_SPACE);
  bool body = deep && scanner->line == IN_HEADER;
  scanner->line = BEFORE_LINE;
  return emit(lexer, body ? TOK_BLOCK_NEWLINE : TOK_NEWLINE);
}

static bool scan_start(Scanner *scanner, TSLexer *lexer, const bool *valid) {
  bool padded = horizontal(lexer->lookahead);
  Indent indent = indentation(lexer);
  if (newline(lexer->lookahead)) {
    scanner->blank_join = false;
    take_newline(lexer);
    return finish(lexer, TOK_SPACE);
  }
  if (lexer->lookahead == '#' || (lexer->eof(lexer) && padded))
    return finish(lexer, TOK_SPACE);
  bool joined = lexer->lookahead == '\\';
  if (joined) {
    if (scanner->blank_join)
      return padded ? finish(lexer, TOK_SPACE) : scan_continuation(lexer);
    if (!continued_indentation(lexer, &indent)) return false;
    if (
      newline(lexer->lookahead) || lexer->lookahead == '#' || lexer->eof(lexer)
    ) {
      scanner->blank_join = true;
      return emit(lexer, TOK_SPACE);
    }
  }
  bool eof = lexer->eof(lexer);
  Indent top = saved_indent(scanner->levels, scanner->layout_size);
  bool unfinished = valid[TOK_LINE_START] != valid[TOK_OUTER_LINE_START];
  if (
    scanner->layout_size &&
    (eof || indent.column < top.column) &&
    (valid[TOK_DEDENT] || (eof && unfinished))
  ) {
    scanner->layout_size -= level_size(scanner->levels + scanner->layout_size);
    scanner->line = DEDENTING;
    return emit(lexer, TOK_DEDENT);
  }
  if (eof) return false;
  if (!joined) lexer->mark_end(lexer);
  if (indent.column > top.column) {
    if (
      indent.alternate <= top.alternate ||
      !valid[TOK_INDENT] ||
      !push_indent(scanner, indent)
    )
      return false;
    scanner->line = INDENTED;
    return emit(lexer, TOK_INDENT);
  }
  if (indent.column < top.column || indent.alternate != top.alternate)
    return false;
  enum Token token =
    scanner->line == DEDENTING ? TOK_OUTER_LINE_START : TOK_LINE_START;
  if (clause_keyword(start_line(scanner, lexer)) && valid[TOK_CLAUSE_START])
    token = TOK_CLAUSE_START;
  if (valid[TOK_OUTER_LINE_START] && !valid[TOK_LINE_START])
    scanner->line = IN_HEADER;
  return valid[token] && emit(lexer, token);
}

static char normalized_letter(int32_t c) {
  if (c < 128) return (char)c;
  const char *spelling = nfkc_spelling(c);
  return spelling && !spelling[1] ? spelling[0] : '?';
}

static bool matches_import_name(TSLexer *lexer, const char *name) {
  while (!word_end(lexer->lookahead))
    if (normalized_letter(take_scalar(lexer)) != *name++) return false;
  return !*name;
}

static bool lazy_import_follows(TSLexer *lexer) {
  if (!skip_joined_space(lexer)) return false;
  return lexer->lookahead == 'i' ? take_word(lexer, "import")
                                 : take_word(lexer, "from");
}

static bool push_frame(Scanner *scanner, Frame frame) {
  if (!state_fits(scanner->layout_size, scanner->count + 1)) return false;
  scanner->frames[scanner->count++] = frame;
  return true;
}

static void pop_frame(Scanner *scanner) {
  if (scanner->frames[--scanner->count].flags & (FIELD | FORMAT)) {
    --scanner->groups;
    if (scanner->count && (scanner->frames[scanner->count - 1].flags & FORMAT))
      scanner->frames[scanner->count - 1].flags |= AFTER_CHILD;
  }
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

static bool keyword_after_number(TSLexer *lexer, int32_t first) {
  switch (first) {
    case 'a':
      return take_text(lexer, "nd");
    case 'e':
      return take_text(lexer, "lse");
    case 'f':
      return take_text(lexer, "or");
    case 'i':
      return lexer->lookahead == 'f' ||
        lexer->lookahead == 'n' ||
        lexer->lookahead == 's';
    case 'n':
      return take_text(lexer, "ot");
    case 'o':
      return lexer->lookahead == 'r';
    default:
      return false;
  }
}

static bool number_end(TSLexer *lexer) {
  int32_t c = lexer->lookahead;
  if (c >= 128 || word_end(c)) return true;
  advance(lexer);
  return keyword_after_number(lexer, c);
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
  return !need_digit && number_end(lexer) ? TOK_BASED_INTEGER_START
                                          : TOKEN_COUNT;
}

enum DecimalTail { NONZERO_DIGIT = 1, TRAILING_SEPARATOR = 2 };

static unsigned decimal_tail(TSLexer *lexer) {
  unsigned flags = 0;
  for (;;) {
    if (lexer->lookahead == '_') {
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
    if (first != '0' || !(tail & NONZERO_DIGIT))
      kind = TOK_DECIMAL_INTEGER_START;
  }
  if (lexer->lookahead == '.') {
    advance(lexer);
    kind = TOK_FLOAT_START;
    if (decimal_digit(lexer->lookahead)) {
      if (decimal_tail(lexer) & TRAILING_SEPARATOR) return TOKEN_COUNT;
    } else if (first == '.') return TOKEN_COUNT;
  }
  int32_t exponent = lexer->lookahead;
  if (lower_ascii(exponent) == 'e') {
    advance(lexer);
    bool sign = lexer->lookahead == '+' || lexer->lookahead == '-';
    if (sign) advance(lexer);
    if (!decimal_digit(lexer->lookahead)) {
      if (sign || !keyword_after_number(lexer, exponent)) return TOKEN_COUNT;
      return kind == TOKEN_COUNT ? TOK_LEADING_ZERO_FLOAT_START : kind;
    }
    if (decimal_tail(lexer) & TRAILING_SEPARATOR) return TOKEN_COUNT;
    kind = TOK_FLOAT_START;
  }
  if (lower_ascii(lexer->lookahead) == 'j') {
    advance(lexer);
    kind = TOK_IMAGINARY_START;
  }
  return kind != TOKEN_COUNT && number_end(lexer) ? kind : TOKEN_COUNT;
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

static enum Token string_prefix(const char *name, uint8_t *flags) {
  size_t length = strlen(name);
  int kind = length ? lower_ascii(name[0]) : 0;
  *flags = 0;
  if (length == 2) {
    int other = lower_ascii(name[1]);
    if (kind == 'r') kind = other;
    else if (other != 'r') return TOKEN_COUNT;
    if (kind == 'r' || kind == 'u') return TOKEN_COUNT;
    *flags = RAW;
  } else if (length != 1) return TOKEN_COUNT;
  switch (kind) {
    case 'r':
      *flags = RAW;
      return TOK_TEXT_PREFIX;
    case 'u':
      return TOK_TEXT_PREFIX;
    case 'b':
      *flags |= BYTES;
      return TOK_BYTES_PREFIX;
    case 'f':
      *flags |= INTERPOLATED;
      return TOK_FORMAT_PREFIX;
    case 't':
      *flags |= INTERPOLATED;
      return TOK_TEMPLATE_PREFIX;
    default:
      return TOKEN_COUNT;
  }
}

static bool normalized_constant(const char *name) {
  return !strcmp(name, "False") ||
    !strcmp(name, "None") ||
    !strcmp(name, "True");
}

static bool identifier_char(int32_t c, bool first) {
  return first ? identifier_start(c) : identifier_continue(c);
}

static bool scan_string_open(Scanner *scanner, TSLexer *lexer, uint8_t prefix) {
  Frame frame = {.flags = prefix, .quote = (char)lexer->lookahead};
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
  return push_frame(scanner, frame) && emit(lexer, TOK_STRING_OPEN);
}

static bool scan_word(Scanner *scanner, TSLexer *lexer, const bool *valid) {
  char name[sizeof("continue") + 1] = {0};
  size_t length = 0;
  bool ascii = true;
  int32_t next;
  for (;;) {
    next = lexer->lookahead;
    bool wide = next > 127;
    if (!wide && !identifier_char(next, !length)) break;
    int32_t c = take_scalar(lexer);
    if (wide && !identifier_char(c, !length)) break;
    ascii &= !wide;
    if (length < sizeof(name) - 1) {
      name[length++] = normalized_letter(c);
      if (!ascii && normalized_constant(name)) continue;
    }
    lexer->mark_end(lexer);
  }
  if (!length) return false;
  if (ascii && quote(next)) {
    uint8_t flags;
    enum Token prefix = string_prefix(name, &flags);
    if (prefix != TOKEN_COUNT && valid[prefix]) {
      scanner->prefix = flags;
      return emit(lexer, prefix);
    }
  }
  if (
    ascii &&
    valid[TOK_LAZY_IMPORT] &&
    !strcmp(name, "lazy") &&
    (horizontal(next) || next == '\\') &&
    lazy_import_follows(lexer)
  )
    return emit(lexer, TOK_LAZY_IMPORT);
  enum Token token = ascii ? keyword_token(name) : TOK_IDENTIFIER;
  if (ascii && !strcmp(name, "_")) token = TOK_UNDERSCORE;
  return valid[token] && emit(lexer, token);
}

static enum Token scan_escape(TSLexer *lexer, const Frame *frame) {
  int32_t c = lexer->lookahead;
  if (lexer->eof(lexer)) return TOKEN_COUNT;
  if (newline(c)) {
    take_newline(lexer);
    return TOK_SIMPLE_ESCAPE;
  }
  if (c >= '0' && c <= '7') return TOK_OCTAL_ESCAPE;
  if (take_scalar(lexer) < 0) return TOKEN_COUNT;
  if (c == 'x') return TOK_HEX_ESCAPE;
  if (frame->flags & BYTES) return TOK_SIMPLE_ESCAPE;
  if (c == 'N') return TOK_NAMED_ESCAPE_START;
  if (c == 'u') return TOK_SHORT_ESCAPE;
  return c == 'U' ? TOK_LONG_ESCAPE : TOK_SIMPLE_ESCAPE;
}

static bool
scan_escape_digits(TSLexer *lexer, enum Token token, unsigned count) {
  uint32_t value = 0;
  for (unsigned i = 0; i < count; ++i) {
    int d = hex_digit(lexer->lookahead);
    if (d < 0) return false;
    value = value * 16 + (uint32_t)d;
    advance(lexer);
  }
  return value <= 0x10ffff && finish(lexer, token);
}

static bool unicode_name_char(int32_t c, int32_t quote_char) {
  return !bad_source(c) && c != '}' && c != quote_char && !newline(c);
}

static bool scan_unicode_name(TSLexer *lexer, int32_t quote_char) {
  bool named = false;
  for (;;) {
    if (high_surrogate(lexer->lookahead)) {
      if (!take_pair(lexer)) return named && emit(lexer, TOK_UNICODE_NAME);
    } else if (unicode_name_char(lexer->lookahead, quote_char)) advance(lexer);
    else return named && finish(lexer, TOK_UNICODE_NAME);
    named = true;
  }
}

static unsigned format_depth(const Scanner *scanner, unsigned count) {
  unsigned depth = 0;
  while (depth < count && (scanner->frames[count - depth - 1].flags & FORMAT))
    ++depth;
  return depth;
}

static void pop_string(Scanner *scanner) {
  while (scanner->frames[scanner->count - 1].flags & FORMAT) pop_frame(scanner);
  pop_frame(scanner);
}

static bool scan_brace(Scanner *scanner, TSLexer *lexer, const bool *valid) {
  const Frame *top = &scanner->frames[scanner->count - 1];
  bool format = (top->flags & FORMAT) != 0;
  int32_t c = lexer->lookahead;
  advance(lexer);
  if (
    lexer->lookahead == c &&
    (!format || (c == '{' && (top->flags & AFTER_CHILD)))
  ) {
    advance(lexer);
    return valid[TOK_ESCAPED_BRACE] && finish(lexer, TOK_ESCAPED_BRACE);
  }
  if (c == '}') {
    if (!format || !valid[TOK_FIELD_CLOSE]) return false;
    pop_frame(scanner);
    return finish(lexer, TOK_FIELD_CLOSE);
  }
  if (!valid[TOK_FIELD_OPEN] || scanner->groups == UINT16_MAX) return false;
  if (format_depth(scanner, scanner->count) >= MAX_FIELD_DEPTH) return false;
  Frame field = {
    .flags = (top->flags & ~(FORMAT | AFTER_CHILD)) | FIELD,
    .quote = top->quote,
    .level = (uint16_t)(scanner->groups + 1)
  };
  if (!push_frame(scanner, field)) return false;
  ++scanner->groups;
  return finish(lexer, TOK_FIELD_OPEN);
}

static bool scan_literal(Scanner *scanner, TSLexer *lexer, const bool *valid) {
  Frame *top = &scanner->frames[scanner->count - 1];
  bool format = (top->flags & FORMAT) != 0;
  const enum Token content = format ? TOK_FORMAT_TEXT : TOK_STRING_CONTENT;
  int32_t c = lexer->lookahead;
  if (!valid[TOK_RECOVERY]) {
    if (valid[TOK_HEX_ESCAPE_DIGITS])
      return scan_escape_digits(lexer, TOK_HEX_ESCAPE_DIGITS, 2);
    if (valid[TOK_SHORT_ESCAPE_DIGITS])
      return scan_escape_digits(lexer, TOK_SHORT_ESCAPE_DIGITS, 4);
    if (valid[TOK_LONG_ESCAPE_DIGITS])
      return scan_escape_digits(lexer, TOK_LONG_ESCAPE_DIGITS, 8);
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
    if (valid[TOK_UNICODE_NAME]) return scan_unicode_name(lexer, top->quote);
  }
  bool has_text = false;
  for (;;) {
    c = lexer->lookahead;
    if (high_surrogate(c) && !(top->flags & BYTES)) {
      if (!valid[content]) return false;
      if (!take_pair(lexer)) return has_text && emit(lexer, content);
      has_text = true;
      continue;
    }
    if (
      bad_source(c) ||
      (newline(c) && !(top->flags & TRIPLE)) ||
      ((top->flags & BYTES) && c > 127)
    )
      break;
    if ((top->flags & INTERPOLATED) && (c == '{' || c == '}')) break;
    if (c == top->quote) {
      if (has_text) lexer->mark_end(lexer);
      unsigned count = 0;
      unsigned length = top->flags & TRIPLE ? 3 : 1;
      do {
        advance(lexer);
        ++count;
      } while (count < length && lexer->lookahead == c);
      if (count == length) {
        if (has_text) return emit(lexer, content);
        if (!valid[TOK_STRING_CLOSE]) return false;
        pop_string(scanner);
        return finish(lexer, TOK_STRING_CLOSE);
      }
    } else if (c == '\\') {
      if (has_text) lexer->mark_end(lexer);
      advance(lexer);
      int32_t next = lexer->lookahead;
      if (top->flags & RAW) {
        if (newline(next)) take_newline(lexer);
        else if (next == top->quote || next == '\\') advance(lexer);
      } else if (
        lexer->eof(lexer) ||
        ((!bad_source(next) || high_surrogate(next)) &&
          !((top->flags & BYTES) && next > 127) &&
          !((top->flags & INTERPOLATED) && (next == '{' || next == '}')))
      ) {
        if (has_text) return emit(lexer, content);
        enum Token token = scan_escape(lexer, top);
        if (token == TOKEN_COUNT || !valid[token]) return false;
        return finish(lexer, token);
      }
    } else advance(lexer);
    if (!valid[content]) return false;
    has_text = true;
  }
  if (has_text) return finish(lexer, content);
  if (valid[TOK_RECOVERY] && newline(c)) {
    pop_string(scanner);
    return scan_broken_line_end(scanner, lexer);
  }
  return (top->flags & INTERPOLATED) &&
    (c == '{' || c == '}') &&
    scan_brace(scanner, lexer, valid);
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
  if (!valid[TOK_COMMENT_CONTENT]) return false;
  bool text = false;
  while (!newline(lexer->lookahead)) {
    if (high_surrogate(lexer->lookahead)) {
      if (!take_pair(lexer)) return text && emit(lexer, TOK_COMMENT_CONTENT);
    } else {
      if (bad_source(lexer->lookahead)) break;
      advance(lexer);
    }
    text = true;
  }
  return text && finish(lexer, TOK_COMMENT_CONTENT);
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

static bool conversion_name(TSLexer *lexer) {
  int32_t c = take_scalar(lexer);
  char name = identifier_start(c) ? normalized_letter(c) : '?';
  return name == 's' || name == 'r' || name == 'a';
}

static bool scan_code(
  Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  Frame *field,
  uint8_t prefix
) {
  int32_t c = lexer->lookahead;
  if (horizontal(c)) {
    do {
      advance(lexer);
    } while (horizontal(lexer->lookahead));
    return finish(lexer, TOK_SPACE);
  }
  if (c == '#')
    return valid[TOK_COMMENT_MARKER] && start_comment(scanner, lexer);
  if (newline(c) || lexer->eof(lexer))
    return scan_line_end(scanner, lexer, valid);
  if (c == '\\')
    return valid[TOK_LINE_CONTINUATION] && scan_continuation(lexer);
  if (valid[TOK_INLINE_SUITE_START]) return emit(lexer, TOK_INLINE_SUITE_START);
  if (valid[TOK_ORDINARY_MODULE_START] || valid[TOK_FUTURE_MODULE_START]) {
    bool future = c == '_' &&
      matches_import_name(lexer, "__future__") &&
      skip_joined_space(lexer) &&
      lexer->lookahead != '.';
    enum Token token =
      future ? TOK_FUTURE_MODULE_START : TOK_ORDINARY_MODULE_START;
    return valid[token] && emit(lexer, token);
  }
  if (valid[TOK_FUTURE_FEATURE_START] && !word_end(c)) {
    if (matches_import_name(lexer, "barry_as_FLUFL"))
      scanner->barry_as_flufl = true;
    return emit(lexer, TOK_FUTURE_FEATURE_START);
  }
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
  if (field_level && c == '=' && valid[TOK_DEBUG_EQUAL]) {
    advance(lexer);
    return lexer->lookahead != '=' &&
      format_depth(scanner, scanner->count - 1) + 1 < MAX_FIELD_DEPTH &&
      finish(lexer, TOK_DEBUG_EQUAL);
  }
  if (field_level && c == '!' && valid[TOK_CONVERSION_START]) {
    advance(lexer);
    lexer->mark_end(lexer);
    return conversion_name(lexer) && emit(lexer, TOK_CONVERSION_START);
  }
  if (field_level && valid[TOK_CONVERSION_NAME])
    return conversion_name(lexer) && finish(lexer, TOK_CONVERSION_NAME);
  if (field_level && c == '}' && valid[TOK_FIELD_CLOSE]) {
    pop_frame(scanner);
    advance(lexer);
    return finish(lexer, TOK_FIELD_CLOSE);
  }
  if (
    (decimal_digit(c) || c == '.') &&
    (valid[TOK_DECIMAL_INTEGER_START] ||
      valid[TOK_BASED_INTEGER_START] ||
      valid[TOK_FLOAT_START] ||
      valid[TOK_LEADING_ZERO_FLOAT_START] ||
      valid[TOK_IMAGINARY_START])
  )
    return scan_number_start(lexer, valid);
  if (quote(c))
    return valid[TOK_STRING_OPEN] && scan_string_open(scanner, lexer, prefix);
  enum Token token = delimiter_token(c);
  if (token == TOKEN_COUNT) return scan_word(scanner, lexer, valid);
  if (!valid[token]) return false;
  if (closing(c)) {
    bool open = scanner->groups && !field_level;
    if (!open && valid[TOK_RECOVERY]) return false;
    if (open && !valid[TOK_RECOVERY]) --scanner->groups;
    advance(lexer);
    lexer->mark_end(lexer);
    if (token == TOK_CLOSE_PAREN && !scanner->groups) skip_joined_space(lexer);
    return emit(lexer, token);
  }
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
  buffer[1] = (char)(scanner->blank_join |
    (scanner->in_comment << 1) |
    (scanner->barry_as_flufl << 2));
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
  while (size) {
    unsigned step = level_size(levels + size);
    if (step < 3 || step > MAX_LEVEL_BYTES || step > size) return false;
    size -= step;
  }
  return true;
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
    (uint8_t)buffer[0] > IN_HEADER ||
    (uint8_t)buffer[1] > 7 ||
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
  scanner->blank_join = (buffer[1] & 1) != 0;
  scanner->in_comment = (buffer[1] & 2) != 0;
  scanner->barry_as_flufl = (buffer[1] & 4) != 0;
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
  // Discard unmatched brackets and strings left by recovery.
  if ((valid[TOK_BLOCK_NEWLINE] && !valid[TOK_RECOVERY]) || lexer->eof(lexer)) {
    scanner->groups = 0;
    scanner->count = 0;
  }
  Frame *top = scanner->count ? &scanner->frames[scanner->count - 1] : NULL;
  uint8_t prefix = scanner->prefix;
  scanner->prefix = 0;
  lexer->mark_end(lexer);
  if (scanner->in_comment) return scan_comment(scanner, lexer, valid);
  if (top && !(top->flags & FIELD)) return scan_literal(scanner, lexer, valid);
  if (scanner->line == INDENTED) {
    start_line(scanner, lexer);
    return valid[TOK_FIRST_LINE_START] && emit(lexer, TOK_FIRST_LINE_START);
  }
  if (valid[TOK_RECOVERY]) {
    int32_t c = lexer->lookahead;
    if (scanner->line >= IN_LINE) {
      if (scanner->groups && horizontal(c)) return false;
      if (newline(c)) return scan_broken_line_end(scanner, lexer);
      if (high_surrogate(c) || identifier_start(c))
        return scan_word(scanner, lexer, valid);
    }
    static const bool recovery_tokens[TOKEN_COUNT] = {
      [TOK_LINE_START] = true,
      [TOK_OUTER_LINE_START] = true,
      [TOK_CLAUSE_START] = true,
      [TOK_DEDENT] = true,
      [TOK_LINE_CONTINUATION] = true,
      [TOK_CLOSE_PAREN] = true,
      [TOK_CLOSE_BRACKET] = true,
      [TOK_CLOSE_BRACE] = true,
      [TOK_FIELD_CLOSE] = true,
      [TOK_STRING_OPEN] = true,
      [TOK_COMMENT_MARKER] = true,
      [TOK_RECOVERY] = true,
    };
    valid = recovery_tokens;
  }
  if (valid[TOK_NOT_EQUAL_END] || valid[TOK_BARRY_NOT_EQUAL_END]) {
    enum Token end =
      scanner->barry_as_flufl ? TOK_BARRY_NOT_EQUAL_END : TOK_NOT_EQUAL_END;
    return valid[end] && emit(lexer, end);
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
  if (scanner->line < IN_LINE && lexer->lookahead != '#')
    return scan_start(scanner, lexer, valid);
  return scan_code(scanner, lexer, valid, top, prefix);
}
