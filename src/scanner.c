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
  FORMAT = 32,
  ALLOW_CONVERSION_QUOTE = 64,
  CONVERSION_FIELD_BOUNDARY = 128
};

typedef struct {
  uint16_t level;
  uint8_t flags;
  char quote;
} Frame;

enum {
  HEADER_BYTES = 6,
  STATE_CAPACITY = TREE_SITTER_SERIALIZATION_BUFFER_SIZE - HEADER_BYTES
};

enum LeadingJoin { UNCHECKED_JOIN, BLANK_JOIN, NONBLANK_JOIN };
enum Dedent { NO_DEDENT, DEDENTING, AMBIGUOUS_DEDENT };
enum CaseBreak {
  NO_CASE_BREAK,
  PROBE_GROUP,
  KEEP_EXPRESSION,
  ALLOW_CASE_BREAK,
  PASSED_CASE,
  REQUIRE_CASE_HEADER
};

typedef struct {
  uint8_t levels[STATE_CAPACITY];
  Frame frames[STATE_CAPACITY / sizeof(Frame)];
  uint8_t count;
  uint8_t prefix;
  uint8_t radix;
  uint8_t inline_clauses;

  uint16_t groups;
  uint16_t layout_size;
  bool in_line;
  bool in_comment;
  enum Dedent dedent;
  enum CaseBreak case_break;
  bool inline_case;
  bool checked_trivia;
  bool replay_trivia;
  enum LeadingJoin leading_join;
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

static void skip_comment(TSLexer *lexer) {
  while (!lexer->eof(lexer) && !newline(lexer->lookahead)) advance(lexer);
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

static uint8_t level_clauses(const uint8_t *end) {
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

enum Clause {
  ELIF = 1,
  ELSE = 2,
  EXCEPT = 4,
  EXCEPT_GROUP = 8,
  FINALLY = 16,
  CASE = 32
};

typedef struct {
  enum Token token;
  uint8_t clauses;
} SuiteStart;

static const SuiteStart suite_starts[] = {
  {TOK_IF_SUITE_START, ELIF | ELSE},
  {TOK_LOOP_SUITE_START, ELSE},
  {TOK_TRY_SUITE_START, EXCEPT | EXCEPT_GROUP | FINALLY},
  {TOK_EXCEPT_SUITE_START, EXCEPT | ELSE | FINALLY},
  {TOK_EXCEPT_GROUP_SUITE_START, EXCEPT_GROUP | ELSE | FINALLY},
  {TOK_DEFAULT_EXCEPT_SUITE_START, ELSE | FINALLY},
  {TOK_TRY_ELSE_SUITE_START, FINALLY},
  {TOK_MATCH_INDENT, CASE},
  {TOK_INDENT, 0},
};

static const SuiteStart *suite_start(const bool *valid) {
  for (
    unsigned i = 0; i < sizeof(suite_starts) / sizeof(suite_starts[0]); ++i
  ) {
    if (valid[suite_starts[i].token]) return &suite_starts[i];
  }
  return NULL;
}

static bool push_indent(Scanner *scanner, Indent indent, uint8_t clauses) {
  uint8_t counts[10];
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
  out[size - 1] = (uint8_t)((size >> 8) | (clauses << 2));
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
    // Columns are linear until either quotient changes. Beyond the last
    // change, only the two slopes can reverse their order.
    if (last == UINT32_MAX) return a == b || compare(a, b) == order;
    if (compare(a * last + line.spaces, b * last + top.spaces) != order)
      return false;
    width = last + 1;
  }
}

static unsigned match_level(const Scanner *scanner) {
  for (unsigned size = scanner->layout_size; size;) {
    const uint8_t *end = scanner->levels + size;
    if (level_clauses(end) == CASE) return size;
    size -= level_size(end);
  }
  return 0;
}

static bool inside_case_suite(const Scanner *scanner, uint64_t line_column) {
  unsigned size = match_level(scanner);
  return size &&
    size < scanner->layout_size &&
    line_column > column(saved_indent(scanner->levels, size));
}

static bool at_case_indent(const Scanner *scanner, Indent line) {
  if (line.length > STATE_CAPACITY) return false;
  uint64_t next = column(line);
  for (unsigned size = scanner->layout_size; size;) {
    const uint8_t *end = scanner->levels + size;
    if (level_clauses(end) == CASE) {
      Indent level = saved_indent(scanner->levels, size);
      int order = compare(next, column(level));
      if (order >= 0) return order == 0 && consistent_indent(line, level, 0);
    }
    size -= level_size(end);
  }
  return false;
}

static bool case_excess(Scanner *scanner, TSLexer *lexer) {
  uint64_t margin = column(saved_indent(scanner->levels, scanner->layout_size));
  uint64_t position = 0;
  while (horizontal(lexer->lookahead)) {
    if (lexer->lookahead == '\f') position = 0;
    else position += lexer->lookahead == '\t' ? 8 - position % 8 : 1;
    lexer->advance(lexer, position <= margin);
  }
  if (position <= margin) return false;
  scanner->in_line = true;
  scanner->dedent = NO_DEDENT;
  scanner->leading_join = UNCHECKED_JOIN;
  return finish(lexer, TOK_CASE_EXCESS);
}

static bool word_end(int32_t c) {
  return c < 128 &&
    c != '_' &&
    !(c >= '0' && c <= '9') &&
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

static char matching_close(int32_t c) {
  switch (c) {
    case '(':
      return ')';
    case '[':
      return ']';
    case '{':
      return '}';
    default:
      return 0;
  }
}

static bool closing(int32_t c) {
  return c == ')' || c == ']' || c == '}';
}

static bool case_word(TSLexer *lexer) {
  return skip_joined_space(lexer) && take_word(lexer, "case");
}

enum Quoted { UNCLOSED_QUOTE, CLOSED_QUOTE, REPLACEMENT_FIELD };

static bool format_letter(int32_t c) {
  return c == 'f' || c == 'F' || c == 't' || c == 'T';
}

static unsigned quote_width(TSLexer *lexer) {
  int32_t q = lexer->lookahead;
  unsigned width = 0;
  do {
    advance(lexer);
    ++width;
  } while (width < 3 && lexer->lookahead == q);
  return width;
}

static bool skip_quoted_field(TSLexer *lexer, unsigned remaining);

static enum Quoted quoted_body(
  TSLexer *lexer,
  int32_t q,
  unsigned width,
  bool interpolated,
  unsigned remaining
) {
  if (width == 2) return CLOSED_QUOTE;
  bool triple = width == 3;
  unsigned run = 0;
  bool field = false;
  while (!lexer->eof(lexer)) {
    int32_t c = lexer->lookahead;
    if (field) {
      if (c == '}') field = false;
      else if (quote(c) || c == '{' || c == '#' || c == '\\')
        return REPLACEMENT_FIELD;
    } else if (interpolated && c == '{') {
      advance(lexer);
      if (lexer->lookahead == '{') advance(lexer);
      else if (remaining) {
        if (!skip_quoted_field(lexer, remaining - 1)) return UNCLOSED_QUOTE;
      } else field = true;
      run = 0;
      continue;
    }
    if (c == q) {
      advance(lexer);
      if (!triple || ++run == 3) return CLOSED_QUOTE;
    } else {
      run = 0;
      if (c == '\\') {
        advance(lexer);
        if (lexer->eof(lexer)) return UNCLOSED_QUOTE;
        if (interpolated && lexer->lookahead == '{') continue;
        if (newline(lexer->lookahead)) {
          take_newline(lexer);
          continue;
        }
      } else if (newline(c) && !triple && !field) return UNCLOSED_QUOTE;
      advance(lexer);
    }
  }
  return UNCLOSED_QUOTE;
}

static enum Quoted skip_quoted(TSLexer *lexer, unsigned remaining) {
  bool interpolated = format_letter(lexer->lookahead);
  if (interpolated) {
    advance(lexer);
    if (lexer->lookahead == 'r' || lexer->lookahead == 'R') advance(lexer);
    if (!quote(lexer->lookahead)) return CLOSED_QUOTE;
  }
  int32_t q = lexer->lookahead;
  return quoted_body(lexer, q, quote_width(lexer), interpolated, remaining);
}

static bool skip_quoted_field(TSLexer *lexer, unsigned remaining) {
  unsigned groups = 0;
  bool format = false;
  while (!lexer->eof(lexer)) {
    int32_t c = lexer->lookahead;
    if (!groups && c == '}') {
      advance(lexer);
      return true;
    }
    if (format) {
      advance(lexer);
      if (c == '{' && (!remaining || !skip_quoted_field(lexer, remaining - 1)))
        return false;
    } else if (quote(c) || format_letter(c)) {
      if (skip_quoted(lexer, remaining) != CLOSED_QUOTE) return false;
    } else if (c == '#') skip_comment(lexer);
    else {
      if (matching_close(c)) ++groups;
      else if (closing(c)) {
        if (!groups) return false;
        --groups;
      } else if (!groups && c == ':') format = true;
      advance(lexer);
    }
  }
  return false;
}

static bool possible_case_header(TSLexer *lexer) {
  if (!case_word(lexer) || !skip_joined_space(lexer)) return false;
  if (
    lexer->lookahead == '=' ||
    lexer->lookahead == '.' ||
    lexer->lookahead == ':'
  )
    return false;
  unsigned groups = 0;
  while (!lexer->eof(lexer)) {
    int32_t c = lexer->lookahead;
    if (c == ':' && !groups) {
      advance(lexer);
      if (lexer->lookahead != '=') return true;
      advance(lexer);
      continue;
    }
    if (quote(c) || format_letter(c)) {
      enum Quoted result = skip_quoted(lexer, 0);
      if (result != CLOSED_QUOTE) return result == REPLACEMENT_FIELD;
    } else if (c == '\\') {
      if (!take_continuation(lexer)) return false;
    } else if (c == '#') {
      skip_comment(lexer);
    } else {
      if (matching_close(c)) ++groups;
      else if (closing(c)) {
        if (!groups) return false;
        --groups;
      } else if (!groups && (newline(c) || c == ';')) return false;
      advance(lexer);
    }
  }
  return false;
}

static bool case_probe(Scanner *scanner, TSLexer *lexer, const bool *valid) {
  if (possible_case_header(lexer)) return emit(lexer, TOK_CASE_PROBE);
  if (!valid[TOK_SPACE]) return false;
  scanner->checked_trivia = true;
  return emit(lexer, TOK_SPACE);
}

static bool emit_dedent(
  Scanner *scanner,
  TSLexer *lexer,
  enum Token token,
  bool ambiguous
) {
  scanner->layout_size -= level_size(scanner->levels + scanner->layout_size);
  scanner->dedent = ambiguous ? AMBIGUOUS_DEDENT : DEDENTING;
  return emit(lexer, token);
}

static bool scan_start(Scanner *scanner, TSLexer *lexer, const bool *valid) {
  if (valid[TOK_CASE_EXCESS]) return case_excess(scanner, lexer);
  if (valid[TOK_CASE_BRANCH]) return emit(lexer, TOK_CASE_BRANCH);
  bool padded = horizontal(lexer->lookahead);
  uint8_t runs[STATE_CAPACITY + 5];
  Indent indent = indentation(lexer, runs);
  if (newline(lexer->lookahead)) {
    if (!valid[TOK_SPACE]) return false;
    scanner->leading_join = UNCHECKED_JOIN;
    take_newline(lexer);
    return finish(lexer, TOK_SPACE);
  }
  if (lexer->lookahead == '#' || (lexer->eof(lexer) && padded)) {
    if (!padded || !valid[TOK_SPACE]) return false;
    return finish(lexer, TOK_SPACE);
  }
  if (lexer->lookahead == '\\' && valid[TOK_LINE_CONTINUATION]) {
    if (scanner->leading_join == UNCHECKED_JOIN) {
      if (!valid[TOK_SPACE]) return false;
      scanner->leading_join =
        joined_line_is_blank(lexer) ? BLANK_JOIN : NONBLANK_JOIN;
      return emit(lexer, TOK_SPACE);
    }
    if (scanner->leading_join == BLANK_JOIN) {
      if (padded) return valid[TOK_SPACE] && finish(lexer, TOK_SPACE);
      return take_continuation(lexer) && finish(lexer, TOK_LINE_CONTINUATION);
    }
  }
  bool eof = lexer->eof(lexer);
  if (indent.length > STATE_CAPACITY) return false;
  Indent top = saved_indent(scanner->levels, scanner->layout_size);
  uint64_t line_column = column(indent);
  int order = compare(line_column, column(top));
  if (valid[TOK_INCOMPLETE_SUITE] && eof)
    return emit(lexer, TOK_INCOMPLETE_SUITE);
  if (valid[TOK_INVALID_SUITE] && !eof && order <= 0)
    return emit(lexer, TOK_INVALID_SUITE);
  bool ambiguous = !eof &&
    (scanner->dedent == AMBIGUOUS_DEDENT ||
      !consistent_indent(indent, top, order));
  if (scanner->layout_size && (eof || order < 0) && valid[TOK_DEDENT]) {
    return emit_dedent(scanner, lexer, TOK_DEDENT, ambiguous);
  }
  if (eof) return false;
  if (lexer->lookahead == 'c' || scanner->leading_join == NONBLANK_JOIN) {
    if (order > 0 && !ambiguous && valid[TOK_CASE_MARGIN])
      return case_word(lexer) && emit(lexer, TOK_CASE_MARGIN);
    if (
      order > 0 &&
      scanner->layout_size &&
      level_clauses(scanner->levels + scanner->layout_size) == CASE
    ) {
      if (valid[TOK_CASE_PROBE] && !scanner->checked_trivia)
        return case_probe(scanner, lexer, valid);
      if (valid[TOK_CASE_EMPTY_BODY])
        return case_word(lexer) && emit(lexer, TOK_CASE_EMPTY_BODY);
    }
    if (
      (valid[TOK_CASE_PROBE] || valid[TOK_CASE_DEDENT]) &&
      inside_case_suite(scanner, line_column)
    ) {
      if (valid[TOK_CASE_PROBE] && !scanner->checked_trivia)
        return case_probe(scanner, lexer, valid);
      if (valid[TOK_CASE_DEDENT]) {
        if (!case_word(lexer)) return false;
        return emit_dedent(scanner, lexer, TOK_CASE_DEDENT, ambiguous);
      }
    }
  }
  enum Token token = order == 0    ? TOK_LINE_START
    : scanner->dedent != NO_DEDENT ? TOK_BAD_DEDENT
                                   : TOK_UNEXPECTED_INDENT;
  if (order == 0 && scanner->case_break == REQUIRE_CASE_HEADER)
    token = TOK_RECOVERED_CASE_START;
  if (ambiguous) token = TOK_TAB_INDENT;
  const SuiteStart *start = order > 0 ? suite_start(valid) : NULL;
  if (start) {
    token = ambiguous ? TOK_TAB_INDENT : start->token;
    if (!valid[token] || !push_indent(scanner, indent, start->clauses))
      return false;
  }
  if (valid[token]) {
    if (token == TOK_RECOVERED_CASE_START) scanner->case_break = NO_CASE_BREAK;
    scanner->in_line = true;
    scanner->checked_trivia = false;
    scanner->leading_join = UNCHECKED_JOIN;
    scanner->dedent = NO_DEDENT;
    return finish(lexer, token);
  }
  return false;
}

enum ImportWord { NO_NAME, MODULE_NAME, FUTURE_NAME, IMPORT_WORD };

static enum ImportWord import_word(TSLexer *lexer) {
  int32_t c = lexer->lookahead;
  if (word_end(c) || (c >= '0' && c <= '9')) return NO_NAME;
  if (c == 'i' && take_word(lexer, "import")) return IMPORT_WORD;
  // Only ASCII underscore can start an identifier and normalize to underscore.
  if (c == '_') {
    const char *next = "__future__";
    while (*next && nfkc_future_letter(lexer->lookahead) == *next) {
      advance(lexer);
      ++next;
    }
    if (!*next && word_end(lexer->lookahead)) return FUTURE_NAME;
  }
  while (!word_end(lexer->lookahead)) advance(lexer);
  return MODULE_NAME;
}

static bool scan_invalid_lazy(TSLexer *lexer) {
  if (!take_word(lexer, "lazy")) return false;
  lexer->mark_end(lexer);
  if (
    !skip_joined_space(lexer) ||
    !take_word(lexer, "from") ||
    !skip_joined_space(lexer)
  )
    return false;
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
  return (future || (skip_joined_space(lexer) && lexer->lookahead == '*')) &&
    emit(lexer, TOK_INVALID_LAZY);
}

static bool starts_clause(const Scanner *scanner, TSLexer *lexer, Indent next) {
  if (
    next.length > STATE_CAPACITY ||
    (lexer->lookahead != 'e' && lexer->lookahead != 'f')
  )
    return false;
  uint8_t clauses = scanner->inline_clauses;
  uint64_t next_column = column(next);
  for (unsigned size = scanner->layout_size;;) {
    Indent parent = saved_indent(scanner->levels, size);
    int order = compare(next_column, column(parent));
    if (order > 0) return false;
    if (order == 0) {
      if (!consistent_indent(next, parent, 0)) return false;
      break;
    }
    if (!size) return false;
    const uint8_t *end = scanner->levels + size;
    clauses = level_clauses(end);
    size -= level_size(end);
  }
  if (!clauses) return false;
  if (lexer->lookahead == 'f')
    return (clauses & FINALLY) &&
      take_word(lexer, "finally") &&
      skip_joined_space(lexer) &&
      lexer->lookahead == ':';
  advance(lexer);
  if (lexer->lookahead == 'x') {
    if (
      !(clauses & (EXCEPT | EXCEPT_GROUP)) ||
      !take_word(lexer, "xcept") ||
      !skip_joined_space(lexer)
    )
      return false;
    return clauses & (lexer->lookahead == '*' ? EXCEPT_GROUP : EXCEPT);
  }
  if (lexer->lookahead != 'l') return false;
  advance(lexer);
  if (lexer->lookahead == 'i')
    return (clauses & ELIF) && take_word(lexer, "if");
  return (clauses & ELSE) &&
    take_word(lexer, "se") &&
    skip_joined_space(lexer) &&
    lexer->lookahead == ':';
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

static bool decimal_digit(int32_t c) {
  return c >= '0' && c <= '9';
}

static int hex_digit(int32_t c) {
  if (decimal_digit(c)) return c - '0';
  c = lower_ascii(c);
  return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static enum Token based_number_start(TSLexer *lexer, int base) {
  bool starts_or = lexer->lookahead == 'o';
  advance(lexer);
  if (starts_or && lexer->lookahead == 'r') {
    lexer->mark_end(lexer);
    return take_word(lexer, "r") ? TOKEN_COUNT : TOK_PARTIAL_BASED_INTEGER;
  }
  bool need_digit = true;
  if (lexer->lookahead == '_') advance(lexer);
  for (;;) {
    int digit = hex_digit(lexer->lookahead);
    if (digit < 0 || digit >= base) break;
    advance(lexer);
    need_digit = lexer->lookahead == '_';
    if (need_digit) advance(lexer);
  }
  bool invalid_digit = decimal_digit(lexer->lookahead);
  if (!need_digit && !invalid_digit) return TOK_BASED_INTEGER_START;
  lexer->mark_end(lexer);
  return invalid_digit ? TOK_RADIX_PREFIX : TOK_PARTIAL_BASED_INTEGER;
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
      if (decimal_tail(lexer) & TRAILING_SEPARATOR)
        return TOK_PARTIAL_FLOAT_START;
    } else if (first == '.') return TOKEN_COUNT;
  }
  int32_t c = lexer->lookahead;
  if (lower_ascii(c) == 'e') {
    advance(lexer);
    if (c == 'e' && lexer->lookahead == 'l')
      return take_word(lexer, "lse") ? kind : TOK_PARTIAL_FLOAT_START;
    if (lexer->lookahead == '+' || lexer->lookahead == '-') advance(lexer);
    if (
      !decimal_digit(lexer->lookahead) ||
      (decimal_tail(lexer) & TRAILING_SEPARATOR)
    )
      return TOK_PARTIAL_FLOAT_START;
    kind = TOK_FLOAT_START;
  }
  return lower_ascii(lexer->lookahead) == 'j' ? TOK_IMAGINARY_START : kind;
}

// A suffix can change the kind of the entire literal, including whether
// leading zeros are legal. Recheck it before emitting the first group.
static bool
scan_number_start(Scanner *scanner, TSLexer *lexer, const bool *valid) {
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
  if (token == TOK_RADIX_PREFIX) scanner->radix = (uint8_t)base;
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

static bool scan_radix(Scanner *scanner, TSLexer *lexer, const bool *valid) {
  int32_t c = lexer->lookahead;
  if (c >= '0' && c <= '9') {
    int first_invalid = '0' + scanner->radix;
    enum Token run = c < first_invalid ? TOK_RADIX_DIGITS : TOK_BAD_BASE_DIGITS;
    if (!valid[run]) return false;
    do {
      advance(lexer);
      c = lexer->lookahead;
    } while (
      c >= '0' && c <= '9' && (c < first_invalid) == (run == TOK_RADIX_DIGITS)
    );
    return finish(lexer, run);
  }
  if (c == '_' && valid[TOK_RADIX_SEPARATOR]) {
    advance(lexer);
    return finish(lexer, TOK_RADIX_SEPARATOR);
  }
  if (lexer->eof(lexer) && valid[TOK_INCOMPLETE_DIGITS])
    return emit(lexer, TOK_INCOMPLETE_DIGITS);
  if (valid[TOK_INVALID_DIGITS]) return emit(lexer, TOK_INVALID_DIGITS);
  if (!valid[TOK_RADIX_END]) return false;
  scanner->radix = 0;
  return emit(lexer, TOK_RADIX_END);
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
  if (!quote(lexer->lookahead)) return TOKEN_COUNT;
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
  if (token == TOKEN_COUNT || !valid[token]) return false;
  scanner->prefix = flags;
  return finish(lexer, token);
}

static enum Token
conversion_quote_mode(TSLexer *lexer, Frame *field, uint64_t groups) {
  field->flags &= ~ALLOW_CONVERSION_QUOTE;
  while (!lexer->eof(lexer)) {
    int32_t c = lexer->lookahead;
    if (quote(c)) {
      if (c != field->quote) break;
      unsigned width = quote_width(lexer);
      if ((field->flags & TRIPLE) && width < 3)
        field->flags |= ALLOW_CONVERSION_QUOTE;
      else if (quoted_body(lexer, c, width, true, 0) != UNCLOSED_QUOTE)
        return TOK_CONVERSION_PROBE;
      break;
    }
    if (!groups && (c == ':' || c == '}')) break;
    if (c == '#') skip_comment(lexer);
    else {
      if (matching_close(c)) ++groups;
      else if (groups && closing(c)) --groups;
      advance(lexer);
    }
  }
  return TOK_PLAIN_CONVERSION;
}

static bool conversion_literal_ahead(TSLexer *lexer, const Frame *field) {
  uint8_t flags = 0;
  if (!quote(lexer->lookahead) && string_prefix(lexer, &flags) == TOKEN_COUNT)
    return false;
  if (lexer->lookahead != field->quote) return true;
  return (field->flags & ALLOW_CONVERSION_QUOTE) &&
    quoted_body(
      lexer,
      field->quote,
      quote_width(lexer),
      (flags & INTERPOLATED) != 0,
      0
    ) != UNCLOSED_QUOTE;
}

static bool bad_source(int32_t c) {
  return c <= 0 || (c >= 0xd800 && c <= 0xdfff);
}

static bool scan_bad_source(TSLexer *lexer, const bool *valid) {
  bool nul = lexer->lookahead == 0;
  enum Token token = nul ? TOK_NUL : TOK_ENCODING;
  if (!valid[token] || lexer->eof(lexer)) return false;
  do {
    advance(lexer);
  } while (
    !lexer->eof(lexer) &&
    bad_source(lexer->lookahead) &&
    (lexer->lookahead == 0) == nul
  );
  return finish(lexer, token);
}

static enum Token truncated_escape(TSLexer *lexer) {
  if (lexer->eof(lexer)) return TOK_INCOMPLETE_ESCAPE;
  return bad_source(lexer->lookahead) ? TOK_ESCAPE_SEQUENCE
                                      : TOK_INVALID_ESCAPE;
}

static enum Token
scan_escape(TSLexer *lexer, const Frame *frame, enum Token content) {
  advance(lexer);
  int32_t c = lexer->lookahead;
  if (lexer->eof(lexer))
    return frame->flags & RAW ? content : TOK_INCOMPLETE_ESCAPE;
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
    if (d < 0) {
      bool completable =
        c != 'U' || !i || value <= (0x10ffffu >> ((8 - i) * 4));
      return completable ? truncated_escape(lexer) : TOK_INVALID_ESCAPE;
    }
    value = value * 16 + (uint32_t)d;
    advance(lexer);
  }
  if (value > 0x10ffff) return TOK_INVALID_ESCAPE;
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
  enum Token name_end = eof ? TOK_INCOMPLETE_NAME_END : TOK_INVALID_NAME_END;
  if (valid[name_end] && (eof || !bad_source(c))) return emit(lexer, name_end);
  if (eof || (newline(c) && !(top->flags & TRIPLE))) {
    enum Token missing = format
      ? (eof ? TOK_INCOMPLETE_FIELD_CLOSE : TOK_INVALID_FIELD_CLOSE)
      : (eof ? TOK_INCOMPLETE_STRING_CLOSE : TOK_INVALID_STRING_CLOSE);
    if (!valid[missing]) return false;
    pop_frame(scanner);
    return emit(lexer, missing);
  }
  if (bad_source(c)) return scan_bad_source(lexer, valid);
  if (c == top->quote) {
    if (top->flags & TRIPLE) {
      for (unsigned i = 1; i < 3; ++i) {
        advance(lexer);
        if (lexer->lookahead != c)
          return valid[content] && finish(lexer, content);
      }
    }
    if (format) {
      if (!valid[TOK_INVALID_FIELD_CLOSE]) return false;
      pop_frame(scanner);
      return emit(lexer, TOK_INVALID_FIELD_CLOSE);
    }
    if (!valid[TOK_STRING_CLOSE]) return false;
    advance(lexer);
    pop_frame(scanner);
    return finish(lexer, TOK_STRING_CLOSE);
  }
  if (c == '\\') {
    enum Token token = scan_escape(lexer, top, content);
    return valid[token] && finish(lexer, token);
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
    if (c == '}' && format && valid[TOK_FIELD_CLOSE]) {
      pop_frame(scanner);
      return finish(lexer, TOK_FIELD_CLOSE);
    }
    return c == '}' && valid[TOK_STRAY_BRACE] && finish(lexer, TOK_STRAY_BRACE);
  }
  if ((top->flags & BYTES) && c > 127) {
    if (!valid[TOK_NON_ASCII]) return false;
    do {
      advance(lexer);
    } while (lexer->lookahead > 127 && !bad_source(lexer->lookahead));
    return finish(lexer, TOK_NON_ASCII);
  }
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

static bool scan_comment(Scanner *scanner, TSLexer *lexer, const bool *valid) {
  if (lexer->eof(lexer) || newline(lexer->lookahead)) {
    if (!valid[TOK_COMMENT_END]) return false;
    scanner->in_comment = false;
    return emit(lexer, TOK_COMMENT_END);
  }
  if (bad_source(lexer->lookahead)) return scan_bad_source(lexer, valid);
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

typedef struct {
  int32_t character;
  bool eof;
  bool recovery_boundary;
  bool case_header;
} LineLookahead;

static LineLookahead line_lookahead(TSLexer *lexer) {
  return (
    LineLookahead
  ){.character = lexer->lookahead, .eof = lexer->eof(lexer)};
}

static LineLookahead following_line(const Scanner *scanner, TSLexer *lexer) {
  take_newline(lexer);
  uint8_t runs[STATE_CAPACITY + 5];
  Indent indent = indentation(lexer, runs);
  if (!skip_joined_space(lexer)) return (LineLookahead){.character = '\\'};
  LineLookahead look = line_lookahead(lexer);
  if (look.character == 'c' && scanner->case_break != NO_CASE_BREAK) {
    look.case_header =
      at_case_indent(scanner, indent) && possible_case_header(lexer);
    look.recovery_boundary = look.case_header &&
      (scanner->case_break == ALLOW_CASE_BREAK ||
        scanner->case_break == REQUIRE_CASE_HEADER);
  } else look.recovery_boundary = starts_clause(scanner, lexer, indent);
  return look;
}

static LineLookahead after_trivia(const Scanner *scanner, TSLexer *lexer) {
  if (!skip_joined_space(lexer)) return (LineLookahead){.character = '\\'};
  LineLookahead look = line_lookahead(lexer);
  while (scanner->groups) {
    if (look.character == '#') {
      skip_comment(lexer);
      look = line_lookahead(lexer);
    }
    if (!newline(look.character)) break;
    look = following_line(scanner, lexer);
  }
  return look;
}

static bool scan_field(
  Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  Frame *top,
  LineLookahead look,
  bool padded
) {
  int32_t c = look.character;
  if (c == ':' && valid[TOK_FIELD_LAMBDA_END])
    return emit(lexer, TOK_FIELD_LAMBDA_END);
  if (valid[TOK_INCOMPLETE_CONVERSION_NAME] && look.eof)
    return emit(lexer, TOK_INCOMPLETE_CONVERSION_NAME);
  if (
    valid[TOK_INVALID_CONVERSION_NAME] &&
    (look.recovery_boundary || c == '}' || c == ':' || c == top->quote)
  )
    return emit(lexer, TOK_INVALID_CONVERSION_NAME);
  if (valid[TOK_INCOMPLETE_FIELD_VALUE] && look.eof)
    return emit(lexer, TOK_INCOMPLETE_FIELD_VALUE);
  if (
    valid[TOK_INVALID_FIELD_VALUE] &&
    (look.recovery_boundary || c == '}' || c == ':' || c == '!' || c == '=')
  )
    return emit(lexer, TOK_INVALID_FIELD_VALUE);
  if (
    (look.eof && valid[TOK_INCOMPLETE_FIELD_CLOSE]) ||
    (valid[TOK_INVALID_FIELD_CLOSE] &&
      (look.recovery_boundary || (c == top->quote && !valid[TOK_STRING_OPEN])))
  ) {
    pop_frame(scanner);
    return emit(
      lexer,
      look.eof ? TOK_INCOMPLETE_FIELD_CLOSE : TOK_INVALID_FIELD_CLOSE
    );
  }
  if (!padded && c == '}' && valid[TOK_FIELD_CLOSE]) {
    pop_frame(scanner);
    advance(lexer);
    return finish(lexer, TOK_FIELD_CLOSE);
  }
  if (!padded && c == ':' && valid[TOK_FORMAT_COLON]) {
    top->flags =
      (top->flags &
        ~(FIELD | ALLOW_CONVERSION_QUOTE | CONVERSION_FIELD_BOUNDARY)) |
      FORMAT;
    advance(lexer);
    return finish(lexer, TOK_FORMAT_COLON);
  }
  return false;
}

// The first colon commits this group to a balanced suffix. Leave the field
// its last brace when the same character could close a conversion group.
static bool conversion_group_boundary(
  TSLexer *lexer,
  int32_t expected,
  const Frame *field
) {
  char local[64];
  char *closes = local;
  unsigned capacity = sizeof(local), depth = 0;
  bool found = false;
  bool outer_quote = !(field->flags & ALLOW_CONVERSION_QUOTE);
  if (lexer->lookahead == '}') expected = 0;
  advance(lexer);
  while (!lexer->eof(lexer)) {
    int32_t c = lexer->lookahead;
    if (!expected && (c == ':' || closing(c))) {
      found = true;
      break;
    }
    if (quote(c) || format_letter(c)) {
      unsigned remaining = STATE_CAPACITY / sizeof(Frame);
      if (!expected && outer_quote && c == field->quote) {
        unsigned width = quote_width(lexer);
        if (
          !(field->flags & TRIPLE) ||
          width == 3 ||
          quoted_body(lexer, c, width, false, remaining) != CLOSED_QUOTE
        )
          break;
      } else if (skip_quoted(lexer, remaining) != CLOSED_QUOTE) break;
      outer_quote = false;
      continue;
    }
    if (c == '#') {
      skip_comment(lexer);
      continue;
    }
    char close = matching_close(c);
    if (expected && close) {
      if (depth == capacity) {
        if (depth >= UINT16_MAX) break;
        char *grown = ts_calloc(capacity * 2, sizeof(*grown));
        if (!grown) break;
        memcpy(grown, closes, depth);
        if (closes != local) ts_free(closes);
        closes = grown;
        capacity *= 2;
      }
      closes[depth++] = close;
    } else if (closing(c)) {
      if (depth) {
        if (c != closes[--depth]) break;
      } else {
        if (c != expected) break;
        if (c != '}') {
          found = true;
          break;
        }
        expected = 0;
      }
    }
    advance(lexer);
  }
  if (closes != local) ts_free(closes);
  return found;
}

static bool scan_conversion_group(
  Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  Frame *top,
  LineLookahead look
) {
  int32_t c = look.character;
  if (c == ':' || c == '}') {
    const struct {
      enum Token token;
      char close;
    } groups[] = {
      {TOK_CONVERSION_PAREN_BOUNDARY, ')'},
      {TOK_CONVERSION_BRACKET_BOUNDARY, ']'},
      {TOK_CONVERSION_BRACE_BOUNDARY, '}'}
    };
    for (unsigned i = 0; i < sizeof(groups) / sizeof(groups[0]); ++i) {
      if (!valid[groups[i].token] || (c == '}' && groups[i].close != c))
        continue;
      if (
        !(top->flags & CONVERSION_FIELD_BOUNDARY) &&
        conversion_group_boundary(lexer, groups[i].close, top)
      )
        return emit(lexer, groups[i].token);
      top->flags |= CONVERSION_FIELD_BOUNDARY;
      break;
    }
  } else if (
    !look.eof &&
    !look.recovery_boundary &&
    (!closing(c) || valid[delimiter_token(c)])
  )
    return false;
  --scanner->groups;
  return emit(lexer, TOK_CONVERSION_DROP_GROUP);
}

static bool field_suffix_ahead(TSLexer *lexer) {
  advance(lexer);
  return lexer->lookahead != '=';
}

static bool scan_line_issue(
  Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  LineLookahead look,
  bool field_level,
  bool physical_eof
) {
  int32_t next = look.character;
  bool closer = closing(next);
  bool boundary = look.recovery_boundary ||
    (field_level && (next == '!' || next == '=')) ||
    ((newline(next) || next == '#') && !scanner->groups) ||
    next == ';' ||
    next == ',' ||
    next == ':' ||
    closer;
  if (look.eof || boundary) {
    const enum Token issues[] = {
      look.eof ? TOK_INCOMPLETE_ASSIGNMENT_VALUE : TOK_INVALID_ASSIGNMENT_VALUE,
      look.eof ? TOK_INCOMPLETE_OPERAND : TOK_INVALID_OPERAND,
    };
    for (unsigned i = 0; i < sizeof(issues) / sizeof(issues[0]); ++i)
      if (valid[issues[i]]) return emit(lexer, issues[i]);
    enum Token condition =
      look.eof ? TOK_INCOMPLETE_CONDITION : TOK_INVALID_CONDITION;
    if (!closer && valid[condition]) return emit(lexer, condition);
  }
  if (valid[TOK_INCOMPLETE_COLON] && look.eof)
    return emit(lexer, TOK_INCOMPLETE_COLON);
  if (valid[TOK_INVALID_COLON] && (newline(next) || next == '#'))
    return emit(lexer, TOK_INVALID_COLON);
  if (valid[TOK_INCOMPLETE_SUITE] && physical_eof) {
    scanner->in_line = false;
    return emit(lexer, TOK_INCOMPLETE_SUITE);
  }

  bool mismatch = closer &&
    !valid[delimiter_token(next)] &&
    !(next == '}' && valid[TOK_FIELD_CLOSE]);
  if (scanner->groups && (look.eof || look.recovery_boundary || mismatch)) {
    const enum Token closes[] = {
      look.eof ? TOK_INCOMPLETE_CLOSE_PAREN : TOK_INVALID_CLOSE_PAREN,
      look.eof ? TOK_INCOMPLETE_CLOSE_BRACKET : TOK_INVALID_CLOSE_BRACKET,
      look.eof ? TOK_INCOMPLETE_CLOSE_BRACE : TOK_INVALID_CLOSE_BRACE,
    };
    for (unsigned i = 0; i < sizeof(closes) / sizeof(closes[0]); ++i) {
      if (valid[closes[i]]) {
        --scanner->groups;
        return emit(lexer, closes[i]);
      }
    }
  }
  return false;
}

static bool group_may_reach_case(const Scanner *scanner, TSLexer *lexer) {
  bool case_ahead = false;
  unsigned depth = 1;
  while (!lexer->eof(lexer)) {
    int32_t c = lexer->lookahead;
    if (newline(c)) {
      take_newline(lexer);
      uint8_t runs[STATE_CAPACITY + 5];
      Indent next = indentation(lexer, runs);
      if (
        (lexer->lookahead == 'c' || lexer->lookahead == '\\') &&
        at_case_indent(scanner, next)
      )
        case_ahead = true;
      if (
        (lexer->lookahead == 'e' || lexer->lookahead == 'f') &&
        starts_clause(scanner, lexer, next)
      )
        return case_ahead;
    } else if (case_ahead && c == ':') return true;
    else if (quote(c) || format_letter(c)) {
      if (skip_quoted(lexer, 0) != CLOSED_QUOTE) return true;
    } else if (c == '\\') {
      if (!take_continuation(lexer)) return true;
    } else if (c == '#') {
      skip_comment(lexer);
    } else {
      if (matching_close(c)) ++depth;
      else if (closing(c) && !--depth) return false;
      advance(lexer);
    }
  }
  return false;
}

static bool
scan_line_token(Scanner *scanner, TSLexer *lexer, const bool *valid) {
  int32_t c = lexer->lookahead;
  bool end = newline(c);
  bool eof = lexer->eof(lexer);
  if (c == ':' && (valid[TOK_EXPRESSION_COLON] || valid[TOK_CASE_COLON])) {
    advance(lexer);
    if (lexer->lookahead == '=') return false;
    if (valid[TOK_EXPRESSION_COLON]) return finish(lexer, TOK_EXPRESSION_COLON);
    scanner->inline_case = true;
    return finish(lexer, TOK_CASE_COLON);
  }
  if (c == '#' && valid[TOK_COMMENT_MARKER]) {
    scanner->in_comment = true;
    advance(lexer);
    return finish(lexer, TOK_COMMENT_MARKER);
  }
  if (end || eof) {
    if (scanner->groups) {
      if (!end || !valid[TOK_SPACE]) return false;
      take_newline(lexer);
      scanner->checked_trivia = false;
      return finish(lexer, TOK_SPACE);
    }
    if (!valid[TOK_NEWLINE]) return false;
    if (end) take_newline(lexer);
    scanner->replay_trivia = false;
    scanner->inline_clauses = 0;
    scanner->inline_case = false;
    if (scanner->case_break != REQUIRE_CASE_HEADER)
      scanner->case_break = NO_CASE_BREAK;
    scanner->in_line = false;
    return finish(lexer, TOK_NEWLINE);
  }
  if (c == '\\' && valid[TOK_LINE_CONTINUATION]) {
    if (!take_continuation(lexer)) return false;
    return finish(lexer, TOK_LINE_CONTINUATION);
  }
  const SuiteStart *start = suite_start(valid);
  if (start && start->clauses && start->clauses != CASE) {
    scanner->inline_clauses = start->clauses;
    return emit(lexer, start->token);
  }
  if (bad_source(c)) return scan_bad_source(lexer, valid);
  if (
    (decimal_digit(c) || c == '.') &&
    (valid[TOK_GROUPED_INTEGER_START] ||
      valid[TOK_BASED_INTEGER_START] ||
      valid[TOK_FLOAT_START] ||
      valid[TOK_IMAGINARY_START] ||
      valid[TOK_PARTIAL_BASED_INTEGER] ||
      valid[TOK_PARTIAL_FLOAT_START] ||
      valid[TOK_RADIX_PREFIX])
  )
    return scan_number_start(scanner, lexer, valid);
  if (
    c == 'c' && scanner->case_break == PASSED_CASE && valid[TOK_CONTINUED_CASE]
  ) {
    if (!take_word(lexer, "case")) return false;
    scanner->case_break = PROBE_GROUP;
    return finish(lexer, TOK_CONTINUED_CASE);
  }
  if (c == 'l' && valid[TOK_INVALID_LAZY]) return scan_invalid_lazy(lexer);
  enum Token delimiter = delimiter_token(c);
  if (delimiter == TOKEN_COUNT) return scan_string_start(scanner, lexer, valid);
  if (!valid[delimiter]) return false;
  if (closing(c)) {
    if (!scanner->groups) return false;
    --scanner->groups;
    if (!scanner->groups) scanner->case_break = NO_CASE_BREAK;
  } else {
    if (scanner->groups == UINT16_MAX) return false;
    ++scanner->groups;
  }
  advance(lexer);
  lexer->mark_end(lexer);
  if (!closing(c) && scanner->groups == 1 && scanner->layout_size) {
    unsigned level = match_level(scanner);
    if (
      level &&
      (level < scanner->layout_size || scanner->inline_case) &&
      group_may_reach_case(scanner, lexer)
    )
      scanner->case_break = PROBE_GROUP;
  }
  return emit(lexer, delimiter);
}

static bool
scan_line(Scanner *scanner, TSLexer *lexer, const bool *valid, Frame *top) {
  if (valid[TOK_CASE_BRANCH]) return emit(lexer, TOK_CASE_BRANCH);
  if (valid[TOK_CONVERSION_BRANCH]) return emit(lexer, TOK_CONVERSION_BRANCH);
  unsigned field_groups =
    top && scanner->groups > top->level ? scanner->groups - top->level : 0;
  if (top && valid[TOK_PLAIN_CONVERSION])
    return emit(lexer, conversion_quote_mode(lexer, top, field_groups));
  if (top && valid[TOK_ALLOW_CONVERSION_QUOTE]) {
    top->flags |= ALLOW_CONVERSION_QUOTE;
    return emit(lexer, TOK_ALLOW_CONVERSION_QUOTE);
  }
  if (scanner->case_break == PROBE_GROUP && valid[TOK_CASE_PROBE]) {
    scanner->case_break = KEEP_EXPRESSION;
    return emit(lexer, TOK_CASE_PROBE);
  }
  if (valid[TOK_ALLOW_CASE_BREAK]) {
    scanner->case_break = ALLOW_CASE_BREAK;
    return emit(lexer, TOK_ALLOW_CASE_BREAK);
  }
  bool padded = horizontal(lexer->lookahead);
  while (horizontal(lexer->lookahead)) advance(lexer);
  bool eof = lexer->eof(lexer);
  int32_t c = lexer->lookahead;
  bool end = newline(c);
  if (valid[TOK_INCOMPLETE_DIGITS] && eof && !padded)
    return emit(lexer, TOK_INCOMPLETE_DIGITS);
  if (valid[TOK_INVALID_DIGITS]) return emit(lexer, TOK_INVALID_DIGITS);
  bool field_level = top && top->level == scanner->groups;
  if (field_level && padded && valid[TOK_FIELD_CLOSE])
    return valid[TOK_SPACE] && finish(lexer, TOK_SPACE);
  bool trivia = c == '\\' || (scanner->groups && (end || c == '#'));
  if (scanner->replay_trivia && !trivia && !eof && !padded) {
    if (!valid[TOK_SPACE]) return false;
    scanner->replay_trivia = false;
    return emit(lexer, TOK_SPACE);
  }
  bool preview = trivia && !scanner->replay_trivia;
  LineLookahead look =
    preview ? after_trivia(scanner, lexer) : line_lookahead(lexer);
  if (!preview && !top && c == ';') look.recovery_boundary = true;
  if (
    field_groups &&
    valid[TOK_CONVERSION_DROP_GROUP] &&
    scan_conversion_group(scanner, lexer, valid, top, look)
  )
    return true;
  if (
    !preview &&
    top &&
    valid[TOK_CONVERSION_LITERAL_START] &&
    (c == top->quote || (!padded && (quote(c) || string_prefix_letter(c))))
  ) {
    if (padded && (top->flags & ALLOW_CONVERSION_QUOTE))
      return finish(lexer, TOK_SPACE);
    if (!padded && conversion_literal_ahead(lexer, top))
      return emit(lexer, TOK_CONVERSION_LITERAL_START);
    if (field_groups) {
      if (c == top->quote && valid[TOK_CONVERSION_DROP_GROUP]) {
        --scanner->groups;
        return emit(lexer, TOK_CONVERSION_DROP_GROUP);
      }
      return false;
    }
    return scan_field(scanner, lexer, valid, top, look, padded);
  }
  bool peek = !preview &&
    field_level &&
    end &&
    (scanner->layout_size || scanner->inline_clauses) &&
    !scanner->checked_trivia;
  if (peek) {
    LineLookahead following = following_line(scanner, lexer);
    look.recovery_boundary = following.recovery_boundary;
    look.case_header = following.case_header;
  }
  int32_t next = look.character;
  bool peek_field = top &&
    !field_level &&
    !scanner->checked_trivia &&
    (next == '!' || (next == ':' && !valid[TOK_EXPRESSION_COLON]));
  if (peek_field) look.recovery_boundary = field_suffix_ahead(lexer);
  if (
    (!preview &&
      field_level &&
      scan_field(scanner, lexer, valid, top, look, padded)) ||
    scan_line_issue(scanner, lexer, valid, look, field_level, eof)
  ) {
    if (look.case_header && look.recovery_boundary)
      scanner->case_break = REQUIRE_CASE_HEADER;
    return true;
  }
  if (preview) {
    if (!valid[TOK_SPACE]) return false;
    scanner->replay_trivia = true;
    if (look.case_header && scanner->case_break != REQUIRE_CASE_HEADER)
      scanner->case_break = PASSED_CASE;
    return emit(lexer, TOK_SPACE);
  }
  if (peek || (peek_field && padded)) {
    if (!valid[TOK_SPACE]) return false;
    scanner->checked_trivia = true;
    return emit(lexer, TOK_SPACE);
  }
  if (padded) {
    if (!valid[TOK_SPACE]) return false;
    if (!end) scanner->checked_trivia = false;
    return finish(lexer, TOK_SPACE);
  }
  return !peek_field && scan_line_token(scanner, lexer, valid);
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
  buffer[0] = (char)(scanner->in_line |
    (scanner->dedent << 1) |
    (scanner->in_comment << 3) |
    (scanner->leading_join << 4) |
    (scanner->replay_trivia << 6) |
    (scanner->inline_case << 7));
  buffer[1] = (char)(scanner->checked_trivia |
    (scanner->radix << 1) |
    (scanner->case_break << 5));
  memcpy(buffer + 2, &scanner->groups, sizeof(scanner->groups));
  buffer[4] = (char)scanner->count;
  buffer[5] = (char)(scanner->prefix | (scanner->inline_clauses << 3));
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
    if (step < 4 || step > size) return false;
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
  scanner->in_line = (buffer[0] & 1) != 0;
  scanner->dedent = (enum Dedent)(((uint8_t)buffer[0] >> 1) & 3);
  scanner->in_comment = (buffer[0] & 8) != 0;
  scanner->leading_join = (enum LeadingJoin)(((uint8_t)buffer[0] >> 4) & 3);
  scanner->replay_trivia = (buffer[0] & 64) != 0;
  scanner->inline_case = (buffer[0] & 128) != 0;
  scanner->checked_trivia = (buffer[1] & 1) != 0;
  scanner->radix = ((uint8_t)buffer[1] >> 1) & 15;
  scanner->case_break = (enum CaseBreak)((uint8_t)buffer[1] >> 5);
  memcpy(&scanner->groups, buffer + 2, sizeof(scanner->groups));
  scanner->count = count;
  scanner->prefix = (uint8_t)buffer[5] & (RAW | BYTES | INTERPOLATED);
  scanner->inline_clauses = (uint8_t)buffer[5] >> 3;
  memcpy(scanner->frames, levels + size, count * sizeof(Frame));
}

bool tree_sitter_python_external_scanner_scan(
  void *payload,
  TSLexer *lexer,
  const bool *valid
) {
  Scanner *scanner = payload;
  if (!scanner || valid[TOK_RECOVERY]) return false;
  lexer->mark_end(lexer);
  if (scanner->radix) return scan_radix(scanner, lexer, valid);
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
  Frame *top = scanner->count ? &scanner->frames[scanner->count - 1] : NULL;
  if (top && !(top->flags & FIELD)) return scan_literal(scanner, lexer, valid);
  if (
    !scanner->in_line && !(lexer->lookahead == '#' && valid[TOK_COMMENT_MARKER])
  )
    return scan_start(scanner, lexer, valid);
  return scan_line(scanner, lexer, valid, top);
}
