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

static void mock_advance(TSLexer *lexer, bool skip) {
  (void)skip;
  Input *input = (Input *)lexer;
  assert(input->text[input->position]);
  lexer->lookahead = input->text[++input->position];
}

static void mock_mark_end(TSLexer *lexer) {
  Input *input = (Input *)lexer;
  input->end = input->position;
}

static bool mock_eof(const TSLexer *lexer) {
  return lexer->lookahead == 0;
}

#include "../src/scanner.c"

static bool scan_with_symbols(
  Scanner *scanner,
  const char *text,
  const bool *valid,
  enum Token token,
  unsigned end
) {
  Input input = {
    .lexer =
      {.advance = mock_advance,
        .mark_end = mock_mark_end,
        .eof = mock_eof,
        .lookahead = text[0]},
    .text = text
  };
  bool scanned =
    tree_sitter_python_external_scanner_scan(scanner, &input.lexer, valid);
  if (scanned) {
    assert(input.lexer.result_symbol == token);
    assert(input.end == end);
  }
  return scanned;
}

static bool
scan(Scanner *scanner, const char *text, enum Token token, unsigned end) {
  bool valid[TOKEN_COUNT] = {[TOK_SPACE] = true};
  valid[token] = true;
  return scan_with_symbols(scanner, text, valid, token, end);
}

