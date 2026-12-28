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
  HEADER_BYTES = 8,
  STATE_CAPACITY = TREE_SITTER_SERIALIZATION_BUFFER_SIZE - HEADER_BYTES,
  FRAME_CAPACITY = STATE_CAPACITY / sizeof(Frame),
  MAX_FIELD_DEPTH = 3,
  // Tab padding can reach 7 * UINT32_MAX.
  MAX_LEVEL_BYTES = 5 + 5 + 1
};

enum LineState { BEFORE_LINE, AFTER_CODE, DEDENTING, INDENTED, IN_LINE, ENDED };
enum CommentState { NO_COMMENT, BEFORE_COMMENT, IN_COMMENT, AFTER_COMMENT };

typedef struct {
  uint8_t levels[STATE_CAPACITY];
  Frame frames[FRAME_CAPACITY];
  uint16_t layout_size;
  uint16_t groups;
  uint8_t count;
  uint8_t prefix;
  enum LineState line;
  enum CommentState comment;
  bool blank_line;
  bool stray_indent;
  uint8_t stray_depth;
  bool barry_as_flufl;
  bool decorator;
  bool spans_lines;
  bool before_symbol;
  uint8_t recovery_count;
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

static void skip_blanks(TSLexer *lexer) {
  while (horizontal(lexer->lookahead)) lexer->advance(lexer, true);
  lexer->mark_end(lexer);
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

static Indent wider(Indent indent, int32_t c) {
  if (!horizontal(c) || c == '\f') return (Indent){0};
  indent.column += c == '\t' ? 8 - indent.column % 8 : 1;
  ++indent.alternate;
  return indent;
}

static Indent indentation(TSLexer *lexer) {
  Indent indent = {0};
  while (horizontal(lexer->lookahead)) {
    indent = wider(indent, lexer->lookahead);
    advance(lexer);
  }
  return indent;
}

static uint64_t skip_line_ends(TSLexer *lexer) {
  Indent indent = {0};
  while (horizontal(lexer->lookahead) || newline(lexer->lookahead)) {
    indent = wider(indent, lexer->lookahead);
    lexer->advance(lexer, true);
  }
  lexer->mark_end(lexer);
  return indent.column;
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

enum { NAME_BYTES = sizeof("continue") + 1 };

static size_t take_ascii_word(TSLexer *lexer, char *name) {
  size_t length = 0;
  for (int32_t c; (c = lexer->lookahead) < 128 && !word_end(c); advance(lexer))
    if (length < NAME_BYTES - 1) name[length++] = (char)c;
  return length;
}

static enum Token take_keyword(TSLexer *lexer) {
  char name[NAME_BYTES] = {0};
  take_ascii_word(lexer, name);
  return lexer->lookahead < 128 ? keyword_token(name) : TOK_IDENTIFIER;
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

enum Role { NO_ROLE, GOES_ON, STARTS_ITEM };

static const enum Role roles[TOKEN_COUNT] = {
  [TOK_IDENTIFIER] = STARTS_ITEM,
  [TOK_UNDERSCORE] = STARTS_ITEM,
  [TOK_KEYWORD_FALSE] = STARTS_ITEM,
  [TOK_KEYWORD_NONE] = STARTS_ITEM,
  [TOK_KEYWORD_TRUE] = STARTS_ITEM,
  [TOK_KEYWORD_AND] = GOES_ON,
  [TOK_KEYWORD_AS] = GOES_ON,
  [TOK_KEYWORD_ASYNC] = GOES_ON,
  [TOK_KEYWORD_AWAIT] = STARTS_ITEM,
  [TOK_KEYWORD_ELSE] = GOES_ON,
  [TOK_KEYWORD_FOR] = GOES_ON,
  [TOK_KEYWORD_FROM] = GOES_ON,
  [TOK_KEYWORD_IF] = GOES_ON,
  [TOK_KEYWORD_IN] = GOES_ON,
  [TOK_KEYWORD_IS] = GOES_ON,
  [TOK_KEYWORD_LAMBDA] = STARTS_ITEM,
  [TOK_KEYWORD_NOT] = STARTS_ITEM,
  [TOK_KEYWORD_OR] = GOES_ON,
  [TOK_KEYWORD_YIELD] = STARTS_ITEM,
  [TOK_KEYWORD_MATCH] = STARTS_ITEM,
  [TOK_KEYWORD_TYPE] = STARTS_ITEM,
  [TOK_OPEN_PAREN] = STARTS_ITEM,
  [TOK_OPEN_BRACKET] = STARTS_ITEM,
  [TOK_OPEN_BRACE] = STARTS_ITEM,
  [TOK_DECIMAL_INTEGER_START] = STARTS_ITEM,
  [TOK_BASED_INTEGER_START] = STARTS_ITEM,
  [TOK_FLOAT_START] = STARTS_ITEM,
  [TOK_LEADING_ZERO_FLOAT_START] = STARTS_ITEM,
  [TOK_IMAGINARY_START] = STARTS_ITEM,
  [TOK_TEXT_PREFIX] = STARTS_ITEM,
  [TOK_BYTES_PREFIX] = STARTS_ITEM,
  [TOK_FORMAT_PREFIX] = STARTS_ITEM,
  [TOK_TEMPLATE_PREFIX] = STARTS_ITEM,
  [TOK_STRING_OPEN] = STARTS_ITEM,
};

static bool is_word(size_t token) {
  return token < TOK_LINE_START;
}

static bool starts_clause(TSLexer *lexer) {
  while (
    word_end(lexer->lookahead) &&
    !quote(lexer->lookahead) &&
    !newline(lexer->lookahead) &&
    lexer->lookahead != '#' &&
    !lexer->eof(lexer)
  )
    advance(lexer);
  return clause_keyword(take_keyword(lexer));
}

static bool starts_code(int32_t c) {
  return !word_end(c) || (c && strchr("\"#'()*+-.@[\\]{}~", c));
}

static bool
starts_deeper(const Scanner *scanner, TSLexer *lexer, uint64_t column) {
  Indent level = saved_indent(scanner->levels, scanner->layout_size);
  return column > level.column + scanner->stray_depth && !lexer->eof(lexer);
}

static void set_depth(Scanner *scanner, uint64_t column) {
  uint64_t level = saved_indent(scanner->levels, scanner->layout_size).column;
  uint64_t depth = column > level ? column - level : 0;
  scanner->stray_depth = depth < UINT8_MAX ? (uint8_t)depth : UINT8_MAX;
}

static bool fits_outer_level(const Scanner *scanner, uint64_t column) {
  unsigned size = scanner->layout_size;
  while (saved_indent(scanner->levels, size).column > column)
    size -= level_size(scanner->levels + size);
  return saved_indent(scanner->levels, size).column == column;
}

static bool blank(TSLexer *lexer) {
  return newline(lexer->lookahead) || lexer->lookahead == '#';
}

static void find_line_end(TSLexer *lexer) {
  while (!newline(lexer->lookahead) && !lexer->eof(lexer)) advance(lexer);
}

static void skip_line(TSLexer *lexer) {
  find_line_end(lexer);
  take_newline(lexer);
}

static uint64_t next_column(TSLexer *lexer) {
  for (;;) {
    uint64_t column = indentation(lexer).column;
    if (!blank(lexer)) return column;
    skip_line(lexer);
  }
}

static void skip_empty_lines(TSLexer *lexer) {
  while (horizontal(lexer->lookahead) || newline(lexer->lookahead))
    advance(lexer);
}

static void discard_open(Scanner *scanner) {
  scanner->groups = 0;
  scanner->count = 0;
  scanner->spans_lines = false;
}

static void close_group(Scanner *scanner) {
  if (!--scanner->groups) scanner->spans_lines = false;
}

static void end_line(Scanner *scanner, TSLexer *lexer) {
  scanner->blank_line = false;
  take_newline(lexer);
  lexer->mark_end(lexer);
}

static bool scan_empty_lines(Scanner *scanner, TSLexer *lexer) {
  do {
    end_line(scanner, lexer);
    indentation(lexer);
  } while (newline(lexer->lookahead));
  if (lexer->lookahead == '#') lexer->mark_end(lexer);
  return emit(lexer, TOK_SPACE);
}

static bool end_last_line(Scanner *scanner, TSLexer *lexer) {
  discard_open(scanner);
  scanner->line = scanner->decorator ? ENDED : AFTER_CODE;
  return emit(lexer, scanner->decorator ? TOK_LINE_START : TOK_NEWLINE);
}

static bool scan_line_end(
  Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  bool unmatched
) {
  end_line(scanner, lexer);
  enum Token token = TOK_NEWLINE;
  if (!valid[TOK_NEWLINE]) {
    token = TOK_BLOCK_NEWLINE;
    next_column(lexer);
  }
  if (lexer->eof(lexer)) return end_last_line(scanner, lexer);
  if (unmatched) {
    skip_empty_lines(lexer);
    while (
      !horizontal(lexer->lookahead) &&
      !newline(lexer->lookahead) &&
      !lexer->eof(lexer)
    )
      advance(lexer);
  }
  scanner->line = BEFORE_LINE;
  return emit(lexer, token);
}

static bool goes_on(TSLexer *lexer, bool deep) {
  if (lexer->eof(lexer)) return false;
  if (!starts_code(lexer->lookahead)) return true;
  return deep && roles[take_keyword(lexer)] != NO_ROLE;
}

static bool scan_broken_line_end(Scanner *scanner, TSLexer *lexer) {
  bool joined = scanner->blank_line;
  end_line(scanner, lexer);
  uint64_t column = indentation(lexer).column;
  bool blank_line = blank(lexer);
  if (blank_line && !joined) column = next_column(lexer);
  bool deep = starts_deeper(scanner, lexer, column);
  bool inside = scanner->groups > 0;
  bool closes = inside && closing(lexer->lookahead);
  if (joined || closes || (inside && goes_on(lexer, deep))) {
    scanner->blank_line = blank_line;
    return emit(lexer, closes ? TOK_SPACE : TOK_RECOVERY);
  }
  if (lexer->eof(lexer)) return end_last_line(scanner, lexer);
  discard_open(scanner);
  scanner->line = BEFORE_LINE;
  return emit(lexer, deep && !inside ? TOK_BLOCK_NEWLINE : TOK_NEWLINE);
}

static bool start_line(Scanner *scanner, TSLexer *lexer, enum Token token) {
  scanner->line = IN_LINE;
  scanner->decorator = lexer->lookahead == '@';
  return emit(lexer, token);
}

static bool scan_start(Scanner *scanner, TSLexer *lexer, const bool *valid) {
  bool padded = horizontal(lexer->lookahead);
  Indent indent = indentation(lexer);
  if (newline(lexer->lookahead)) return scan_empty_lines(scanner, lexer);
  if (lexer->lookahead == '#' || (lexer->eof(lexer) && padded))
    return finish(lexer, TOK_SPACE);
  bool joined = lexer->lookahead == '\\';
  if (joined) {
    if (scanner->blank_line)
      return padded ? finish(lexer, TOK_SPACE) : scan_continuation(lexer);
    if (!continued_indentation(lexer, &indent)) return false;
    if (blank(lexer) || lexer->eof(lexer)) {
      scanner->blank_line = true;
      return emit(lexer, TOK_SPACE);
    }
  }
  bool eof = lexer->eof(lexer);
  Indent top = saved_indent(scanner->levels, scanner->layout_size);
  if (scanner->stray_indent) indent = top;
  else scanner->stray_depth = 0;
  scanner->stray_indent = false;
  bool unfinished = valid[TOK_LINE_START] != valid[TOK_OUTER_LINE_START];
  bool ends_block = valid[TOK_DEDENT] ||
    (eof ? unfinished : fits_outer_level(scanner, indent.column));
  if (
    scanner->layout_size && (eof || indent.column < top.column) && ends_block
  ) {
    scanner->layout_size -= level_size(scanner->levels + scanner->layout_size);
    scanner->line = DEDENTING;
    return emit(lexer, TOK_DEDENT);
  }
  if (eof) return false;
  if (!joined) lexer->mark_end(lexer);
  if (
    indent.column > top.column &&
    indent.alternate > top.alternate &&
    valid[TOK_INDENT] &&
    push_indent(scanner, indent)
  ) {
    scanner->line = INDENTED;
    return emit(lexer, TOK_INDENT);
  }
  if (indent.column != top.column || indent.alternate != top.alternate) {
    scanner->stray_indent = true;
    set_depth(scanner, indent.column);
    return !joined && emit(lexer, TOK_RECOVERY);
  }
  enum Token token =
    scanner->line == DEDENTING ? TOK_OUTER_LINE_START : TOK_LINE_START;
  start_line(scanner, lexer, token);
  if (starts_clause(lexer)) emit(lexer, TOK_CLAUSE_START);
  return true;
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
    close_group(scanner);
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

static bool stop_at_line(Scanner *scanner, TSLexer *lexer) {
  scanner->spans_lines = true;
  return emit(lexer, TOK_SPACE);
}

static bool take_wide_name(TSLexer *lexer, char *name, size_t length) {
  bool wide = false;
  lexer->mark_end(lexer);
  while (lexer->lookahead > 127 || identifier_continue(lexer->lookahead)) {
    int32_t c = take_scalar(lexer);
    if (!(length ? identifier_continue(c) : identifier_start(c))) break;
    wide = true;
    if (length < NAME_BYTES - 1) {
      name[length++] = normalized_letter(c);
      if (normalized_constant(name)) continue;
    }
    lexer->mark_end(lexer);
  }
  return wide;
}

static bool scan_word(
  Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  const bool *stops
) {
  if (decimal_digit(lexer->lookahead)) return false;
  char name[NAME_BYTES] = {0};
  size_t length = take_ascii_word(lexer, name);
  int32_t next = lexer->lookahead;
  if (next > 127) {
    if (stops && stops[TOK_IDENTIFIER]) return stop_at_line(scanner, lexer);
    if (take_wide_name(lexer, name, length))
      return valid[TOK_IDENTIFIER] && emit(lexer, TOK_IDENTIFIER);
  }
  if (!length) return false;
  uint8_t flags = 0;
  enum Token token = quote(next) ? string_prefix(name, &flags) : TOKEN_COUNT;
  if (token == TOKEN_COUNT || !valid[token]) {
    flags = 0;
    token = strcmp(name, "_") ? keyword_token(name) : TOK_UNDERSCORE;
  }
  if (stops && stops[token]) return stop_at_line(scanner, lexer);
  if (next < 128) lexer->mark_end(lexer);
  if (
    valid[TOK_LAZY_IMPORT] &&
    !strcmp(name, "lazy") &&
    (horizontal(next) || next == '\\') &&
    lazy_import_follows(lexer)
  )
    token = TOK_LAZY_IMPORT;
  scanner->prefix = flags;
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
  if (newline(lexer->lookahead) && !(top->flags & TRIPLE)) {
    pop_string(scanner);
    return scan_broken_line_end(scanner, lexer);
  }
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
  return (top->flags & INTERPOLATED) &&
    (c == '{' || c == '}') &&
    scan_brace(scanner, lexer, valid);
}

static bool scan_before_comment(Scanner *scanner, TSLexer *lexer) {
  find_line_end(lexer);
  if (!lexer->eof(lexer)) {
    scanner->comment = BEFORE_COMMENT;
    return emit(lexer, TOK_COMMENT_START);
  }
  return end_last_line(scanner, lexer);
}

static bool start_comment(Scanner *scanner, TSLexer *lexer, const bool *valid) {
  advance(lexer);
  lexer->mark_end(lexer);
  find_line_end(lexer);
  bool complete = scanner->line != IN_LINE ||
    (!scanner->decorator && (valid[TOK_NEWLINE] || valid[TOK_LINE_START]));
  if (!complete && lexer->eof(lexer)) return false;
  scanner->comment = IN_COMMENT;
  // Invalidate the comment marker when the next keyword changes.
  skip_empty_lines(lexer);
  take_keyword(lexer);
  return emit(lexer, TOK_COMMENT_START);
}

static bool scan_comment(Scanner *scanner, TSLexer *lexer, const bool *valid) {
  if (lexer->eof(lexer) || newline(lexer->lookahead)) {
    if (!valid[TOK_COMMENT_END]) return false;
    scanner->comment = scanner->groups ? AFTER_COMMENT : NO_COMMENT;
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

static bool symbol_fits(int32_t c, const bool *valid) {
  if (quote(c)) return valid[TOK_STRING_OPEN];
  if (decimal_digit(c)) return valid[TOK_DECIMAL_INTEGER_START];
  enum Token delimiter = delimiter_token(c);
  if (delimiter != TOKEN_COUNT) return valid[delimiter] && !closing(c);
  return word_end(c) && c != '#';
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
  const bool *stops,
  Frame *field,
  uint8_t prefix
) {
  int32_t c = lexer->lookahead;
  if (c == '#')
    return valid[TOK_COMMENT_START] && start_comment(scanner, lexer, valid);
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
  if (c == '-') {
    advance(lexer);
    if (lexer->lookahead != '>') return false;
    advance(lexer);
    return finish(lexer, TOK_ARROW);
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
  if (token == TOKEN_COUNT) return scan_word(scanner, lexer, valid, stops);
  if (!valid[token]) return false;
  if (closing(c)) {
    bool open = scanner->groups && !field_level;
    if (!open && valid[TOK_RECOVERY]) return false;
    if (open && !valid[TOK_RECOVERY]) close_group(scanner);
    advance(lexer);
    lexer->mark_end(lexer);
    while (skip_joined_space(lexer) && scanner->groups && blank(lexer))
      skip_line(lexer);
    take_keyword(lexer);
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
  buffer[1] = (char)(scanner->comment |
    (scanner->blank_line << 2) |
    (scanner->stray_indent << 3) |
    (scanner->barry_as_flufl << 4) |
    (scanner->before_symbol << 5) |
    (scanner->decorator << 6) |
    (scanner->spans_lines << 7));
  memcpy(buffer + 2, &scanner->groups, sizeof(scanner->groups));
  buffer[4] = (char)scanner->count;
  buffer[5] = (char)scanner->prefix;
  buffer[6] = (char)scanner->recovery_count;
  buffer[7] = (char)scanner->stray_depth;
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
    (uint8_t)buffer[0] > ENDED ||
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
  scanner->comment = (enum CommentState)(buffer[1] & 3);
  scanner->blank_line = (buffer[1] & 4) != 0;
  scanner->stray_indent = (buffer[1] & 8) != 0;
  scanner->barry_as_flufl = (buffer[1] & 16) != 0;
  scanner->before_symbol = (buffer[1] & 32) != 0;
  scanner->decorator = (buffer[1] & 64) != 0;
  scanner->spans_lines = (buffer[1] & 128) != 0;
  memcpy(&scanner->groups, buffer + 2, sizeof(scanner->groups));
  scanner->count = count;
  scanner->prefix = (uint8_t)buffer[5];
  scanner->recovery_count = (uint8_t)buffer[6];
  scanner->stray_depth = (uint8_t)buffer[7];
  memcpy(scanner->frames, levels + size, count * sizeof(Frame));
}

static bool scan_token(Scanner *scanner, TSLexer *lexer, const bool *valid) {
  bool unmatched = false;
  if ((valid[TOK_BLOCK_NEWLINE] && !valid[TOK_RECOVERY]) || lexer->eof(lexer)) {
    unmatched = scanner->groups > 0;
    discard_open(scanner);
  }
  Frame *top = scanner->count ? &scanner->frames[scanner->count - 1] : NULL;
  uint8_t prefix = scanner->prefix;
  scanner->prefix = 0;
  lexer->mark_end(lexer);
  // A separate token lets edits regroup code before comments.
  if (scanner->comment == AFTER_COMMENT) {
    scanner->comment = NO_COMMENT;
    return emit(lexer, TOK_SPACE);
  }
  if (scanner->comment == IN_COMMENT)
    return scan_comment(scanner, lexer, valid);
  if (top && !(top->flags & FIELD)) return scan_literal(scanner, lexer, valid);
  if (scanner->line == INDENTED)
    return start_line(scanner, lexer, TOK_FIRST_LINE_START);
  if (
    lexer->eof(lexer) ? valid[TOK_RECOVERY] && scanner->line < IN_LINE
                      : valid[TOK_CLAUSE_START] && scanner->line == AFTER_CODE
  ) {
    scanner->line = ENDED;
    return emit(lexer, TOK_LINE_START);
  }
  if (valid[TOK_RECOVERY]) {
    if (scanner->line == IN_LINE) {
      skip_blanks(lexer);
      int32_t c = lexer->lookahead;
      if (c == '#' && scanner->comment == NO_COMMENT)
        return scan_before_comment(scanner, lexer);
      if (newline(c) || lexer->eof(lexer))
        return scan_broken_line_end(scanner, lexer);
      if (high_surrogate(c) || identifier_start(c))
        return scan_word(scanner, lexer, valid, NULL);
    }
    static const bool recovery_tokens[TOKEN_COUNT] = {
      [TOK_DEDENT] = true,
      [TOK_LINE_CONTINUATION] = true,
      [TOK_CLOSE_PAREN] = true,
      [TOK_CLOSE_BRACKET] = true,
      [TOK_CLOSE_BRACE] = true,
      [TOK_FIELD_CLOSE] = true,
      [TOK_STRING_OPEN] = true,
      [TOK_COMMENT_START] = true,
      [TOK_RECOVERY] = true,
    };
    valid = recovery_tokens;
  }
  if (valid[TOK_NOT_EQUAL_END] || valid[TOK_BARRY_NOT_EQUAL_END]) {
    enum Token end =
      scanner->barry_as_flufl ? TOK_BARRY_NOT_EQUAL_END : TOK_NOT_EQUAL_END;
    if (valid[end]) return emit(lexer, end);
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
  if (scanner->line != IN_LINE && lexer->lookahead != '#')
    return scan_start(scanner, lexer, valid);
  skip_blanks(lexer);
  if (
    newline(lexer->lookahead) &&
    valid[TOK_BLOCK_NEWLINE] &&
    valid[TOK_LINE_START]
  ) {
    uint64_t column = skip_line_ends(lexer);
    if (lexer->lookahead != '#' && !lexer->eof(lexer)) {
      set_depth(scanner, column);
      return start_line(scanner, lexer, TOK_LINE_START);
    }
  }
  bool next_line_tokens[TOKEN_COUNT];
  const bool *stops = NULL;
  if (newline(lexer->lookahead) && !valid[TOK_BLOCK_NEWLINE]) {
    bool closes = valid[TOK_CLOSE_PAREN] ||
      valid[TOK_CLOSE_BRACKET] ||
      valid[TOK_CLOSE_BRACE];
    // Recovery can count a skipped closer twice. Trust the grammar.
    if (!scanner->groups && closes) scanner->groups = 1;
    if (!scanner->groups) return scan_broken_line_end(scanner, lexer);
    bool deep = starts_deeper(scanner, lexer, skip_line_ends(lexer));
    bool awaits_item = valid[TOK_IDENTIFIER] && closes;
    for (size_t token = 0; token < TOKEN_COUNT; ++token) {
      bool fits =
        roles[token] == STARTS_ITEM || (awaits_item && is_word(token));
      next_line_tokens[token] =
        valid[token] || (fits && (deep || !is_word(token)));
    }
    if (!scanner->spans_lines) {
      if (deep && symbol_fits(lexer->lookahead, valid))
        return stop_at_line(scanner, lexer);
      stops = valid;
    }
    valid = next_line_tokens;
  }
  if (newline(lexer->lookahead) || lexer->eof(lexer))
    return scan_line_end(scanner, lexer, valid, unmatched);
  return scan_code(scanner, lexer, valid, stops, top, prefix);
}

static bool symbol_follows(TSLexer *lexer) {
  while (horizontal(lexer->lookahead)) advance(lexer);
  if (newline(lexer->lookahead) || lexer->eof(lexer)) return false;
  return !identifier_start(take_scalar(lexer));
}

static void separate_parses(
  Scanner *scanner,
  TSLexer *lexer,
  enum Token token,
  const bool *valid
) {
  if (valid[TOK_RECOVERY]) {
    if (!is_word(token)) ++scanner->recovery_count;
  } else if (valid[token]) {
    scanner->recovery_count = 0;
    scanner->before_symbol =
      scanner->groups && is_word(token) && symbol_follows(lexer);
  }
}

bool tree_sitter_python_external_scanner_scan(
  void *payload,
  TSLexer *lexer,
  const bool *valid
) {
  Scanner *scanner = payload;
  if (!scanner) return false;
  bool comment =
    scanner->comment == BEFORE_COMMENT || scanner->comment == IN_COMMENT;
  if (!scan_token(scanner, lexer, valid)) return false;
  if (!comment)
    separate_parses(scanner, lexer, (enum Token)lexer->result_symbol, valid);
  return true;
}
