#include <assert.h>
#ifdef TREE_SITTER_REUSE_ALLOCATOR
#include <stdlib.h>
void *(*ts_current_calloc)(size_t, size_t) = calloc;
void (*ts_current_free)(void *) = free;
#endif
#include "../src/tree_sitter/parser.h"

typedef struct {
  TSLexer lexer;
  const char *text;
  unsigned position;
  unsigned end;
} Input;

static void step(TSLexer *lexer, bool skip) {
  (void)skip;
  Input *input = (Input *)lexer;
  assert(input->text[input->position]);
  lexer->lookahead = input->text[++input->position];
}

static void mark(TSLexer *lexer) {
  Input *input = (Input *)lexer;
  input->end = input->position;
}

static bool at_end(const TSLexer *lexer) {
  return lexer->lookahead == 0;
}

#include "../src/scanner.c"

static bool
scan(Scanner *scanner, const char *text, enum Token token, unsigned end) {
  Input input = {
    .lexer =
      {.advance = step, .mark_end = mark, .eof = at_end, .lookahead = text[0]},
    .text = text
  };
  bool valid[TOKEN_COUNT] = {[TOK_SPACE] = true};
  valid[token] = true;
  bool scanned =
    tree_sitter_python_external_scanner_scan(scanner, &input.lexer, valid);
  if (scanned) {
    assert(input.lexer.result_symbol == token);
    assert(input.end == end);
  }
  return scanned;
}

static void tab_indented_suite_restores_its_columns_and_dedent(void) {
  Scanner *scanner = tree_sitter_python_external_scanner_create();
  assert(scan(scanner, "\tpass", TOK_INDENT, 1));
  assert(scan(scanner, "\r\n", TOK_NEWLINE, 2));
  char state[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
  unsigned length =
    tree_sitter_python_external_scanner_serialize(scanner, state);
  tree_sitter_python_external_scanner_deserialize(scanner, NULL, 0);
  tree_sitter_python_external_scanner_deserialize(scanner, state, length);
  assert(!scan(scanner, "        pass", TOK_LINE_START, 8));
  assert(scan(scanner, "\tpass", TOK_LINE_START, 1));
  assert(scan(scanner, "", TOK_NEWLINE, 0));
  assert(scan(scanner, "", TOK_DEDENT, 0));
  assert(!scan(scanner, "", TOK_DEDENT, 0));
  tree_sitter_python_external_scanner_destroy(scanner);
}

static void
indentation_and_replacement_fields_share_the_serialized_limit(void) {
  Scanner scanner = {0};
  enum { field_depth = 227, full_depth = 229 };
  char line[full_depth + 3] = {0};
  for (unsigned depth = 1; depth <= field_depth; ++depth) {
    line[depth - 1] = ' ';
    line[depth] = 'x';
    assert(scan(&scanner, line, TOK_INDENT, depth));
    if (depth < field_depth) assert(scan(&scanner, "\n", TOK_NEWLINE, 1));
  }
  assert(scan(&scanner, "f\"", TOK_FORMAT_PREFIX, 1));
  assert(scan(&scanner, "\"", TOK_STRING_OPEN, 1));
  assert(scan(&scanner, "{", TOK_FIELD_OPEN, 1));
  assert(!scan(&scanner, "\"", TOK_STRING_OPEN, 1));

  char state[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
  memset(state, '!', sizeof(state));
  unsigned length =
    tree_sitter_python_external_scanner_serialize(&scanner, state);
  assert(length == 1022);
  assert(length <= sizeof(state) && sizeof(state) - length < sizeof(Frame));
  if (length < sizeof(state)) assert(state[length] == '!');

  Scanner restored = {0};
  tree_sitter_python_external_scanner_deserialize(&restored, state, length);
  assert(scan(&restored, "}", TOK_FIELD_CLOSE, 1));
  assert(scan(&restored, "\"", TOK_STRING_CLOSE, 1));
  assert(scan(&restored, "\n", TOK_NEWLINE, 1));
  for (unsigned depth = field_depth + 1; depth <= full_depth; ++depth) {
    line[depth - 1] = ' ';
    line[depth] = 'x';
    assert(scan(&restored, line, TOK_INDENT, depth));
    assert(scan(&restored, "\n", TOK_NEWLINE, 1));
  }
  line[full_depth] = ' ';
  line[full_depth + 1] = 'x';
  assert(!scan(&restored, line, TOK_INDENT, full_depth + 1));
  for (unsigned depth = full_depth; depth > 0; --depth)
    assert(scan(&restored, "", TOK_DEDENT, 0));
  assert(!scan(&restored, "", TOK_DEDENT, 0));
}

static void mixed_indentation_compares_every_tab_width_after_restore(void) {
  Scanner scanner = {0};
  assert(scan(&scanner, "  \t\tpass", TOK_INDENT, 4));
  assert(scan(&scanner, "\n", TOK_NEWLINE, 1));
  char state[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
  unsigned length =
    tree_sitter_python_external_scanner_serialize(&scanner, state);
  assert(length == 11);
  Scanner restored = {0};
  tree_sitter_python_external_scanner_deserialize(&restored, state, length);
  assert(scan(&restored, " \t \tpass", TOK_TAB_INDENT, 4));
  assert(scan(&restored, "\n", TOK_NEWLINE, 1));
  assert(scan(&restored, "\t  \tpass", TOK_LINE_START, 4));
}

static void radix_digit_runs_end_before_trivia(void) {
  Scanner scanner = {0};
  assert(scan(&scanner, "0b10", TOK_LINE_START, 0));
  assert(!scan(&scanner, "0b10 2", TOK_RADIX_PREFIX, 0));
  assert(!scan(&scanner, "0o7\\\n9", TOK_RADIX_PREFIX, 0));
  assert(scan(&scanner, "0X_FF_", TOK_PARTIAL_BASED_INTEGER, 6));
  assert(!scan(&scanner, "0or x", TOK_PARTIAL_BASED_INTEGER, 0));
  assert(scan(&scanner, "0ore", TOK_PARTIAL_BASED_INTEGER, 2));
  assert(scan(&scanner, "0o7_98 # next", TOK_RADIX_PREFIX, 4));
  assert(scan(&scanner, "98 # next", TOK_BAD_BASE_DIGITS, 2));
  assert(scan(&scanner, " # next", TOK_RADIX_END, 0));
  assert(scanner.radix == 0);
}

static void literal_tokens_respect_the_requested_symbols(void) {
  Scanner scanner = {0};
  assert(scan(&scanner, "f'", TOK_LINE_START, 0));
  assert(scan(&scanner, "f'", TOK_FORMAT_PREFIX, 1));
  assert(scan(&scanner, "'", TOK_STRING_OPEN, 1));
  assert(!scan(&scanner, "\\n", TOK_STRING_CONTENT, 0));
  assert(scan(&scanner, "\\n", TOK_ESCAPE_SEQUENCE, 2));
  assert(!scan(&scanner, "{{", TOK_FIELD_OPEN, 0));
  assert(scan(&scanner, "{{", TOK_ESCAPED_BRACE, 2));
  assert(scan(&scanner, "'", TOK_STRING_CLOSE, 1));
}

int main(void) {
  tab_indented_suite_restores_its_columns_and_dedent();
  indentation_and_replacement_fields_share_the_serialized_limit();
  mixed_indentation_compares_every_tab_width_after_restore();
  radix_digit_runs_end_before_trivia();
  literal_tokens_respect_the_requested_symbols();
  return 0;
}