static void
recovery_recognizes_existing_indent_levels_and_physical_newlines(void) {
  Scanner scanner = {0};
  bool all[TOKEN_COUNT];
  for (unsigned i = 0; i < TOKEN_COUNT; ++i) all[i] = true;
  assert(!scan_with_symbols(&scanner, "    pass", all, TOK_INDENT, 4));
  assert(scan(&scanner, "    pass", TOK_INDENT, 4));
  assert(scan_with_symbols(&scanner, "\r\n", all, TOK_NEWLINE, 2));
  assert(scan_with_symbols(&scanner, "    x", all, TOK_LINE_START, 4));
  assert(scan_with_symbols(&scanner, "\n", all, TOK_NEWLINE, 1));
  assert(scan_with_symbols(&scanner, "y", all, TOK_DEDENT, 0));
  assert(scan_with_symbols(&scanner, "y", all, TOK_LINE_START, 0));
  assert(!scan_with_symbols(&scanner, "", all, TOK_NEWLINE, 0));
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
  enum { field_depth = 284, full_depth = 286 };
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
  assert(length == 1023);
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

static void a_prefix_applies_only_to_the_quote_that_follows_it(void) {
  Scanner scanner = {0};
  enum { full_depth = 286 };
  char line[full_depth + 2] = {0};
  for (unsigned depth = 1; depth <= full_depth; ++depth) {
    line[depth - 1] = ' ';
    line[depth] = 'x';
    assert(scan(&scanner, line, TOK_INDENT, depth));
    if (depth < full_depth) assert(scan(&scanner, "\n", TOK_NEWLINE, 1));
  }
  assert(scan(&scanner, "rb'", TOK_BYTES_PREFIX, 2));

  char state[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
  unsigned length =
    tree_sitter_python_external_scanner_serialize(&scanner, state);
  Scanner restored = {0};
  tree_sitter_python_external_scanner_deserialize(&restored, state, length);
  assert(!scan(&restored, "'", TOK_STRING_OPEN, 1));
  tree_sitter_python_external_scanner_deserialize(&restored, state, length);
  assert(scan(&restored, "\n", TOK_NEWLINE, 1));
  line[full_depth - 1] = '\'';
  line[full_depth] = 0;
  assert(scan(&restored, line, TOK_DEDENT, 0));
  assert(scan(&restored, line, TOK_LINE_START, full_depth - 1));
  assert(scan(&restored, "'", TOK_STRING_OPEN, 1));
  assert(restored.frames[restored.count - 1].flags == 0);
}

static void mixed_indentation_compares_both_columns_after_restore(void) {
  Scanner scanner = {0};
  assert(scan(&scanner, "  \t\tpass", TOK_INDENT, 4));
  assert(scan(&scanner, "\n", TOK_NEWLINE, 1));
  char state[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
  unsigned length =
    tree_sitter_python_external_scanner_serialize(&scanner, state);
  assert(length == 9);
  Scanner restored = {0};
  tree_sitter_python_external_scanner_deserialize(&restored, state, length);
  assert(!scan(&restored, "\t\tpass", TOK_LINE_START, 2));
  assert(scan(&restored, " \t \tpass", TOK_LINE_START, 4));
}

static void radix_prefix_requires_a_complete_digit_run(void) {
  Scanner scanner = {0};
  assert(scan(&scanner, "0b10", TOK_LINE_START, 0));
  assert(scan(&scanner, "0b10 2", TOK_BASED_INTEGER_START, 0));
  assert(scan(&scanner, "0o7\\\n9", TOK_BASED_INTEGER_START, 0));
  assert(scan(&scanner, "0X_FF", TOK_BASED_INTEGER_START, 0));
  assert(!scan(&scanner, "0X_FF_", TOK_BASED_INTEGER_START, 0));
  assert(!scan(&scanner, "0or x", TOK_BASED_INTEGER_START, 0));
  assert(!scan(&scanner, "0o7_98", TOK_BASED_INTEGER_START, 0));
}

static void grouped_delimiters_restore_at_the_depth_limit(void) {
  Scanner scanner = {0};
  assert(scan(&scanner, "(", TOK_LINE_START, 0));
  for (unsigned depth = 0; depth < UINT16_MAX; ++depth)
    assert(scan(&scanner, "(", TOK_OPEN_PAREN, 1));

  char state[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
  unsigned length =
    tree_sitter_python_external_scanner_serialize(&scanner, state);
  Scanner restored = {0};
  tree_sitter_python_external_scanner_deserialize(&restored, state, length);
  assert(!scan(&restored, "[", TOK_OPEN_BRACKET, 0));
  assert(scan(&restored, ")", TOK_CLOSE_PAREN, 1));
  assert(scan(&restored, "f'", TOK_FORMAT_PREFIX, 1));
  assert(scan(&restored, "'", TOK_STRING_OPEN, 1));
  assert(scan(&restored, "{", TOK_FIELD_OPEN, 1));
  assert(!scan(&restored, "(", TOK_OPEN_PAREN, 0));
  assert(scan(&restored, "}", TOK_FIELD_CLOSE, 1));
  assert(scan(&restored, "'", TOK_STRING_CLOSE, 1));
  assert(scan(&restored, "[", TOK_OPEN_BRACKET, 1));
}

static void literal_tokens_respect_the_requested_symbols(void) {
  Scanner scanner = {0};
  assert(scan(&scanner, "f'", TOK_LINE_START, 0));
  assert(scan(&scanner, "f'", TOK_FORMAT_PREFIX, 1));
  assert(scan(&scanner, "'", TOK_STRING_OPEN, 1));
  assert(scan(&scanner, "ab\\U00000041", TOK_STRING_CONTENT, 2));
  assert(scan(&scanner, "ab\\{x}", TOK_STRING_CONTENT, 3));
  assert(!scan(&scanner, "\\n", TOK_STRING_CONTENT, 0));
  assert(scan(&scanner, "\\n", TOK_SIMPLE_ESCAPE, 2));
  assert(scan(&scanner, "\\1012", TOK_OCTAL_ESCAPE, 1));
  assert(scan(&scanner, "\\x41A", TOK_HEX_ESCAPE, 2));
  assert(scan(&scanner, "41A", TOK_HEX_ESCAPE_DIGITS, 2));
  assert(scan(&scanner, "\\u0041", TOK_SHORT_ESCAPE, 2));
  assert(scan(&scanner, "0041", TOK_SHORT_ESCAPE_DIGITS, 4));
  assert(scan(&scanner, "\\U0010ffff", TOK_LONG_ESCAPE, 2));
  assert(scan(&scanner, "0010ffff", TOK_LONG_ESCAPE_DIGITS, 8));
  assert(!scan(&scanner, "00110000", TOK_LONG_ESCAPE_DIGITS, 0));
  assert(!scan(&scanner, "{{", TOK_FIELD_OPEN, 0));
  assert(scan(&scanner, "{{", TOK_ESCAPED_BRACE, 2));
  assert(scan(&scanner, "'", TOK_STRING_CLOSE, 1));
}

int main(void) {
  recovery_recognizes_existing_indent_levels_and_physical_newlines();
  tab_indented_suite_restores_its_columns_and_dedent();
  indentation_and_replacement_fields_share_the_serialized_limit();
  a_prefix_applies_only_to_the_quote_that_follows_it();
  mixed_indentation_compares_both_columns_after_restore();
  radix_prefix_requires_a_complete_digit_run();
  grouped_delimiters_restore_at_the_depth_limit();
  literal_tokens_respect_the_requested_symbols();
  return 0;
}
